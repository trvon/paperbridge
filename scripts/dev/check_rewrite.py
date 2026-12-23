"""Check rewrite dependencies and the Rust CLI baseline without changing task state."""

import argparse
import csv
import json
import os
import re
import subprocess
import tempfile
from collections.abc import Iterator
from graphlib import TopologicalSorter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def graph():
    stages = {}
    for line in (ROOT / 'docs/design/rewrite-stages.md').read_text().splitlines():
        if not line.startswith('| ') or line.startswith('| ID '):
            continue
        name, needs, boundary, evidence = map(str.strip, line.strip('|').split('|'))
        if name in stages or not all((name, needs, boundary, evidence)):
            raise ValueError(f'Invalid stage: {line}')
        stages[name] = set() if needs == '-' else set(needs.split())
    order = list(TopologicalSorter(stages).static_order())
    covered = {'release'}
    for name in reversed(order):
        if name in covered:
            covered.update(stages[name])
    if covered != stages.keys() or set(order) != covered:
        raise ValueError('Undefined prerequisites or stages outside release dependency tree')
    if {name for name, needs in stages.items() if not needs} != {'baseline'}:
        raise ValueError('Expected baseline as the sole starting point')
    return stages


def leaves(binary: Path, path: tuple[str, ...] = ()) -> Iterator[tuple[str, str]]:
    help_text = subprocess.check_output([binary, *path, '--help'], text=True)
    section = help_text.partition('\nCommands:\n')[2].split('\n\n')[0]
    if not section:
        usage = re.search(r'^Usage: (.+)$', help_text, re.MULTILINE)
        if not usage:
            raise ValueError(f'Missing usage for {path}')
        yield ' '.join(path), usage[1]
    for child in re.findall(r'^  ([\w-]+)\s', section, re.MULTILINE):
        if child != 'help':
            yield from leaves(binary, (*path, child))


def check_cli(binary, stages):
    paths = dict(leaves(binary))
    routes = set()
    with (ROOT / 'docs/audits/2026-12-22-feature-map.csv').open() as stream:
        for row in csv.DictReader(stream):
            name, *hidden = row['entry_points'].split('; ')
            if row['area'] not in stages or paths.pop(name, None) != row['shortest_path']:
                raise ValueError(f'Check stage or usage for {name}')
            for alias in hidden:
                subprocess.run([binary, *alias.split(), '--help'], check=True,
                               stdout=subprocess.DEVNULL)
                routes.add(alias)
    if paths:
        raise ValueError(f'Unmapped commands: {list(paths)}')
    print(f'CLI usage matches; {len(routes)} compatibility routes resolve')


def check_empty_home(binary, legacy):
    cases = ['status', 'paperseed corpus status', 'papers search sample --cache only',
             'papers open --hit-id paperseed:000000000000']
    with tempfile.TemporaryDirectory() as home:
        env = {'HOME': home, 'XDG_CONFIG_HOME': home, 'XDG_DATA_HOME': home, 'PATH': os.defpath}
        for case in cases:
            result = subprocess.run([binary, '--json', *case.split()], cwd=home, env=env,
                                    capture_output=True, text=True, timeout=10, check=False)
            try:
                payload = json.loads(result.stdout or result.stderr)
            except json.JSONDecodeError as error:
                raise ValueError(f'Expected JSON for {case}') from error
            if not isinstance(payload, dict) or not payload:
                raise ValueError(f'Expected a nonempty JSON object for {case}')
            blocked = (result.returncode != 0 and payload.get('error') == 'missing_configuration'
                       and 'user_id' in payload.get('reason', ''))
            print(f"{case}: {payload.get('error', 'ok')}")
            if legacy != blocked:
                raise ValueError(f'Unexpected Zotero user_id gate: {case}')
            if not legacy:
                check_candidate(case, result.returncode, payload)


def check_candidate(case, code, payload):
    if case.startswith('papers open'):
        if not code or payload.get('error') not in {
            'not_found', 'paper_not_found', 'corpus_not_found', 'source_unavailable'
        }:
            raise ValueError('Expected a local lookup failure for the missing record')
    elif code or 'error' in payload:
        raise ValueError(f'Expected success without credentials: {case}')
    elif case.startswith('papers search') and payload.get('hits') != []:
        raise ValueError('Expected an empty page from an empty cache')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('accepted', nargs='*', help='accepted stage IDs, including prerequisites')
    parser.add_argument('--cli', type=Path, help='Rust binary for inventory and cold-start checks')
    parser.add_argument('--candidate', type=Path, help='candidate binary for cold-start checks')
    args = parser.parse_args()
    stages = graph()
    done = set(args.accepted)
    for name in done:
        if name not in stages or not stages[name] <= done:
            parser.error(f'unknown stage or missing prerequisites: {name}')
    ready = [name for name, needs in stages.items() if name not in done and needs <= done]
    print(f'{len(stages)} stages; ready:', ', '.join(ready) or 'none')
    if args.cli:
        check_cli(args.cli.resolve(), stages)
        check_empty_home(args.cli.resolve(), legacy=True)
    if args.candidate:
        check_empty_home(args.candidate.resolve(), legacy=False)


if __name__ == '__main__':
    main()
