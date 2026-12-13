"""Audit saved results (two trials) or any fresh output directory. Python standard library."""
from pathlib import Path
from collections import defaultdict,Counter
import json, hashlib, statistics, sys, random
from design import cases, SEEDS, BUDGET
HERE=Path(__file__).resolve().parent
def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()
def require(ok,why):
    if not ok:
        raise ValueError(why)
def verdict(d):
    rule,=d['recovery_contracts']
    if d['analysis_status']!='complete' or not rule['complete'] or not d['boundary_reached']:
        return None
    require(rule['verdict'] in ('confirmed','exempt','satisfied'),rule)
    return rule['verdict']=='confirmed'
FROZEN='3276b678dfa967c10c2431e895259497bdfcf8c95c1000b7abceec55320560e1'
FOLLOWUP='258b25b952898d3e8fcc6c3d55f766363936b15473410398077f3d396203f51b'

def check(folder, binary=FROZEN):
    def read(name):
        return json.loads((folder/(name+'.json')).read_bytes())
    meta=read('registration')
    manifest=read('manifest')
    require(set(manifest)=={'truth.json','registration.json'}|{c['id']+'.json' for c in cases()},'file list')
    for name,digest in manifest.items():
        require(sha(folder/name)==digest,name)
    for name,digest in meta['files'].items():
        require(sha(HERE/name)==digest,name)
    require(meta['binary']==binary,'binary hash')
    if binary!=FROZEN:
        require(meta['baseline']==FROZEN and 'retest.py' in meta['files'],'follow-up provenance')
    require(meta['cases']==list(cases()) and meta['seeds']==SEEDS and meta['budget']==BUDGET,'protocol')
    truth=read('truth')
    records=[]
    times=defaultdict(list)
    for case in cases():
        ident,group,positive=(case[k] for k in ('id','group','positive'))
        data=read(ident)
        base=data['default']
        ls=data['lsan']
        for k,v in ls.items():
            require(v['exit'] in [0,23] and ('LeakSanitizer: detected memory leaks' in v['stderr'])==
                    (v['leak'] or v['exit']==23) and (k=='scan' or v['leak']==(v['exit']==23)),ident)
        o=truth[ident]
        scores={'default':verdict(base)}
        times[group+'/default'].append(base['measured_ms'])
        if group=='rare':
            require(o['tested']==65536 and len(o['solutions'])==int(positive),ident)
            expected={256*x+y for x,y in o['solutions']}
            for method in ['random','fuzz']:
                found=[]
                for seed in SEEDS:
                    r=ls[method+str(seed)]
                    inputs=r['input']
                    require(len(inputs)==BUDGET and all(0<=v<65536 for v in inputs),ident)
                    if method=='random':
                        rng=random.Random(seed)
                        require(inputs==[rng.randrange(65536) for _ in range(BUDGET)],ident)
                    else:
                        require('Seed: '+str(seed) in r['log'] and '#256' in r['log'],ident)
                    require(r['leak']==bool(expected.intersection(inputs)),ident)
                    found.append(r['leak'])
                    times[group+'/'+method].append(r['ms']+r.get('generator_ms',0))
                scores[method]=any(found)
            scores['full']=ls['full']['leak']
            times['rare/full'].append(ls['full']['ms'])
            require(scores['full']==positive,ident)
            ws=[(i,g['witness']) for i,g in enumerate(base['diagnostics']) if g['ownership']=='retained']
            require(len(ws)==int(positive) and scores['default']==positive,ident)
            for i,w in ws:
                v=w['x']*256+w['y']
                r=ls['witness'+str(i)]
                require([w['x'],w['y']] in o['solutions'] and r['input']==[v] and
                        r['leak'] and r['native'].strip()==f'{v} 2',ident)
                times['rare/replay'].append(r['ms'])
                times['rare/positive_analysis'].append(base['measured_ms'])
                times['rare/positive_full'].append(ls['full']['ms'])
                times['rare/positive_analysis_and_replay'].append(base['measured_ms']+r['ms'])
        else:
            d=data['contract']
            scores.update(contract=verdict(d),scan=ls['scan']['leak'],exit=ls['exit']['leak'])
            times[group+'/contract'].append(d['measured_ms'])
            times[group+'/scan'].append(ls['scan']['ms'])
            times[group+'/exit'].append(ls['exit']['ms'])
            require(o['target_alive_due']==positive and o['target_alive_after_return']==(positive and group=='cache'),ident)
            if scores['contract'] is None:
                require('static local' in d['limitation'] and ident.startswith('cache_static_'),ident)
            else:
                rule=d['recovery_contracts'][0]
                require(rule['target_matched'] and rule['deadline_reached'],ident)
                snapshots=[s for s in d['release_boundaries'] if s['event']==rule['deadline']]
                sample,=snapshots
                target,=[n for n in sample['objects'] if n['allocation']['line']==rule['allocation_line']]
                require((target['ownership']!='released')==scores['contract']==positive,ident)
                if ident.startswith('cache_static_'):
                    require(binary!=FROZEN and not target['cycle_member'],ident)
                    require(base['recovery_contracts'][0]['verdict']==('exempt' if positive else 'satisfied'),ident)
                    if positive:
                        root,=target['roots']
                        line=root['location']['line']
                        require(root['kind']=='static_local' and root['path']==[target['instance']] and
                                'static Ptr saved;' in case['source'].splitlines()[line-1],ident)
                    else:
                        require(not target['roots'],ident)
                elif group=='cache' and positive:
                    require(target['roots'][0]['kind']=='return' and not target['cycle_member'],ident)
                if group=='phase':
                    require(o['objects_after_return']==0 and rule['deadline_line']==sample['line'],ident)
        records.append(dict(id=ident,group=group,positive=positive,scores=scores))
    summary=defaultdict(Counter)
    for row in records:
        for k,hit in row['scores'].items():
            cell=('U+' if row['positive'] else 'U-') if hit is None else ('TP' if hit else 'FN') if row['positive'] else ('FP' if hit else 'TN')
            summary[row['group']+'/'+k][cell]+=1
    print(folder.name)
    for key,s in sorted(summary.items()):
        print(key,dict(s))
    print('median ms (includes launch, excludes compile):', {k:round(statistics.median(v),2) for k,v in times.items()})
    return truth,records

if __name__=='__main__':
    control=json.loads((HERE/'control.json').read_bytes())
    require([(x['positive'],x['active'],x['exit'],'LeakSanitizer: detected memory leaks' in x['stderr'])
             for x in control['runs']]==[(False,0,0,False),(True,1,23,True)], 'active control')
    dirs=[Path(p) for p in sys.argv[1:]] or [HERE/'results',HERE/'repeat']
    baseline=check(dirs[0])
    for other in dirs[1:]:
        require(check(other)==baseline,'different observations or verdicts')
    if len(sys.argv)==1:
        import xml.etree.ElementTree as ET
        here=HERE/'static-followup'
        for platform,count in [('linux',33),('win',24)]:
            suite=ET.parse(here/('ctest-'+platform+'.xml')).getroot()
            require(len(suite.findall('testcase'))==count and all(suite.get(k)=='0' for k in
                    ('skipped','disabled','failures')) and
                    suite.find("testcase[@name='static_owner_regression']") is not None,platform)
        ctl=json.loads((here/'control.json').read_bytes())
        require([(x['active'],x['exit']) for x in ctl['runs']]==[(0,0),(1,23)],'follow-up control')
        newer=check(here/'first',FOLLOWUP)
        require(check(here/'repeat',FOLLOWUP)==newer,'unstable follow-up')
        require(newer[0]==baseline[0],'oracle changed')
        for old,new in zip(baseline[1],newer[1]):
            require(old['id']==new['id'],new['id'])
            if old['id'].startswith('cache_static_'):
                require(old['scores']['default'] is None and old['scores']['contract'] is None,old)
                require(new['scores']==dict(default=False,contract=old['positive'],exit=False,scan=False),new)
            else:
                require(old==new,new)
    print('PASS: independent destructor oracle, input traces, LSan reports, witnesses, deadlines and unknowns')
