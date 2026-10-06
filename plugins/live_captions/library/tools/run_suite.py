"""Sequential GPU measurements: running benchmarks concurrently invalidates timings."""
from pathlib import Path
import subprocess, wave, json, sys, time
root=Path(__file__).resolve().parents[1]
research=root.parent/'research'
exe=root/'build/bin/Release/mn_bench.exe'
asr=research/'models/asr-q8.gguf'; diar=research/'models/diar-q8.gguf'
audio=root/'tests/audio';audio.mkdir(exist_ok=True)
with wave.open(str(research/'audio/ami-60s.wav'),'rb') as f:
    params=f.getparams();raw=f.readframes(f.getnframes())
for name,content in [('ami-shift',raw[16000*2*15:]+raw[:16000*2*15]),('silence',bytes(len(raw)))]:
    with wave.open(str(audio/f'{name}.wav'),'wb') as f:f.setparams(params);f.writeframes(content)
ami=research/'audio/ami-60s.wav';zh=research/'audio/chinese-public.wav';shift=audio/'ami-shift.wav';silence=audio/'silence.wav'
cases=[
 ('single-zh',[zh],[]),('single-en',[ami],[]),('single-shift',[shift],[]),
 ('mixed-2',[zh,ami],[]),('mixed-4',[zh,ami,shift,silence],[]),
 ('paced-1',[ami],['--paced']),('paced-2',[zh,ami],['--paced','--duration','60']),
 ('paced-4',[zh,ami,shift,silence],['--paced','--duration','60']),
 ('low-latency-diar',[ami],['--paced','--diar-chunk','4']),
 ('slow-consumer',[ami],['--slow-consumer']),('long-5min',[ami],['--duration','300'])]
selected=sys.argv[1:]
for name,files,options in cases:
    if selected and name not in selected:continue
    prefix=root/'results'/name
    print('START',name,flush=True)
    with (prefix.with_suffix('.log')).open('w',encoding='utf-8') as log:
        p=subprocess.run([str(exe),'replay',str(asr),str(diar),str(prefix),*map(str,files),*options],stdout=log,stderr=log)
    if p.returncode:raise RuntimeError(f'{name} failed: {p.returncode}')
    print('PASS',name,flush=True)
