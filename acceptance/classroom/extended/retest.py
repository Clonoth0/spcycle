"""python3 -B retest.py NEW_OUTPUT PATH_TO_SPCYCLE (Linux, from any directory)."""
from pathlib import Path
import concurrent.futures as cf
import json
import shutil
import sys
import tempfile
from design import cases, SEEDS, BUDGET

if __name__ == "__main__":
    if len(sys.argv)!=3 or not __debug__:
        raise SystemExit(__doc__)
    binary=Path(sys.argv[2]).resolve(strict=True)
    # run.py is hashed into the original registration. Importing it prepares
    # sys.argv[1] as a fresh result folder, refusing any existing directory.
    import run as bench
    here=bench.HERE
    baseline=json.loads((here/'results/registration.json').read_bytes())
    inputs=list(cases())
    assert inputs==baseline['cases'] and SEEDS==baseline['seeds'] and BUDGET==baseline['budget']
    assert all(bench.sha(here/n)==h for n,h in baseline['files'].items())
    with tempfile.TemporaryDirectory() as td:
        bench.TMP=Path(td)
        exe=bench.TMP/'spcycle'
        shutil.copyfile(binary,exe)
        exe.chmod(0o700)
        meta=dict(baseline, binary=bench.sha(exe), baseline=baseline['binary'],
                  compiler=bench.run(['clang++','--version'])[0].stdout,
                  files={**baseline['files'],'retest.py':bench.sha(Path(__file__))})
        assert meta['binary']!=meta['baseline']
        bench.save(bench.ROOT/'registration.json',meta)
        with cf.ThreadPoolExecutor(4) as pool:
            truth=dict(zip((c['id'] for c in inputs),pool.map(bench.oracle,inputs)))
            bench.save(bench.ROOT/'truth.json',truth)
            assert json.loads((bench.ROOT/'truth.json').read_bytes())==json.loads((here/'results/truth.json').read_bytes())
            print('Native observations agree with preregistered truth for all 28 programs',flush=True)
            list(pool.map(bench.trial,inputs))
        bench.save(bench.ROOT/'manifest.json',{p.name:bench.sha(p) for p in sorted(bench.ROOT.glob('*.json'))})
