"""Evaluate the deployed C ABI, preserving all references, hypotheses and stream errors.

Unpaced tests still use the real streaming decoder; they measure throughput, not
live subtitle latency. Use --paced for wall-clock latency and concurrency tests.
"""
import argparse, ctypes as C, hashlib, json, os, sys, time
from pathlib import Path
ROOT = Path(os.environ.get('MN_EVAL_ROOT', 'F:/ai-evaluation/nemotron-v10'))
sys.path.insert(0, str(ROOT / 'python-deps'))
import numpy as np
import soundfile as sf
import psutil

U32, U64, I32, I64, PTR = C.c_uint32, C.c_uint64, C.c_int32, C.c_int64, C.c_void_p
class EngineConfig(C.Structure):
    _fields_ = [('size',U32),('abi_version',U32),('asr_model',C.c_char_p),('diar_model',C.c_char_p),
                ('gpu_index',I32)]+[(x,U32) for x in ['max_streams','audio_queue_ms','event_capacity','endpoint_ms','cpu_threads','diar_chunk_frames','max_utterance_ms']]
class StreamConfig(C.Structure):
    _fields_ = [('size',U32),('abi_version',U32),('user_tag',U64),('language',C.c_char_p)]+[(x,U32) for x in ['sample_rate','channels','diarization','reserved']]+[('boost_phrases',PTR),('boost_phrase_count',U32),('boost',C.c_float),('timeline_origin_ns',U64)]
class Token(C.Structure):
    _fields_ = [('start_ms',I64),('end_ms',I64),('text',C.c_char_p),('speaker',U32),('flags',U32),('speaker_probability',C.c_float),('reserved',U32)]
class Activity(C.Structure):
    _fields_ = [('start_ms',I64),('end_ms',I64),('speaker_mask',U32),('reserved',U32),('probabilities',C.c_float*8)]
class Event(C.Structure):
    _fields_ = [(x,U32) for x in ['size','abi_version','type','flags']]+[(x,U64) for x in ['sequence','stream_id','user_tag','utterance_id','revision']]+[('audio_ms',I64),('emitted_monotonic_ns',U64),('text',C.c_char_p),('tokens',C.POINTER(Token)),('token_count',U32),('activity_count',U32),('activity',PTR),('status',I32),('state',U32),('timeline_origin_ns',U64)]
class Stats(C.Structure):
    _fields_ = [(x,U32) for x in ['size','abi_version','state','event_queue_depth']]+[(x,U64) for x in ['received_frames','processed_frames','rejected_frames','queue_frames','inference_calls','inference_ns','max_inference_ns','max_queue_frames','partials_coalesced']]+[('compute_histogram',U64*16)]
assert [C.sizeof(x) for x in [EngineConfig,StreamConfig,Event,Stats,Token]] == [56,64,120,216,40]

def text(value): return value.decode('utf-8') if value else ''

class Native:
    def __init__(self, dll):
        self.directory = os.add_dll_directory(str(Path(dll).parent))
        self.lib = C.CDLL(str(dll))
        signatures = {
            'mn_last_error':([],C.c_char_p), 'mn_monotonic_ns':([],U64),
            'mn_engine_config_init':([C.POINTER(EngineConfig),U32],I32),
            'mn_stream_config_init':([C.POINTER(StreamConfig),U32],I32),
            'mn_engine_create':([C.POINTER(EngineConfig),C.POINTER(PTR)],I32),
            'mn_engine_warmup':([PTR],I32), 'mn_engine_destroy':([PTR],I32),
            'mn_stream_open':([PTR,C.POINTER(StreamConfig),C.POINTER(PTR)],I32),
            'mn_stream_push':([PTR,C.POINTER(C.c_float),U32],I32),
            'mn_stream_finish':([PTR],I32), 'mn_stream_destroy':([PTR],I32),
            'mn_stream_poll':([PTR,U32,C.POINTER(PTR)],I32),
            'mn_stream_stats':([PTR,C.POINTER(Stats)],I32),
            'mn_event_get':([PTR,C.POINTER(Event)],I32), 'mn_event_destroy':([PTR],None),
        }
        for name,(args,result) in signatures.items():
            f=getattr(self.lib,name); f.argtypes=args; f.restype=result
    def check(self, rc):
        if rc: raise RuntimeError(f'native {rc}: {text(self.lib.mn_last_error())}')

def run_group(native, engine, entries, args, trace):
    lib = native.lib; check = native.check; streams=[]
    for row in entries:
        pcm, sr = sf.read(row['path'], dtype='float32'); assert sr==16000 and pcm.ndim==1
        if args.tail_ms:pcm=np.concatenate([pcm,np.zeros(round(sr*args.tail_ms/1000),dtype='float32')])
        pcm=np.ascontiguousarray(pcm)
        config=StreamConfig();check(lib.mn_stream_config_init(C.byref(config),C.sizeof(config)))
        config.diarization=bool(args.diar);config.language=args.language.encode() if args.language else None
        handle=PTR();check(lib.mn_stream_open(engine,C.byref(config),C.byref(handle)))
        streams.append(dict(row=row,pcm=pcm,handle=handle,pos=0,finished=False,done=False,final={},
                            first=None,token_first={},stable_first={},revisions=0,backpressure=0))
    start=time.perf_counter(); clock=lib.mn_monotonic_ns(); cpu=time.process_time()
    peak_rss=peak_private=0;next_sample=0; proc=psutil.Process()
    try:
        while not all(s['done'] for s in streams):
            now=time.perf_counter()-start
            if now>max(120, max(len(s['pcm'])/16000 for s in streams)*4):raise TimeoutError('stream exceeded timeout')
            progressed=False
            for s in streams:
                if not s['finished'] and (not args.paced or s['pos']/16000<=now):
                    n=min(320 if args.paced else 2560,len(s['pcm'])-s['pos'])
                    if n:
                        chunk=s['pcm'][s['pos']:s['pos']+n]
                        rc=lib.mn_stream_push(s['handle'],chunk.ctypes.data_as(C.POINTER(C.c_float)),n)
                        if rc==5:s['backpressure']+=1
                        else:check(rc);s['pos']+=n;progressed=True
                    if s['pos']==len(s['pcm']):check(lib.mn_stream_finish(s['handle']));s['finished']=True
                while True:
                    handle=PTR();rc=lib.mn_stream_poll(s['handle'],0,C.byref(handle))
                    if rc in [6,8]:break
                    check(rc);progressed=True
                    try:
                        event=Event();event.size=C.sizeof(event);check(lib.mn_event_get(handle,C.byref(event)))
                        elapsed=(event.emitted_monotonic_ns-clock)/1e6
                        if event.type==4:raise RuntimeError(f'stream failed: {event.status} {text(event.text)}')
                        if event.type==3 and event.state==3:s['done']=True
                        if event.type==2 and trace:
                            activity=C.cast(event.activity,C.POINTER(Activity))
                            trace.write(json.dumps(dict(id=s['row']['id'],type='activity',
                                frames=[[activity[i].start_ms,activity[i].end_ms,activity[i].speaker_mask]
                                        for i in range(event.activity_count)]))+'\n')
                        if event.type==1:
                            value=text(event.text);s['revisions']+=1
                            if value and s['first'] is None:s['first']=elapsed
                            tokens=[]
                            for i in range(event.token_count):
                                t=event.tokens[i];word=text(t.text)
                                tokens.append(dict(text=word,start_ms=t.start_ms,end_ms=t.end_ms,speaker=t.speaker,flags=t.flags))
                                if word:
                                    key=(event.utterance_id,t.start_ms,word)
                                    s['token_first'].setdefault(key,elapsed-t.end_ms)
                                    if t.flags&2:s['stable_first'].setdefault(key,elapsed-t.end_ms)
                            if event.flags&1:s['final'][event.utterance_id]=value
                            if trace:trace.write(json.dumps(dict(id=s['row']['id'],utterance=event.utterance_id,revision=event.revision,
                                flags=event.flags,elapsed_ms=elapsed,audio_ms=event.audio_ms,text=value,tokens=tokens),ensure_ascii=False)+'\n')
                    finally:lib.mn_event_destroy(handle)
            if now>=next_sample:
                memory=proc.memory_info();peak_rss=max(peak_rss,memory.rss);peak_private=max(peak_private,memory.private)
                next_sample=now+0.2
            if not progressed:time.sleep(.001)
        wall=time.perf_counter()-start;used_cpu=time.process_time()-cpu;results=[]
        for s in streams:
            stats=Stats();stats.size=C.sizeof(stats);check(lib.mn_stream_stats(s['handle'],C.byref(stats)))
            assert stats.received_frames==stats.processed_frames==len(s['pcm']), 'accepted audio missing'
            r=dict(s['row']);r.update(hypothesis=' '.join(v for k,v in sorted(s['final'].items())),
                wall_s=wall,cpu_s=used_cpu,group_streams=len(streams),paced=args.paced,
                first_text_ms=s['first'],revisions=s['revisions'],backpressure_retries=s['backpressure'],
                processed_frames=stats.processed_frames,max_queue_ms=stats.max_queue_frames/16,
                inference_s=stats.inference_ns/1e9,peak_rss=peak_rss,peak_private=peak_private)
            if args.paced:
                r['first_token_delays_ms']=list(s['token_first'].values())
                r['speaker_stable_delays_ms']=list(s['stable_first'].values())
            results.append(r)
        return results
    finally:
        for s in streams:check(lib.mn_stream_destroy(s['handle']))

def main():
    sys.stdout.reconfigure(encoding='utf-8')
    p=argparse.ArgumentParser();p.add_argument('--model',required=True);p.add_argument('--manifest',required=True)
    p.add_argument('--output',required=True);p.add_argument('--diar');p.add_argument('--language',default='')
    p.add_argument('--dll',default='G:/ai/plugins/live_captions/build/bin/Release/meeting_native.dll')
    p.add_argument('--limit',type=int,default=0);p.add_argument('--paced',action='store_true');p.add_argument('--streams',type=int,default=1)
    p.add_argument('--trace',action='store_true');p.add_argument('--tail-ms',type=int,default=0);args=p.parse_args()
    out=Path(args.output);out.parent.mkdir(parents=True,exist_ok=True)
    rows=[json.loads(l) for l in Path(args.manifest).read_text(encoding='utf-8').splitlines() if l]
    if args.limit:rows=rows[:args.limit]
    done=set()
    if out.exists():done={r['id'] for r in map(json.loads,out.read_text(encoding='utf-8').splitlines())}
    rows=[r for r in rows if r['id'] not in done]
    if not rows:print('Already complete');return
    from validate_models import digest
    fingerprint=dict(model_sha256=digest(args.model),dll_sha256=digest(args.dll),
                     manifest_sha256=digest(args.manifest),language=args.language,
                     diar_sha256=digest(args.diar) if args.diar else None,tail_ms=args.tail_ms,paced=args.paced,streams=args.streams)
    if out.with_suffix('.meta.json').exists():
        previous=json.loads(out.with_suffix('.meta.json').read_text(encoding='utf-8'))
        if 'fingerprint' in previous:assert fingerprint==previous['fingerprint'],'Cannot resume with changed inputs/settings'
    native=Native(args.dll);lib=native.lib;check=native.check
    cfg=EngineConfig();check(lib.mn_engine_config_init(C.byref(cfg),C.sizeof(cfg)))
    cfg.asr_model=args.model.encode();cfg.diar_model=args.diar.encode() if args.diar else None
    engine=PTR();load=time.perf_counter();check(lib.mn_engine_create(C.byref(cfg),C.byref(engine)))
    load=time.perf_counter()-load;warm=time.perf_counter();check(lib.mn_engine_warmup(engine));warm=time.perf_counter()-warm
    metadata=dict(args=vars(args),load_s=load,warmup_s=warm,logical_cpus=os.cpu_count(),fingerprint=fingerprint,
                  dll_sha256=hashlib.sha256(Path(args.dll).read_bytes()).hexdigest(),
                  manifest_sha256=hashlib.sha256(Path(args.manifest).read_bytes()).hexdigest())
    out.with_suffix('.meta.json').write_text(json.dumps(metadata,indent=2),encoding='utf-8')
    trace=out.with_suffix('.events.jsonl').open('a',encoding='utf-8') if args.trace else None
    try:
        with out.open('a',encoding='utf-8') as f:
            for offset in range(0,len(rows),args.streams):
                for result in run_group(native,engine,rows[offset:offset+args.streams],args,trace):
                    f.write(json.dumps(result,ensure_ascii=False)+'\n')
                f.flush()
                if offset%25==0:print('PROGRESS',offset+1,'/',len(rows),result['hypothesis'][:100],flush=True)
    finally:
        if trace:trace.close()
        check(lib.mn_engine_destroy(engine))
    print('COMPLETE',out,flush=True)

if __name__=='__main__':main()
