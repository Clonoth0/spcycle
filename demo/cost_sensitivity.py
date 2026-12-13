"""Vary only field costs and eligibility for the required_live classroom case."""
import argparse
import json
from pathlib import Path
import shutil
import sys
import tempfile

from replay import ROOT, TESTS, analyzer, check, digest, native_probe, run


def measure(tool, work):
    compiler = shutil.which('g++')
    check(compiler, 'g++ is required')
    src = work/'variant_cases.cpp'
    shutil.copyfile(TESTS/src.name, src)
    db = dict(directory=str(work), file=str(src), arguments=[compiler, '-std=c++17', '-c', str(src)])
    (work/'compile_commands.json').write_text(json.dumps([db]), encoding='utf-8')
    probes, native = {}, {}
    for name in ['original', 'a', 'b']:
        probes[name], native[name] = native_probe(work, compiler, src.read_text(encoding='utf-8'), name)
    check(all(obs['atCheck'] and obs['live']==0 for obs in native['b'].values()), 'invalid b')
    check(not native['a']['1']['atCheck'] and native['a']['0']['atCheck'], 'missing a counterexample')
    rules = TESTS/'variant.behavior'
    cases = [
        ('example', (TESTS/'required_live.costs').read_text(encoding='utf-8'), [('a',1),('b',5)]),
        ('reversed', 'allow Node::a 5\nallow Node::b 1', [('b',1)]),
        ('sites', 'sites Node::a 0 0\nsites Node::b 2 1', [('a',1),('b',8)]),
        ('forbidden', 'allow Node::a 1\nforbid Node::b', [('a',1)]),
    ]
    rows = []
    for label, policy, expected in cases:
        costs = work/'case.costs'
        costs.write_text(policy.rstrip()+'\n', encoding='utf-8')
        report = json.loads(run(sys.executable, ROOT/'cegis_replay.py', '--oracle', sys.executable,
            '--oracle-arg', ROOT/'acceptance/required_live_oracle.py', '--oracle-arg', probes['original'],
            '--oracle-arg', probes['a'], '--', tool, '-p', work, '--format', 'json', '--entry',
            'required_live', '--repair', 'maxsmt-cegis', '--replay-stdio', '--repair-cost', costs,
            '--behavior-contracts', rules, src))
        res = report['cegis']
        attempts = res['iterations']
        print(label, [(r['fields'],r['cost']) for r in attempts], res['status'], flush=True)
        check([(r['fields'],r['cost']) for r in attempts]==[(['Node::'+f],c) for f,c in expected], label)
        status = 'NO_REPAIR_IN_CURRENT_SPACE' if label=='forbidden' else 'VERIFIED_WITHIN_BOUNDS'
        check(res['status']==status, label)
        if expected[0][0]=='a':
            receipt = report['native_replays'][0]
            check(attempts[0]['blocked'] and receipt['verdict']=='confirmed'
                  and receipt['request']['counterexample']['witness']=={'drop':True}, 'counterexample')
        rows.append(dict(case=label, policy=policy.splitlines(), status=status,
                         attempts=[dict(fields=r['fields'],cost=r['cost'],blocked=r['blocked'],
                                        verification=r['verification']['status']) for r in attempts]))
    return dict(binary=digest(tool),source=digest(src),contracts=digest(rules),rows=rows)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tool')
    parser.add_argument('--json',type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        data = measure(analyzer(args.tool), Path(directory))
    if args.json:
        args.json.write_text(json.dumps(data,indent=2)+'\n',encoding='utf-8')
