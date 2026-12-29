"""Compare complete RRF windows with the same windows piped to Simeon."""

import argparse
import importlib
import json
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/cpp'))
grimmory = importlib.import_module('grimmory')


def benchmark(ranker):
    vars(grimmory)['BINARY'] = ROOT / 'target/cpp-release/paperbridge-cpp'
    fixture = grimmory.Grimmory()
    try:
        fixture.setUp()
        fixture.federation_fixture()
        timings = [[], []]
        reference = {}
        for pair in range(6):
            for mode in (pair % 2, 1 - pair % 2):
                start = time.perf_counter_ns()
                page = fixture.federated()
                if mode:
                    result = subprocess.run([ranker], input=json.dumps(page), text=True,
                                            capture_output=True, timeout=5, check=True)
                    page = json.loads(result.stdout)
                timings[mode].append((time.perf_counter_ns() - start) / 1e6)
                fixture.assertEqual(page, reference.setdefault(mode, page))
        base, ranked = reference[0], reference[1]
        fixture.assertEqual(base['ranking'], 'rrf_60')
        fixture.assertEqual(ranked['ranking'], 'simeon_title_bm25')
        fixture.assertEqual(ranked['hits'][0]['title'], 'River')
        fixture.assertEqual(base['hits'][0]['title'], 'River Atlas')
        for hit in ranked['hits']:
            hit.pop('bm25_score')
        fixture.assertCountEqual(ranked['hits'], base['hits'])
        partial = fixture.federated('--limit', '1')
        result = subprocess.run([ranker], input=json.dumps(partial), text=True,
                                capture_output=True, timeout=5, check=False)
        fixture.assertNotEqual(result.returncode, 0)
        fixture.assertFalse(result.stdout)
        print('6 alternating pairs, 3 works; median ms:',
              [round(statistics.median(values), 3) for values in timings])
    finally:
        fixture.doCleanups()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ranker', type=Path)
    benchmark(parser.parse_args().ranker.resolve())
