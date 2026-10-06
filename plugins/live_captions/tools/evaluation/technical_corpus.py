"""Fixed source-stratified technical-term sample from public GigaSpeechBench AIT-CH."""
import io,json,os,sys,tarfile
from pathlib import Path
ROOT=Path(os.environ.get('MN_EVAL_ROOT','F:/ai-evaluation/nemotron-v10'))
sys.path.insert(0,str(ROOT/'python-deps'))
import numpy as np
import soundfile as sf

def main():
    sys.stdout.reconfigure(encoding='utf-8')
    base=ROOT/'downloads/gigaspeechbench';meta=json.loads((base/'metadata.json').read_text(encoding='utf-8'))
    selected=[]
    for audio in sorted(meta['audios'],key=lambda a:a['aid']):
        eligible=[s for s in audio['segments'] if s.get('entities') and 2<=float(s['end_time'])-float(s['begin_time'])<=30]
        indices=np.linspace(0,len(eligible)-1,min(20,len(eligible)),dtype=int) if eligible else []
        for i in indices:selected.append(dict(eligible[i],aid=audio['aid']))
    selection_file=ROOT/'technical-selection.json'
    selection_file.write_text(json.dumps(dict(dataset='speechcolab/GigaSpeechBench',revision='680d3057641b7507a1ef14974407c7b0a7964e64',
        rule='Per source: up to 20 entity-bearing segments, duration 2-30s, equally spaced by chronological index. Selected before predictions.',
        selected=selected),ensure_ascii=False,indent=2),encoding='utf-8')
    archive=base/'audio.tar.gz'
    if not archive.exists():
        print('Selection saved; audio download incomplete');return
    out=ROOT/'audio/gigaspeechbench';out.mkdir(parents=True,exist_ok=True)
    rows=[];by_source={a['aid']:[s for s in selected if s['aid']==a['aid']] for a in meta['audios']}
    with tarfile.open(archive) as tar:
        for member in tar:
            if not member.isfile():continue
            stem=Path(member.name).stem
            matching=[aid for aid in by_source if aid==stem or aid.split('#')[-1]==stem]
            if not matching:continue
            assert len(matching)==1,(member.name,matching)
            aid=matching[0]
            pcm,sr=sf.read(io.BytesIO(tar.extractfile(member).read()),dtype='float32',always_2d=True)
            if pcm.shape[1]>1:pcm=pcm.mean(axis=1)
            else:pcm=pcm[:,0]
            for s in by_source[aid]:
                clip=pcm[round(float(s['begin_time'])*sr):round(float(s['end_time'])*sr)]
                if sr!=16000:
                    import soxr
                    clip=soxr.resample(clip,sr,16000,quality='HQ')
                identifier=s['sid'].replace('#','_');path=out/(identifier+'.wav')
                sf.write(path,clip,16000,subtype='PCM_16')
                rows.append(dict(id=identifier,dataset='gigaspeechbench-ait-ch',path=str(path),reference=s['text'],
                                 entities=s['entities'],duration=len(clip)/16000,language='mixed',session=aid,
                                 original_sid=s['sid'],source_begin_s=float(s['begin_time']),source_end_s=float(s['end_time'])))
    assert len(rows)==len(selected),(len(rows),len(selected))
    rows.sort(key=lambda r:(r['session'],r['source_begin_s']))
    (ROOT/'manifests/gigaspeechbench-ait-ch.jsonl').write_text(''.join(json.dumps(r,ensure_ascii=False)+'\n' for r in rows),encoding='utf-8')
    print(len(rows),'segments',sum(r['duration'] for r in rows)/60,'minutes',len(set(r['session'] for r in rows)),'sources')

if __name__=='__main__':main()
