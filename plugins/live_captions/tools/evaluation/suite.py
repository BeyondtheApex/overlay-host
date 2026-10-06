"""Run GPU cases sequentially, with resumable per-utterance output."""
import json, os, subprocess, sys, time
from pathlib import Path
ROOT=Path(os.environ.get('MN_EVAL_ROOT','F:/ai-evaluation/nemotron-v10'))
HERE=Path(__file__).resolve().parent
OUT=HERE.parents[1]/'results/nemotron-v10'
MODELS={'baseline':str(HERE.parents[1]/'models/asr-q8.gguf'),'v10':str(ROOT/'v10-q8.gguf')}
def run(model,corpus,extra=(),suffix=''):
    output=OUT/f'{model}-{corpus}{suffix}.jsonl'
    command=[sys.executable,str(HERE/'evaluate.py'),'--model',MODELS[model],
             '--manifest',str(ROOT/'manifests'/f'{corpus}.jsonl'),'--output',str(output),*extra]
    print('START',output.name,flush=True)
    with output.with_suffix('.log').open('a',encoding='utf-8') as log:
        subprocess.run(command,stdout=log,stderr=log,check=True)
    print('DONE',output.name,flush=True)

def main():
    if '--wait-pid' in sys.argv:
        sys.path.insert(0,str(ROOT/'python-deps'))
        import psutil
        pid=int(sys.argv[sys.argv.index('--wait-pid')+1])
        try:psutil.Process(pid).wait()
        except psutil.NoSuchProcess:pass
    subprocess.run([sys.executable,str(HERE/'validate_models.py')],check=True)
    # First check the model and final-audio context on a fixed diagnostic slice.
    for model in ['baseline','v10']:
        run(model,'ascend',['--limit','20','--tail-ms','1000','--trace'],'-tail-diagnostic')
    run('baseline','ascend')
    run('v10','ascend')
    for corpus in ['fleurs-cmn_hans_cn','fleurs-en_us','fleurs-ja_jp']:
        for model in ['baseline','v10']:run(model,corpus)
    for model in ['baseline','v10']:
        run(model,'aishell4-windows',['--diar',str(HERE.parents[1]/'models/diar-q8.gguf'),'--trace'])
    for model in ['baseline','v10']:
        for corpus,language in [('fleurs-cmn_hans_cn','zh-CN'),('fleurs-en_us','en-US'),('fleurs-ja_jp','ja-JP')]:
            run(model,corpus,['--limit','100','--language',language],'-fixed-language-100')
    for model in ['baseline','v10']:
        for n in [1,2,4]:
            files=[json.loads(l)['path'] for l in (ROOT/'manifests/aishell4-paced.jsonl').read_text(encoding='utf-8').splitlines()][:n]
            prefix=OUT/f'{model}-paced-{n}'
            with prefix.with_suffix('.log').open('w',encoding='utf-8') as log:
                subprocess.run([str(ROOT/'bench-build/Release/mn_eval_bench.exe'),'replay',MODELS[model],
                    str(HERE.parents[1]/'models/diar-q8.gguf'),str(prefix),*files,'--paced'],stdout=log,stderr=log,check=True)
    subprocess.run([sys.executable,str(HERE/'score.py'),str(OUT)],check=True)
    subprocess.run([sys.executable,str(HERE/'science.py'),str(OUT)],check=True)
    subprocess.run([sys.executable,str(HERE/'pipeline_score.py'),str(OUT)],check=True)

if __name__=='__main__':main()
