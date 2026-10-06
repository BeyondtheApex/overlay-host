"""Score meeting diagnostics and wall-clock native benchmark traces."""
import collections,json,os,sys
from pathlib import Path
from score import errors,aggregate,compare,tokens
ROOT=Path(os.environ.get('MN_EVAL_ROOT','F:/ai-evaluation/nemotron-v10'))
sys.path.insert(0,str(ROOT/'python-deps'))
import numpy as np
from scipy.optimize import linear_sum_assignment
from rapidfuzz.distance import Levenshtein

def diarization(row,activity):
    n=round(row['duration']*100)
    speakers=sorted({r['speaker'] for r in row['reference_turns']})
    ref=np.zeros((n,len(speakers)),dtype=np.int32);hyp=np.zeros((n,8),dtype=np.int32)
    for r in row['reference_turns']:
        ref[max(0,round(r['start']*100)):min(n,round(r['end']*100)),speakers.index(r['speaker'])]=1
    for a,b,mask in activity:
        hyp[max(0,round(a/10)):min(n,round(b/10))]=[(mask>>j)&1 for j in range(8)]
    ri,hi=linear_sum_assignment(-(ref.T@hyp))
    correct=(ref[:,ri]*hyp[:,hi]).sum(axis=1)
    nr,nh=ref.sum(axis=1),hyp.sum(axis=1)
    miss=np.maximum(0,nr-nh).sum()/100;fa=np.maximum(0,nh-nr).sum()/100
    confusion=(np.minimum(nr,nh)-correct).sum()/100;total=nr.sum()/100
    return dict(miss_s=miss,false_alarm_s=fa,confusion_s=confusion,reference_speaker_s=total,
                DER=(miss+fa+confusion)/max(total,.001),reference_speakers=len(speakers),
                detected_speakers=int(np.count_nonzero(hyp.sum(axis=0))),overlap_wall_s=float(np.count_nonzero(nr>1)/100))

def percentile(values,p):return float(np.quantile(values,p)) if values else None

def speaker_cer(row,finals):
    ref=collections.defaultdict(str);hyp=collections.defaultdict(str)
    covered=[];transcripts=[];unknown=total=0
    for turn in row['reference_turns']:ref[turn['speaker']]+=turn['text']
    for event in sorted(finals.values(),key=lambda e:e['utterance']):
        transcripts.append(event['text'])
        for token in event['tokens']:
            hyp[token['speaker']]+=token['text'];covered.append(token['text'])
            size=len(tokens(token['text'],'cmn_hans_cn'));total+=size
            if token['speaker']==0:unknown+=size
    if tokens(''.join(covered),'cmn_hans_cn')!=tokens(''.join(transcripts),'cmn_hans_cn'):
        return dict(available=False,reason='Token text does not fully cover transcript')
    a=[tokens(v,'cmn_hans_cn') for v in ref.values()];b=[tokens(v,'cmn_hans_cn') for v in hyp.values()]
    n=max(len(a),len(b));a+=[[] for _ in range(n-len(a))];b+=[[] for _ in range(n-len(b))]
    costs=np.array([[Levenshtein.distance(x,y) for y in b] for x in a])
    ri,hi=linear_sum_assignment(costs);err=int(costs[ri,hi].sum());den=sum(map(len,a))
    return dict(available=True,errors=err,reference_characters=den,cpCER=err/max(1,den),unknown_character_fraction=unknown/max(1,total))

def main():
    directory=Path(sys.argv[1]);report={'meetings':{},'paced':{}}
    models={}
    for model in ['baseline','v10']:
        path=directory/f'{model}-aishell4-windows.jsonl'
        if not path.exists():continue
        rows=list(map(json.loads,path.read_text(encoding='utf-8').splitlines()))
        activity=collections.defaultdict(list);finals=collections.defaultdict(dict)
        for line in path.with_suffix('.events.jsonl').open(encoding='utf-8'):
            e=json.loads(line)
            if e.get('type')=='activity':activity[e['id']].extend(e['frames'])
            elif e.get('flags',0)&1:finals[e['id']][e['utterance']]=e
        for row in rows:
            row['score']=errors(row['reference'],row['hypothesis'],'cmn_hans_cn')
            row['diarization']=diarization(row,activity[row['id']])
            row['speaker_attributed_cer']=speaker_cer(row,finals[row['id']])
        models[model]={r['id']:r for r in rows}
        totals={k:sum(r['diarization'][k] for r in rows) for k in ['miss_s','false_alarm_s','confusion_s','reference_speaker_s','overlap_wall_s']}
        totals['DER']=sum(totals[k] for k in ['miss_s','false_alarm_s','confusion_s'])/max(.001,totals['reference_speaker_s'])
        cp=[r['speaker_attributed_cer'] for r in rows]
        cp_summary=dict(all_available=all(r['available'] for r in cp))
        if cp_summary['all_available']:
            cp_summary.update(errors=sum(r['errors'] for r in cp),reference_characters=sum(r['reference_characters'] for r in cp))
            cp_summary['cpCER']=cp_summary['errors']/max(1,cp_summary['reference_characters'])
        report['meetings'][model]=dict(asr_flattened_CER=aggregate(rows),speaker_attributed_cer=cp_summary,diarization=totals,duration_s=sum(r['duration'] for r in rows))
        (directory/f'{model}-meeting-details.json').write_text(json.dumps(rows,ensure_ascii=False,indent=2),encoding='utf-8')
    if len(models)==2:report['meetings']['comparison']=compare(models['baseline'],models['v10'])
    for model in ['baseline','v10']:
        for n in [1,2,4]:
            prefix=directory/f'{model}-paced-{n}';summary=prefix.with_suffix('.summary.json')
            if not summary.exists():continue
            r=json.loads(summary.read_text());seen={};revisions={};errors_count=0;finals={};first_revisions={}
            for line in prefix.with_suffix('.events.jsonl').open(encoding='utf-8'):
                e=json.loads(line)
                if e['type']==4:errors_count+=1
                if e['type']!=1:continue
                key=(e['stream'],e['utterance']);assert e['revision']>revisions.get(key,0);revisions[key]=e['revision']
                first_revisions.setdefault(key,e['elapsed_ms'])
                if e['flags']&1:finals[key]=e
                for t in e['tokens']:
                    key=(e['stream'],e['utterance'],t['start'],t['text'])
                    delay=e['elapsed_ms']-t['end']
                    seen.setdefault(key,[delay,None])
                    if t['flags']&2 and seen[key][1] is None:seen[key][1]=delay
            first=[v[0] for v in seen.values()];stable=[v[1] for v in seen.values() if v[1] is not None]
            final_delays=[e['elapsed_ms']-max(t['end'] for t in e['tokens']) for e in finals.values() if e['tokens']]
            r.update(first_token_p50_ms=percentile(first,.5),first_token_p95_ms=percentile(first,.95),
                     speaker_stable_p95_ms=percentile(stable,.95),error_events=errors_count,
                     final_text_p95_ms=percentile(final_delays,.95),final_utterances=len(finals),
                     punctuated_final_utterances=sum(e['text'].rstrip().endswith(tuple('.!?。！？')) for e in finals.values()))
            assert all(x['processed_frames']==round(x['audio_s']*16000) for x in r['results'])
            report['paced'][f'{model}-{n}']=r
    report['concurrent_text_consistency']={}
    for model in ['baseline','v10']:
        if f'{model}-1' not in report['paced']:continue
        baseline=report['paced'][f'{model}-1']['results'][0]
        report['concurrent_text_consistency'][model]={}
        for n in [2,4]:
            if f'{model}-{n}' in report['paced']:
                actual=report['paced'][f'{model}-{n}']['results'][0]
                assert actual['source']==baseline['source']
                report['concurrent_text_consistency'][model][str(n)]=Levenshtein.distance(tokens(baseline['text']),tokens(actual['text']))
    (directory/'pipeline-scores.json').write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8')
    print(json.dumps(report,ensure_ascii=False,indent=2))

if __name__=='__main__':main()
