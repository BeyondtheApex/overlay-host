"""Prepare deterministic single-microphone windows from all AISHELL-4 test meetings.

No beamforming/downmix across array microphones: channel 0 is fixed for all cases.
References include every overlapping speaker, sorted by turn onset. This flattened
score is a diagnostic, not an official overlap-aware AISHELL leaderboard score.
"""
import collections, hashlib, json, os, re, sys
from pathlib import Path
ROOT=Path(os.environ.get('MN_EVAL_ROOT','F:/ai-evaluation/nemotron-v10'))
sys.path.insert(0,str(ROOT/'python-deps'))
import numpy as np
import soundfile as sf

def intervals(path):
    content=path.read_text(encoding='utf-8-sig')
    rows=[]
    for block in re.split(r'\n\s*item \[\d+\]:',content)[1:]:
        speaker=re.search(r'name = "([^"]+)"',block).group(1)
        for a,b,text in re.findall(r'intervals \[\d+\]:\s*xmin = ([\d.]+)\s*xmax = ([\d.]+)\s*text = "((?:[^"]|"")*)"',block):
            text=re.sub(r'<[^>]*>','',text.replace('""','"')).strip()
            if text:rows.append(dict(start=float(a),end=float(b),speaker=speaker,text=text))
    return sorted(rows,key=lambda r:(r['start'],r['end'],r['speaker']))

def main():
    sys.stdout.reconfigure(encoding='utf-8')
    base=ROOT/'downloads/aishell4/test';out=ROOT/'audio/aishell4';out.mkdir(parents=True,exist_ok=True)
    entries=[];paced=[];details=[]
    files=sorted((base/'wav').glob('*.flac'))
    assert len(files)==20, f'Need all 20 test recordings, found {len(files)}'
    for path in files:
        turns=intervals(base/'TextGrid'/f'{path.stem}.TextGrid');info=sf.info(path)
        assert info.samplerate==16000 and info.channels==8
        # Middle 90 seconds avoids speaker-ID introductions. Move edges outwards
        # to include complete annotated turns, including chains of overlapping turns.
        start=round(info.duration*.45);end=start+90
        for _ in range(len(turns)):
            crossing=[r for r in turns if r['start']<end and r['end']>start]
            new_start=min([start]+[r['start'] for r in crossing]);new_end=max([end]+[r['end'] for r in crossing])
            if new_start==start and new_end==end:break
            start,end=new_start,new_end
        start_frame=int(start*16000);end_frame=round(end*16000)
        pcm,sr=sf.read(path,start=start_frame,stop=end_frame,dtype='float32',always_2d=True)
        destination=out/f'{path.stem}.wav';sf.write(destination,pcm[:,0],sr,subtype='PCM_16')
        selected=[dict(r,start=r['start']-start,end=r['end']-start) for r in turns if r['start']<end and r['end']>start]
        row=dict(id=path.stem,dataset='aishell4-windows',path=str(destination),reference=' '.join(r['text'] for r in selected),
                 duration=len(pcm)/sr,language='cmn_hans_cn',session=path.stem,source_start_s=start,
                 microphone_channel=0,reference_turns=selected)
        entries.append(row)
        details.append(dict(id=path.stem,source=str(path),source_duration_s=info.duration,start_s=start,end_s=end,
                            speakers=len(set(r['speaker'] for r in selected)),duration_s=len(pcm)/sr))
    (ROOT/'manifests/aishell4-windows.jsonl').write_text(''.join(json.dumps(r,ensure_ascii=False)+'\n' for r in entries),encoding='utf-8')
    (ROOT/'aishell4-selection.json').write_text(json.dumps(details,ensure_ascii=False,indent=2),encoding='utf-8')
    # Four distinct recordings, one from each selected room/session, exactly 120s.
    names=['L_R003S01C02','L_R004S01C01','M_R003S01C01','S_R003S01C01']
    for name in names:
        pcm,sr=sf.read(base/'wav'/f'{name}.flac',start=120*16000,stop=240*16000,dtype='float32',always_2d=True)
        path=out/f'paced-{name}.wav';sf.write(path,pcm[:,0],sr,subtype='PCM_16')
        paced.append(dict(id=name,dataset='aishell4-paced',path=str(path),reference='',duration=120,
                          language='cmn_hans_cn',session=name))
    (ROOT/'manifests/aishell4-paced.jsonl').write_text(''.join(json.dumps(r)+'\n' for r in paced),encoding='utf-8')
    print('Prepared',len(entries),'windows',sum(r['duration'] for r in entries)/60,'minutes; four distinct paced files')

if __name__=='__main__':main()
