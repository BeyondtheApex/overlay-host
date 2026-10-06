"""Correctness, latency and diarization scoring from native ABI event traces."""
from pathlib import Path
import json, re, itertools, sys
root=Path(__file__).resolve().parents[1]
def read(name):return json.loads((root/'results'/f'{name}.summary.json').read_text(encoding='utf-8'))
def events(name):
    with (root/'results'/f'{name}.events.jsonl').open(encoding='utf-8') as f:
        for line in f:yield json.loads(line)
def words(s):return re.findall(r"[a-z0-9]+(?:'[a-z]+)?|[\u3400-\u9fff]",s.lower())
def edit(a,b):
    row=list(range(len(b)+1))
    for i,x in enumerate(a,1):
        out=[i]
        for j,y in enumerate(b,1):out.append(min(out[-1]+1,row[j]+1,row[j-1]+(x!=y)))
        row=out
    return row[-1]
def percentile(v,p):return sorted(v)[min(len(v)-1,int(p*(len(v)-1)))] if v else None
report={}
single={n:read(n)['results'][0] for n in ('single-zh','single-en','single-shift')}
for name,keys in [('mixed-2',['single-zh','single-en']),('mixed-4',['single-zh','single-en','single-shift',None])]:
    comparisons=[]
    for r,k in zip(read(name)['results'],keys):
        a=words(single[k]['text']) if k else [];b=words(r['text'])
        comparisons.append({'baseline':k,'edit_distance':edit(a,b),'baseline_tokens':len(a),'nonempty':bool(b)})
    report[name]=comparisons
assert single['single-zh']['text']=='欢迎大家来体验达摩院推出的语音识别模型'
for case in ('single-zh','single-en','single-shift','mixed-2','mixed-4','paced-1','paced-2','paced-4','low-latency-diar','slow-consumer','long-5min'):
    if not (root/'results'/f'{case}.summary.json').exists():continue
    summary=read(case);seen={};finals={};last_seq={};activity={};revs={};all_first=[];all_stable=[];cjk=False
    for e in events(case):
        sid=e['stream'];key=(sid,e['utterance'])
        if e['type']==1:
            old=revs.get(key,0)
            if e['revision']<=old:report.setdefault('revision_errors',[]).append([case,key,old,e['revision']])
            revs[key]=e['revision']
            for t in e['tokens']:
                assert t['start']<=t['end'] and 0<=t['speaker']<=8
                tk=(sid,t['start'],t['text'])
                delay=e['elapsed_ms']-t['end']
                if tk not in seen:seen[tk]=[delay,None]
                if t['flags']&2 and seen[tk][1] is None:seen[tk][1]=delay
                if len(e['tokens'])>1 and re.search('[\u3400-\u9fff]',t['text']):cjk=True
            if e['flags']&1:finals[key]=e
        if e['type']==2:
            activity.setdefault(sid,[]).extend(e['activity'])
    for first,stable in seen.values():
        all_first.append(first)
        if stable is not None:all_stable.append(stable)
    for key,e in finals.items():assert e['flags']&2,(case,'unstable final',key)
    report.setdefault('validation',{})[case]={'final_utterances':len(finals),'cjk_token_timing':cjk,'first_token_delay_p50_ms':percentile(all_first,.5) if summary['paced'] else None,'first_token_delay_p95_ms':percentile(all_first,.95) if summary['paced'] else None,'speaker_stable_delay_p95_ms':percentile(all_stable,.95) if summary['paced'] else None}
    if case in ('single-en','low-latency-diar'):
        # Ten-millisecond frame DER, zero collar, overlapping reference included.
        ref=[set() for _ in range(6000)]
        lines=(root.parent/'research/ami-reference.rttm').read_text().splitlines()
        names=sorted({x.split()[7] for x in lines})
        for line in lines:
            p=line.split();a=float(p[3]);b=a+float(p[4]);who=names.index(p[7])
            for f in range(max(0,round(a*100)),min(6000,round(b*100))):ref[f].add(who)
        hyp=[set() for _ in ref]
        for row in activity[1]:
            a,b,mask,*probs=row
            for f in range(max(0,round(a/10)),min(6000,round(b/10))):hyp[f]={j for j in range(8) if mask&(1<<j)}
        used=sorted(set().union(*hyp));matrix=[[sum(i in r and j in h for r,h in zip(ref,hyp)) for j in used] for i in range(len(names))]
        # At most 8 model slots; maximize correctly overlapping reference time.
        best=-1;mapping={}
        for assignment in itertools.permutations(range(max(len(names),len(used))),len(used)):
            score=sum(matrix[i][j] for j,i in enumerate(assignment) if i<len(names))
            if score>best:best=score;mapping={used[j]:i for j,i in enumerate(assignment)}
        miss=fa=conf=total=0
        for r,h in zip(ref,hyp):
            mapped={mapping[j] for j in h};correct=len(r&mapped);miss+=max(0,len(r)-len(h));fa+=max(0,len(h)-len(r));conf+=min(len(r),len(h))-correct;total+=len(r)
        report.setdefault('diarization',{})[case]={'collar_ms':0,'overlap_included':True,'reference_speakers':len(names),'detected_speakers':len(used),'mapping':{str(j+1):names[i] if i<len(names) else 'unmatched' for j,i in mapping.items()},'miss_s':miss/100,'false_alarm_s':fa/100,'confusion_s':conf/100,'reference_speaker_s':total/100,'DER':(miss+fa+conf)/total}
report['note']='ASR edit distances compare concurrent runs to single-stream baselines, not recognition accuracy; latency is relative to RNNT token emission times, not human-aligned speech boundaries.'
reference=json.loads((root.parent/'research/audio/ami-reference.json').read_text())
reference_text=' '.join(x['words'] for x in reference if x['end_time']>0 and x['start_time']<60)
refwords=words(reference_text);hypwords=words(single['single-en']['text'])
report['asr_reference']={'dataset':'AMI en2002d 60s','normalization':'lowercase, remove punctuation, preserve apostrophes; reference turns concatenated in supplied order, overlaps included','reference_words':len(refwords),'hypothesis_words':len(hypwords),'edit_distance':edit(refwords,hypwords),'WER':edit(refwords,hypwords)/len(refwords),'caution':'overlapping speech is flattened and not source-separated; one short sample is not a general accuracy estimate'}
(root/'results/analysis.json').write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8')
print(json.dumps(report,ensure_ascii=False,indent=2))
assert not report.get('revision_errors'),report.get('revision_errors')
for case in ('mixed-2','mixed-4'):assert all(x['edit_distance']==0 for x in report[case]),report[case]
