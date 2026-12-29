"""Replay the offline research contract against a standalone Paperbridge binary."""

import argparse
import difflib
import hashlib
import json
import os
import selectors
import statistics
import subprocess
import sys
import tempfile
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from pathlib import Path

GOLDEN = Path(__file__).resolve().parents[2] / 'tests/fixtures/research-contract.json'
TEXT = 'Café ecology research. River ecology study.\n'


def decode(raw):
    try:
        return json.loads(raw)
    except json.JSONDecodeError as error:
        raise ValueError('Expected a JSON response') from error


def fingerprint(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True).encode()).hexdigest()


def sandbox(home):
    config = home / 'config.toml'
    config.write_text(f"""backend_mode='cloud'
cloud_api_base='http://127.0.0.1:1'
user_id=123
api_key='fixture'
paperseed_enabled=true
paperseed_auto_download=false
paperseed_yams_enabled=false
paperseed_corpus_root={json.dumps(str(home / 'corpus'))}
grobid_auto_spawn=false
""", encoding='utf-8')
    (home / 'doc.txt').write_text(TEXT, encoding='utf-8')
    return {'HOME': str(home), 'PATH': os.defpath, 'PAPERBRIDGE_CONFIG': str(config),
            'XDG_CONFIG_HOME': str(home), 'XDG_DATA_HOME': str(home),
            # C++ allows both by default. A test turns on what it needs.
            'PAPERBRIDGE_ALLOW_PROVIDERS': '0', 'PAPERBRIDGE_ALLOW_ZOTERO': '0'}


@contextmanager
def server(binary, profile, home, env):
    with subprocess.Popen([binary, 'serve', '--profile', profile], cwd=home, env=env,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL) as process, selectors.DefaultSelector() as ready:
        if process.stdin is None or process.stdout is None:
            raise RuntimeError('MCP pipes unavailable')
        writer, reader = process.stdin, process.stdout
        ready.register(reader, selectors.EVENT_READ)
        sequence = 0

        def rpc(method, **params):
            nonlocal sequence
            sequence += 1
            request = {'jsonrpc': '2.0', 'method': method, 'params': params}
            notify = method == 'notifications/initialized'
            if not notify:
                request['id'] = sequence
            writer.write(json.dumps(request).encode() + b'\n')
            writer.flush()
            if notify:
                return {}
            deadline = time.monotonic() + 10
            line = bytearray()
            while not line.endswith(b'\n'):
                if not ready.select(deadline - time.monotonic()):
                    raise TimeoutError(method)
                chunk = os.read(reader.fileno(), 65536)
                if not chunk or len(line) + len(chunk) > 4_000_000:
                    raise ValueError(f'Invalid MCP frame: {method}')
                line.extend(chunk)
            reply = decode(line)
            if reply.get('id') != sequence or reply.get('jsonrpc') != '2.0':
                raise ValueError(f'Unexpected MCP reply: {method}')
            return reply

        try:
            yield rpc
        finally:
            process.kill()


def tool_result(rpc, name, /, **arguments):
    reply = rpc('tools/call', name=name, arguments=arguments)
    result = reply['result']
    if result.get('isError') or decode(result['content'][0]['text']) != result['structuredContent']:
        raise ValueError(f'{name}: inconsistent or failed result')
    return result['structuredContent']


def capture_profile(rpc, profile, hit_id):
    init = rpc('initialize', protocolVersion='2025-06-18', capabilities={},
               clientInfo={'name': 'reference', 'version': '1'})['result']
    rpc('notifications/initialized')
    tools = rpc('tools/list')['result']['tools']
    schemas = {t['name']: fingerprint([t['inputSchema'], t['outputSchema'], t['annotations']])
               for t in tools}
    if len(schemas) != {'core': 6, 'full': 25}[profile] or len(tools) != len(schemas):
        raise ValueError(f'Unexpected tool set: {profile}')
    prompts = rpc('prompts/list')['result']['prompts']
    result = {'protocol': init['protocolVersion'], 'tools': schemas,
              'prompts': sorted(p['name'] for p in prompts)}
    if profile == 'core':
        found = tool_result(rpc, 'search_papers', query='ecology', cache='only', limit=1)
        if found['hits'][0]['hit_id'] != hit_id:
            raise ValueError('CLI and MCP identity mismatch')
        result['search'] = found
        result['open'] = tool_result(rpc, 'open_paper', hit_id=hit_id, want=['fulltext'], max_chars=4)
        result['invalid_view'] = rpc('tools/call', name='open_paper', arguments={
            'hit_id': hit_id, 'want': ['typo']})['error']['code']
    return result


def capture(binary, home):
    env = sandbox(home)

    def cli(*args):
        output = subprocess.run([binary, '--json', *args], cwd=home, env=env, timeout=15,
                                capture_output=True, check=True)
        return decode(output.stdout)

    metadata = cli('paperseed', 'corpus', 'import', 'doc.txt', '--title', 'River ecology')['metadata']
    start = time.perf_counter_ns()
    found = cli('papers', 'search', 'ecology', '--cache', 'only', '--limit', '1')
    hit_id = found['hits'][0]['hit_id']
    args = ('papers', 'open', '--hit-id', hit_id, '--want', 'fulltext')
    opened = cli(*args, '--max-chars', '4')
    elapsed = (time.perf_counter_ns() - start) / 1e6
    first = opened['fulltext']
    rest = cli(*args, '--offset', str(first['next_offset']))['fulltext']
    if (hit_id != 'paperseed:' + metadata['id'] or first['next_offset'] != 5
            or first['content'] + rest['content'] != TEXT):
        raise ValueError('Identity or UTF-8 continuation mismatch')
    result = {'cli': {'search': found, 'open': opened, 'continuation': rest}}
    for profile in ('core', 'full'):
        with server(binary, profile, home, env) as rpc:
            result[profile] = capture_profile(rpc, profile, hit_id)
    if result['core']['open'] != opened:
        raise ValueError('CLI and MCP fulltext disagree')
    return result, elapsed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path)
    parser.add_argument('--candidate', type=Path, help='alternate a second binary with the reference')
    parser.add_argument('--record', action='store_true', help='create a missing reference fixture')
    parser.add_argument('--repeats', type=int, default=3)
    args = parser.parse_args()
    if args.repeats < 3 or (args.record and (args.candidate or GOLDEN.exists())):
        parser.error('need at least three runs; record only a missing fixture with one binary')
    expected = None if args.record else GOLDEN.read_text(encoding='utf-8')
    arms = {'reference': args.binary.resolve()}
    if args.candidate:
        arms['candidate'] = args.candidate.resolve()
    times = {name: [] for name in arms}
    for _ in range(args.repeats):
        for name, binary in arms.items():
            with tempfile.TemporaryDirectory() as directory:
                result, elapsed = capture(binary, Path(directory))
            actual = json.dumps(result, indent=2, sort_keys=True, ensure_ascii=False) + '\n'
            if expected is None:
                expected = actual
            if expected != actual:
                diff = difflib.unified_diff(expected.splitlines(), actual.splitlines(),
                                            fromfile='fixture', tofile=name, lineterm='')
                raise SystemExit('\n'.join(diff))
            times[name].append(elapsed)
    if args.record and expected is not None:
        with GOLDEN.open('x', encoding='utf-8') as stream:
            stream.write(expected)
    for name, samples in times.items():
        print(f'{name}: n={len(samples)} search + open ms: {statistics.mean(samples):.3f} '
              f'± {statistics.stdev(samples):.3f} (sample SD)')


if __name__ == '__main__':
    main()


def run_tests(workers):
    """Runs the calling suite. Its tests must not share a home, server or file."""
    loader, names = unittest.defaultTestLoader, sys.argv[1:]
    module = sys.modules["__main__"]
    suite = loader.loadTestsFromNames(names, module) if names else None
    stack, cases = [suite or loader.loadTestsFromModule(module)], []
    while stack:
        item = stack.pop()
        stack.extend(item) if isinstance(item, unittest.TestSuite) else cases.append(
            item
        )

    def run(case):
        result = unittest.TestResult()
        case.run(result)
        return result

    with ThreadPoolExecutor(workers) as pool:
        results = list(pool.map(run, cases))
    bad = [entry for result in results for entry in result.failures + result.errors]
    for case, text in bad:
        print(f"{case}\n{text}", file=sys.stderr)
    skipped = sum(len(result.skipped) for result in results)
    print(
        f"Ran {len(cases)} tests, {len(bad)} failed, {skipped} skipped", file=sys.stderr
    )
    sys.exit(bool(bad))
