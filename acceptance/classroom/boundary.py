"""Extend the frozen branch generator until the default state budget stops exploration."""
import json
import hashlib
import subprocess
from pathlib import Path
import sys
import tempfile
import time

tool, base, out = [Path(s).resolve(strict=True) for s in sys.argv[1:3]] + [Path(sys.argv[3])]
out.mkdir(parents=True, exist_ok=False)
seed = (base / 'branch9.cpp').read_text()
check = json.loads((base / 'env.json').read_bytes())
if hashlib.sha256(tool.read_bytes()).hexdigest() != check['sha256']:
    raise ValueError('Wrong analyzer')
rows = []
with tempfile.TemporaryDirectory() as tmp:
    w = Path(tmp)
    for n in (10, 11):
        seed = seed.replace(f'bool f{n-2})', f'bool f{n-2},bool f{n-1})')
        lines = seed.splitlines()
        if lines[-1] != '}' or not all(f'(f{n-2})' in line for line in lines[-3:-1]):
            raise ValueError('Unexpected branch template')
        seed = '\n'.join(lines[:-1] + [line.replace(f'(f{n-2})', f'(f{n-1})')
                                        for line in lines[-3:-1]] + ['}']) + '\n'
        file = w / f'branch{n}.cpp'
        file.write_text(seed)
        (out / file.name).write_text(seed)
        (w/'compile_commands.json').write_text(json.dumps([dict(directory=tmp, file=str(file),
            arguments=['g++','-std=c++17','-c',str(file)])]))
        start = time.perf_counter()
        raw = subprocess.check_output([tool, '-p', w, '--entry', 'exercise', '--format','json',file],timeout=95)
        elapsed = round((time.perf_counter()-start)*1000, 2)
        report = json.loads(raw)
        rows.append(dict(n=n, states=report['explored_states'], status=report['analysis_status'],
                         queries=report['solver_profile']['path_queries'], cutoffs=report['cutoffs'],
                         ms=elapsed, boundary=report['boundary_reached'],
                         diagnostics=len(report['diagnostics'])))
        print(rows[-1], flush=True)
        (out/'boundary.json').write_text(json.dumps(dict(binary=check['sha256'], rows=rows),indent=2)+'\n')
