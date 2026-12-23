"""Compare cached fulltext reads without giving the C++ candidate a Zotero config."""

import argparse
import statistics
import subprocess
import tempfile
import time
from pathlib import Path

from reference_contract import GOLDEN, TEXT, decode, sandbox


def discover(binary, env, cwd, expected):
    page = decode(subprocess.check_output(
        [binary, '--json', 'papers', 'search', 'ecology', '--cache', 'only', '--limit', '1'],
        env=env, cwd=cwd, timeout=10))
    for key in ('query', 'total_count', 'count_kind', 'offset', 'limit', 'has_more'):
        if page[key] != expected[key]:
            raise ValueError(f'Unexpected search field: {key}')
    hit, = page['hits']
    for key in ('hit_id', 'ids', 'source', 'title', 'access'):
        if hit[key] != expected['hits'][0][key]:
            raise ValueError(f'Unexpected hit field: {key}')
    if page['diagnostics']['sources_ok'] != ['paperseed'] or 'open_paper' not in hit['next']:
        raise ValueError('Expected an openable local result')
    return hit['hit_id']


def check_index(candidate, env, cwd, root, expected_id):
    def snapshot():
        return {p.relative_to(root): p.read_bytes() for p in root.rglob('*') if p.is_file()}

    def run(*args):
        return decode(subprocess.check_output([candidate, '--json', *args], env=env,
                                              cwd=cwd, timeout=10))

    before = snapshot()
    query = ('papers', 'search', 'study', '--cache', 'only')
    if run(*query)['hits'] or snapshot() != before:
        raise ValueError('Unindexed body search returned hits or modified the corpus')
    if run('paperseed', 'corpus', 'reindex')['index_docs'] != 1:
        raise ValueError('Expected one indexed text')
    after = snapshot()
    sidecar = Path('paperbridge-fts.sqlite3')
    if sidecar not in after or {k: v for k, v in after.items() if k != sidecar} != before:
        raise ValueError('Rebuild must add only the C++ sidecar')
    hit, = run(*query)['hits']
    if hit['hit_id'] != expected_id or hit['match']['kind'] != 'weak':
        raise ValueError('Body-only match did not preserve the cached identity')
    opened = run('papers', 'open', '--hit-id', hit['hit_id'], '--want', 'fulltext')
    if opened['fulltext']['content'] != TEXT or snapshot() != after:
        raise ValueError('Indexed lookup changed the corpus or returned unexpected text')
    print('index: body-only search and open matched; original corpus and Rust index unchanged')


def compare(home, rust, candidate, search):
    fixture = decode(GOLDEN.read_bytes())['cli']
    hit = fixture['search']['hits'][0]['hit_id']
    env = sandbox(home)
    subprocess.run([rust, '--json', 'paperseed', 'corpus', 'import', 'doc.txt',
                    '--title', 'River ecology'], cwd=home, env=env, check=True,
                   stdout=subprocess.DEVNULL, timeout=15)
    root = home / 'corpus'
    empty = home / 'empty'
    empty.mkdir()
    isolated = {'HOME': str(empty), 'XDG_CONFIG_HOME': str(empty), 'XDG_DATA_HOME': str(empty)}
    cli = [candidate, '--json', 'papers', 'open', '--corpus', root]
    arms = {'rust': ([rust, '--json', 'papers', 'open'], env), 'cpp': (cli, isolated)}
    if search:
        isolated['PAPERBRIDGE_PAPERSEED_CORPUS_ROOT'] = str(root)
    samples = {name: [] for name in arms}
    for _ in range(5):
        for name, (prefix, settings) in arms.items():
            start = time.perf_counter_ns()
            selected = discover(prefix[0], settings, empty, fixture['search']) if search else hit
            args = [*prefix, '--hit-id', selected, '--want', 'fulltext']
            first = decode(subprocess.check_output([*args, '--max-chars', '4'], env=settings,
                                                   cwd=empty, timeout=10))
            offset = str(first['fulltext']['next_offset'])
            rest = decode(subprocess.check_output([*args, '--offset', offset], env=settings,
                                                  cwd=empty, timeout=10))
            elapsed = (time.perf_counter_ns() - start) / 1e6
            if first != fixture['open'] or rest != {**first, 'fulltext': fixture['continuation']}:
                raise ValueError(f'{name}: cached paper response diverged from Rust fixture')
            samples[name].append(elapsed)

    for args, expected in [(['--hit-id', hit, '--want', 'fulltext', '--offset', '4'], 'invalid_input'),
                           (['--hit-id', 'research:' + 'a' * 64], 'yams_not_ready'),
                           (['--paper-id', '000000000000'], 'not_found')]:
        result = subprocess.run([*cli, *args], env=isolated, cwd=empty, capture_output=True,
                                check=False, timeout=10)
        if result.returncode != 1 or result.stdout or decode(result.stderr)['error'] != expected:
            raise ValueError(f'Unexpected failure contract: {args}')
    if search:
        check_index(candidate, isolated, empty, root, hit)
    workload = 'search + two pages' if search else 'two pages'
    for name, values in samples.items():
        print(f'{name}: n={len(values)} {workload} ms: {statistics.mean(values):.3f} '
              f'± {statistics.stdev(values):.3f} (sample SD)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('rust', type=Path)
    parser.add_argument('candidate', type=Path)
    parser.add_argument('--search', action='store_true', help='discover the hit before each read')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        compare(Path(directory), args.rust.resolve(), args.candidate.resolve(), args.search)


if __name__ == '__main__':
    main()
