"""Reproduce the required_live demo. Run from anywhere with Python 3.9+."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import webbrowser

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
TESTS = ROOT / 'tests'
EXE = '.exe' if os.name == 'nt' else ''
PAGE = HERE / 'index.html'


def check(condition, reason):
    if not condition:
        raise ValueError(reason)


def run(*cmd):
    return subprocess.run(cmd, text=True, encoding='utf-8', check=True,
                          stdout=subprocess.PIPE, timeout=100).stdout.strip()


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def analyzer(user_path):
    if user_path:
        return Path(user_path).resolve(strict=True)
    for folder in ['win', 'm3-vector/win', 'linux', 'm3-four', '']:
        path = ROOT / 'build' / folder / ('dev' if folder == 'm3-four' else 'spcycle' + EXE)
        if path.is_file() and (folder != 'm3-four' or not EXE):
            return path
    raise FileNotFoundError('Build spcycle first or use --tool PATH.')


def native_probe(work, compiler, source, choice):
    # Observe strong counts through weak probes without acquiring another owner.
    # Line numbers and the analyzer input are unchanged. The native replay alone
    # receives these observations, before the test harness cleans up leaked cycles.
    lines = source.splitlines()
    for number, token in enumerate(['WATCH(h)', 'WATCH(t)', 'h->a = t;', 't->b = h;',
                                    'if (drop) t.reset();', 'checkpoint();'], 93):
        check(token in lines[number-1], f'Update probe at {number}')
        lines[number-1] = lines[number-1].split('//')[0] + ' snapshot();'
    src = '\n'.join(lines)
    src = src.replace('int required_live(bool drop)', """
void snapshot() {
    std::cerr << probes.at(0).use_count() << ' '
              << (probes.size()>1 ? probes.at(1).use_count() : 0) << ' '
              << destroyed << '\\n';
}
int required_live(bool drop)""")
    src = src.replace('unsigned live=0;', 'snapshot(); unsigned live=0;')
    if choice == 'b':
        check(src.count('std::shared_ptr<Node> b;') == 1, 'b declaration changed')
        src = src.replace('std::shared_ptr<Node> b;', 'std::weak_ptr<Node> b;')
    file = work / (choice+'.cpp')
    exe = work / (choice+EXE)
    file.write_text(src, encoding='utf-8')
    run(compiler, '-std=c++17', '-DNATIVE_REPLAY', *(['-DWEAK_A'] if choice == 'a' else []),
        file, '-o', exe)
    observations = {}
    for bit in [0, 1]:
        p = subprocess.run([exe, 'required_live', str(bit)], check=True,
                           capture_output=True, text=True, timeout=10)
        result, events, live, destroyed, at_check = map(int, p.stdout.split())
        frames = [list(map(int, s.split())) for s in p.stderr.splitlines()]
        check(len(frames) == 7 and all(len(t) == 3 for t in frames), 'bad native snapshots')
        check(result == events == 0 and live + destroyed == 2 and
              (frames[5][1] > 0) == bool(at_check) and frames[6][2] == destroyed,
              'native snapshots disagree with oracle')
        observations[str(bit)] = dict(result=result, live=live, destroyed=destroyed,
                                      atCheck=bool(at_check), frames=frames)
    return exe, observations


def collect(tool, w):
    compiler = shutil.which('g++')
    check(compiler, 'g++ is required')
    for name in ['variant_cases.cpp', 'smt_cases.cpp', 'smt_replay.cpp',
                 'variant.behavior', 'required_live.costs']:
        shutil.copyfile(TESTS / name, w / name)
    files = [w/'variant_cases.cpp', w/'smt_cases.cpp']
    db = [dict(directory=str(w), file=str(f), arguments=[compiler, '-std=c++17','-c',str(f)])
          for f in files]
    (w/'compile_commands.json').write_text(json.dumps(db), encoding='utf-8')
    src = files[0].read_text(encoding='utf-8')
    runs, probes = {}, {}
    for key in ('original', 'a', 'b'):
        probes[key], runs[key] = native_probe(w, compiler, src, key)
    print('Native: original / weak a / weak b, two inputs each.', flush=True)
    cmd = [tool, '-p', w, '--format', 'json', '--entry']
    raw = run(sys.executable, ROOT/'cegis_replay.py', '--oracle', sys.executable,
              '--oracle-arg', ROOT/'acceptance/required_live_oracle.py',
              '--oracle-arg', probes['original'], '--oracle-arg', probes['a'], '--',
              *cmd, 'required_live', '--repair', 'maxsmt-cegis', '--replay-stdio',
              '--repair-cost', w/'required_live.costs', '--behavior-contracts', w/'variant.behavior', files[0])
    report = json.loads(raw)
    base = json.loads(run(*cmd, 'required_live', files[0]))
    check(base['analysis_status']=='complete' and base['boundary_reached'], 'incomplete required_live analysis')
    cycles = [dict(witness=d['witness'], boundary=d['boundary_line'], roots=d['roots'],
                   ownership=d['ownership'], writes=sorted(e['write']['line'] for e in d['edges']))
              for d in base['diagnostics']]
    check(len(cycles)==2 and {c['witness']['drop'] for c in cycles}=={False, True}
          and all(c['boundary']==100 and c['writes']==[95,96] and not c['roots']
                  and c['ownership']=='retained' for c in cycles), 'original diagnosis changed')
    print('Original analysis:', cycles, flush=True)
    result = report['cegis']
    proof = report['native_replays']
    rounds = result['iterations']
    check([r['fields'] for r in rounds] == [['Node::a'],['Node::b']] and
          rounds[0]['blocked'] and proof[0]['verdict']=='confirmed' and
          proof[0]['request']['counterexample']['witness']['drop'] is True and
          result['status']=='VERIFIED_WITHIN_BOUNDS' and result['minimum_verified_cost']==5,
          'CEGIS result differs from the documented case')
    for bit in ['0','1']:
        check(runs['original'][bit]['live']==2 and runs['original'][bit]['atCheck']
              and runs['a'][bit]['live']==runs['b'][bit]['live']==0
              and runs['a'][bit]['atCheck']==(bit=='0') and runs['b'][bit]['atCheck'],
              'repair did not reproduce')
    print('CEGIS: rejected a, confirmed by native execution. Verified b.', flush=True)
    replay = w/('smt_replay'+EXE)
    run(compiler,'-std=c++17',w/'smt_replay.cpp','-o',replay)
    pairs = {entry: json.loads(run(*cmd,entry,files[1]))
             for entry in ['exclusive_pair','feasible_pair']}
    for pair in pairs.values():
        check(pair['analysis_status']=='complete' and pair['boundary_reached'], 'unresolved SMT case')
    check(not pairs['exclusive_pair']['diagnostics'], 'unexpected false positive')
    hit, = pairs['feasible_pair']['diagnostics']
    x, y = [hit['witness'][v] for v in ('x','y')]
    check(y < x < 0 and hit['ownership']=='retained', 'bad SMT witness')
    for name, expected in [('exclusive_pair','clear'),('feasible_pair','cycle')]:
        check(run(replay,name,str(x),str(y))==expected,'SMT replay failed')
    print('SMT: exclusive clear, feasible cycle, x=%s y=%s' % (x,y))
    return dict(tool=digest(tool), source=digest(files[0]), compiler=run(compiler,'-dumpfullversion'),
                runs=runs, cycles=cycles, witness=[x,y], cegis=result, evidence=proof,
                code=[s.strip().split(' WATCH')[0].split(' //')[0]
                      for s in src.splitlines()[92:99]])


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tool')
    parser.add_argument('--open',action='store_true')
    parser.add_argument('--json',type=Path,help='Save the replay evidence instead of updating the offline page')
    args=parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        data = collect(analyzer(args.tool), Path(tmp))
    if args.json:
        args.json.write_text(json.dumps(data,indent=2)+'\n',encoding='utf-8')
        return
    html=PAGE.read_text(encoding='utf-8')
    head, delim, rest=html.partition('<script id="evidence" type="application/json">')
    tail=rest.partition('</script>')[2]
    check(delim and tail,'missing evidence slot')
    payload=json.dumps(data,separators=(',',':')).replace('<',r'\u003c')
    with tempfile.NamedTemporaryFile('w',dir=HERE,delete=False,encoding='utf-8',newline='\n') as f:
        f.write(head+delim+payload+'</script>'+tail)
    os.replace(f.name,PAGE)
    if args.open:
        webbrowser.open(PAGE.as_uri())


if __name__ == '__main__':
    main()
