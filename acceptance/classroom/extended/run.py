"""Linux: python3 -B run.py OUTPUT. Each execution requires a fresh output directory."""
import concurrent.futures as cf
import hashlib, json, os, random, shutil, subprocess, sys, tempfile, time, zipfile
from pathlib import Path
from design import cases, SEEDS, BUDGET

HERE=Path(__file__).resolve().parent
ARCHIVE=HERE.parents[1]/"m3-fourth"
ROOT=Path(sys.argv[1]).resolve()
ROOT.mkdir(parents=True,exist_ok=False)
ENV=dict(os.environ,ASAN_OPTIONS="detect_leaks=1",LSAN_OPTIONS="exitcode=23")
def save(p,d):
    p.write_text(json.dumps(d,indent=1,ensure_ascii=False)+'\n')
def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()
def run(cmd,stdin=None,allowed=(0,)):
    a=time.perf_counter()
    r=subprocess.run(cmd,input=stdin,capture_output=True,text=True,timeout=105,env=ENV)
    ms=round((time.perf_counter()-a)*1000,2)
    if r.returncode not in allowed:
        raise RuntimeError((cmd,r.returncode,r.stdout[:200],r.stderr[-1400:]))
    return r,ms
def compile_case(work,exe,*flags):
    run(['clang++','-std=c++17','-g','-O0','-no-pie',*flags,work/'case.cpp','-o',work/exe])
def seq(values):
    return ''.join(str(n)+'\n' for n in values)
ALL=seq(range(65536))

def oracle(c):
    work=TMP/c['id']
    work.mkdir()
    src=work/'case.cpp'
    src.write_text(c['source'])
    (work/'rules').write_text(c['contract'])
    save(work/'compile_commands.json',[dict(directory=str(work),file=str(src),
        arguments=[shutil.which('clang++'),'-std=c++17','-c',str(src)])])
    compile_case(work,'truth','-DDRIVER','-DORACLE')
    rare=c['group']=='rare'
    r,_=run([work/'truth'],ALL if rare else None)
    if rare:
        rows=[list(map(int,line.split())) for line in r.stdout.splitlines()]
        assert len(rows)==int(c['positive']) and all(n==2 for _,n in rows),(c['id'],rows)
        result=dict(tested=65536,solutions=[divmod(v,256) for v,n in rows])
    else:
        due,returned,live=map(int,r.stdout.split())
        assert due==int(c['positive']) and returned==(due if c['group']=='cache' else 0),(c['id'],r.stdout)
        assert c['group']!='phase' or live==0
        result=dict(target_alive_due=due,target_alive_after_return=returned,objects_after_return=live)
    return result

def leak(work,exe,label,values=None):
    r,ms=run([work/exe],ALL if label=='full' else seq(values) if values is not None else None,(0,23))
    report='LeakSanitizer: detected memory leaks' in r.stderr
    scan=exe=='scan'
    assert (r.returncode==23 or (scan and r.stdout.strip()=='1'))==report,(label,r.stderr)
    if scan:
        assert r.stdout.strip() in ('1','0')
    return dict(leak=bool(int(r.stdout)) if scan else report,exit=r.returncode,ms=ms,
                input=values,stderr=r.stderr)
def symbolic(work,contract):
    args=['--contracts',work/'rules'] if contract else []
    r,ms=run([TMP/'spcycle','-p',work,'--entry','exercise','--format','json',*args,work/'case.cpp'])
    data=json.loads(r.stdout)
    data['measured_ms']=ms
    return data

def trial(c):
    work=TMP/c['id']
    rare=c['group']=='rare'
    obs={}
    compile_case(work,'lsan','-DDRIVER','-fsanitize=address')
    if rare:
        compile_case(work,'fuzz','-DFUZZ','-fsanitize=fuzzer')
        for seed in SEEDS:
            rng=random.Random(seed)
            inputs=[rng.randrange(65536) for _ in range(BUDGET)]
            obs['random'+str(seed)]=leak(work,'lsan','random',inputs)
            fuzz,ms=run([work/'fuzz','-max_len=2','-runs='+str(BUDGET),'-seed='+str(seed),'-verbosity=1'])
            inputs=list(map(int,fuzz.stdout.split()))
            assert len(inputs)==BUDGET,(len(inputs),fuzz.stderr[-600:])
            obs['fuzz'+str(seed)]=dict(leak(work,'lsan','fuzz',inputs),generator_ms=ms,log=fuzz.stderr)
        obs['full']=leak(work,'lsan','full')
    else:
        obs['exit']=leak(work,'lsan','exit')
        compile_case(work,'scan','-DDRIVER','-DSCAN','-fsanitize=address')
        obs['scan']=leak(work,'scan','scan')
    default=symbolic(work,False)
    contract=None
    if rare:
        for i,g in enumerate(default['diagnostics']):
            if g['ownership']=='retained':
                x,y=(g['witness'][k] for k in ('x','y'))
                assert 0<=x<256 and 0<=y<256
                v=x*256+y
                obs['witness'+str(i)]=dict(leak(work,'lsan','replay',[v]),
                    native=run([work/'truth'],seq([v]))[0].stdout)
    else:
        contract=symbolic(work,True)
    save(ROOT/(c['id']+'.json'),dict(default=default,contract=contract,lsan=obs))
    print(c['id'],default['analysis_status'],contract and contract['recovery_contracts'][0]['verdict'],
          [k for k,v in obs.items() if v['leak']],flush=True)
    return True

if __name__=='__main__':
    with tempfile.TemporaryDirectory() as tmp:
        TMP=Path(tmp)
        with zipfile.ZipFile(ARCHIVE/'frozen-linux.zip') as z:
            (TMP/'spcycle').write_bytes(z.read('spcycle'))
        (TMP/'spcycle').chmod(0o700)
        binary=sha(TMP/'spcycle')
        assert binary==json.loads((ARCHIVE/'freeze.json').read_bytes())['binary']
        inputs=list(cases())
        assert len(inputs)==len({c['id'] for c in inputs})==28
        save(ROOT/'registration.json',dict(binary=binary,
            files={n:sha(HERE/n) for n in ('run.py','design.py','protocol.md')},
            compiler=run(['clang++','--version'])[0].stdout,seeds=SEEDS,budget=BUDGET,cases=inputs))
        with cf.ThreadPoolExecutor(4) as pool:
            truths=dict(zip((c['id'] for c in inputs),pool.map(oracle,inputs)))
            save(ROOT/'truth.json',truths)
            print('Native oracle verified all',len(truths),'cases before trials',flush=True)
            work=list(pool.map(trial,inputs))
        save(ROOT/'manifest.json',{p.name:sha(p) for p in sorted(ROOT.glob('*.json'))})
