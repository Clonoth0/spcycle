"""Offline consistency checks for the slide claims and required_live replay."""
from collections import Counter
import json
from pathlib import Path
import re
import xml.etree.ElementTree as ET

from replay import PAGE, ROOT, TESTS, check, digest

acc = ROOT / 'acceptance'


def read(path):
    return json.loads((acc / path).read_bytes())


def main():
    data = json.loads(PAGE.read_text(encoding='utf-8').split(
        '<script id="evidence" type="application/json">')[1].split('</script>')[0])
    check(data['source'] == digest(TESTS/'variant_cases.cpp'), 'regenerate the demo for this source')
    cycles = data['cycles']
    check(len(cycles)==2 and {c['witness']['drop'] for c in cycles}=={False,True}
          and all(c['boundary']==100 and c['writes']==[95,96] and not c['roots']
                  and c['ownership']=='retained' for c in cycles), 'required_live exit diagnostics')
    result = data['cegis']
    check(result['status'] == 'VERIFIED_WITHIN_BOUNDS' and result['minimum_verified_cost'] == 5, 'repair status')
    check([(r['fields'],r['cost'],r['blocked']) for r in result['iterations']] ==
          [(['Node::a'],1,True),(['Node::b'],5,False)], 'repair sequence')
    receipt = data['evidence'][0]
    check(receipt['verdict']=='confirmed' and receipt['request']['counterexample']['witness']['drop'] is True,
          'unconfirmed counterexample')
    x, y = data['witness']
    check(y < x < 0, 'SMT witness')
    for version, observations in data['runs'].items():
        for bit in ['0','1']:
            r = observations[bit]
            check(r['result']==0 and r['live']==(2 if version=='original' else 0) and
                  r['destroyed']==2-r['live'] and r['atCheck']==(version!='a' or bit=='0'), 'native verdict')
            for step,(h,t,destroyed) in enumerate(r['frames']):
                # Count stack roots and strong incoming edges separately.
                expected_h = int(step<6) + int(step>=3 and version!='b' and t>0)
                expected_t = int(0<step<6 and (step<4 or bit=='0')) + int(step>=2 and version!='a' and h>0)
                check(h==expected_h and t==expected_t and destroyed==(h==0)+(step>0 and t==0), 'reference counts')
    check(data['runs']['original']['1']['frames']==[[1,0,0],[1,1,0],[1,2,0],[2,2,0],
                                                    [2,1,0],[2,1,0],[1,1,0]], 'slide 4')
    rows=read('phase8/scores.json')['rows']
    truth=read('phase8/inputs/truth.json')
    paths={x['entry']:x for x in truth if x['suite']=='paths'}
    check(len(paths)==36 and all(len(x['native_exit_bits_x_major'])==64 and
          any(x['native_exit_bits_x_major'])==x['positive'] for x in paths.values()), 'path oracle')
    families={'range','relation','cast','bits','call','defined'}
    check(Counter((x['family'],x['positive']) for x in paths.values())==
          {(family,positive):3 for family in families for positive in (True,False)},
          'six families of three paired path tests')
    for mode, expected in [('B0',(8,9,19)),('B1',(6,0,30)),('B2',(36,0,0))]:
        group=[r for r in rows if r['suite']=='paths' and r['mode']==mode]
        check(len(group)==36 and {r['entry'] for r in group}==set(paths), mode+' path population')
        cells=Counter(r['cell'] for r in group)
        check((cells['TP']+cells['TN'],cells['FP'],cells['U+']+cells['U-'])==expected,mode)
    oracles={x['entry']:x['oracle'] for x in truth if x['suite']=='repairs'}
    check(set(oracles)=={f'edit_{shape:02d}_{variant}' for shape in range(10) for variant in range(3)},
          'ten repair graphs and three variants')
    check(len(oracles)==30 and all(len(o['observations'])==2 for table in oracles.values()
          for o in table.values()), 'repair inputs')
    feasible={name for name,table in oracles.items() if any(o['feasible'] for o in table.values())}
    check(len(feasible)==26, 'feasible denominator')
    for mode,count in [('B4',15),('B5',26)]:
        group=[r for r in rows if r['suite']=='repairs' and r['mode']==mode]
        check(len(group)==30 and sum(r['accepted'] is True for r in group)==count,mode)
        check({r['entry'] for r in group}==set(oracles), mode+' repair population')
        check(all(oracles[r['entry']][str(r['mask'])]['feasible'] for r in group if r['accepted']),
              mode+' accepted field sets')
        if mode=='B5':
            check({r['entry'] for r in group if r['repair']=='NO_REPAIR_IN_CURRENT_SPACE'}==
                  set(oracles)-feasible, 'infeasible')
    for group,expected in [('m3',(4,1,1,1,0,6)),('m3-dispatch-holdout',(4,0,0,0,0,8)),
                           ('m3-generalization',(9,5,4,5,0,8)),('m3-fourth',(9,9,9,9,0,0))]:
        cases=read(group+'/scores.json')['rows']
        positive=[c for c in cases if c['positive']]
        metric=(len(positive),sum(c['detection']=='cycle' for c in positive),
                sum(bool(c.get('repair') or c.get('actual_repair')) for c in positive),
                sum(c['detection']=='clear' and not c['positive'] for c in cases),
                sum(c['detection']=='cycle' and not c['positive'] for c in cases),
                sum(c['detection']=='unknown' for c in cases))
        check(metric==expected and len(cases)==2*len(positive),group)
    for platform,count in [('linux',32),('win',23)]:
        suite=ET.parse(acc/'m3-fourth'/('ctest-'+platform+'.xml')).getroot()
        check(len(suite.findall('testcase'))==count and all(suite.get(k)=='0' for k in ['failures','skipped','disabled']),platform)
    for mode in read('m3-fourth/legacy.json').values():
        check([sum(r[k] for r in mode['summary']) for k in ['TP','TN','FP','FN','unknown']]==[19,25,0,0,3],'legacy')
    attempts=read('m3-fourth/diagnostics/bus_early_drop_retain/candidate.json')['attempts']
    check([(a['atoms'][0]['owner'],a['verification']['status']) for a in attempts]==
          [('service','REJECTED'),('request','VERIFIED_WITHIN_BOUNDS')],'exit-reset')
    # Slide 27 explains an actual diagnostic with two writes on one line.
    case = read('classroom/results/trigger.json')
    result = case['analysis']
    check(result['analysis_status']=='complete' and result['boundary_reached']
          and case['row']['alive']==[0,2], 'trigger native replay')
    cycle, = result['diagnostics']
    check(cycle['witness']=={'flag':True} and cycle['boundary_line']==21 and
          cycle['ownership']=='retained' and not cycle['roots'], 'trigger exit')
    lines = {o['id']:o['allocation']['line'] for o in cycle['objects']}
    check(sorted((lines[e['from']], lines[e['to']], e['write']['line'], e['write']['column'])
                 for e in cycle['edges'])==[(17,18,20,5),(18,17,20,25)], 'trigger cycle edges')
    # Verify all local relative Markdown links across top-level docs and acceptance reports.
    doc_files = [ROOT / 'README.md', ROOT / 'SPECIFICATION.md', acc / '验收报告.md',
                 *sorted((ROOT / 'docs').glob('*.md'))]
    broken_links = []
    for doc in doc_files:
        if not doc.exists():
            continue
        for lineno, text in enumerate(doc.read_text(encoding='utf-8').splitlines(), 1):
            for match in re.finditer(r'\[[^\]]+\]\(([^)#]+)(?:#[^)]*)?\)', text):
                target = match.group(1).strip()
                if not target or target.startswith(('http://', 'https://', 'mailto:')):
                    continue
                if not (doc.parent / target).resolve().exists():
                    broken_links.append(f'{doc.relative_to(ROOT)}:{lineno} -> {target}')
    check(not broken_links, 'broken markdown links: ' + '; '.join(broken_links[:5]))
    print('OK: diagnostic edges, native counts, CEGIS, SMT, ablations, four first scores, CTest, legacy results and doc links')


if __name__=='__main__':
    main()
