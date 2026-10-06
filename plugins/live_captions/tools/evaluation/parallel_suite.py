"""Concurrent independent accuracy processes; strictly isolated native performance.

All unpaced timings are ineligible for performance comparison. Repeated ASCEND
utterances verify that scheduling did not change deterministic output.
"""
import concurrent.futures,json,os,subprocess,sys
from pathlib import Path
from suite import ROOT,HERE,OUT,MODELS,run
sys.path.insert(0,str(ROOT/'python-deps'))
import psutil

def read(path):return list(map(json.loads,path.read_text(encoding='utf-8').splitlines()))
def main():
    if len(sys.argv)>1:
        try:psutil.Process(int(sys.argv[1])).wait()
        except psutil.NoSuchProcess:pass
    subprocess.run([sys.executable,str(HERE/'validate_models.py')],check=True)
    jobs=[]
    for model in ['baseline','v10']:
        jobs.append((model,'ascend',['--limit','100'],'-concurrency-check'))
    for corpus in ['fleurs-en_us','fleurs-ja_jp','gigaspeechbench-ait-ch']:
        for model in ['baseline','v10']:jobs.append((model,corpus,[],''))
    for model in ['baseline','v10']:
        jobs.append((model,'aishell4-windows',['--diar',str(HERE.parents[1]/'models/diar-q8.gguf'),'--trace'],''))
        jobs.append((model,'ascend-mixed',['--language','zh-CN'],'-zh-prompt'))
        for corpus,lang in [('fleurs-cmn_hans_cn','zh-CN'),('fleurs-en_us','en-US'),('fleurs-ja_jp','ja-JP')]:
            jobs.append((model,corpus,['--limit','100','--language',lang],'-fixed-language-100'))
    (OUT/'execution-phases.json').write_text(json.dumps(dict(
        accuracy_max_processes=3,accuracy_metrics_only=True,performance_processes=1,
        invalid_timing_sources='All unpaced evaluate.py results: independent concurrent processes may contend for GPU.'),indent=2))
    with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
        futures=[pool.submit(run,*job) for job in jobs]
        for future in concurrent.futures.as_completed(futures):future.result()
    checks={}
    for model in ['baseline','v10']:
        original={r['id']:r for r in read(OUT/f'{model}-ascend.jsonl')}
        repeated=read(OUT/f'{model}-ascend-concurrency-check.jsonl')
        mismatches=[r['id'] for r in repeated if r['hypothesis']!=original[r['id']]['hypothesis']]
        checks[model]=dict(samples=len(repeated),mismatches=mismatches)
        assert len(repeated)==100 and not mismatches,checks
    (OUT/'concurrency-check.json').write_text(json.dumps(checks,indent=2))
    # No accuracy jobs remain active beyond this point.
    for model in ['baseline','v10']:
        for n in [1,2,4]:
            files=[r['path'] for r in read(ROOT/'manifests/aishell4-paced.jsonl')][:n]
            prefix=OUT/f'{model}-paced-{n}'
            if prefix.with_suffix('.summary.json').exists():continue
            print('PERFORMANCE',model,n,flush=True)
            with prefix.with_suffix('.log').open('w',encoding='utf-8') as log:
                subprocess.run([str(ROOT/'bench-build/Release/mn_eval_bench.exe'),'replay',MODELS[model],
                    str(HERE.parents[1]/'models/diar-q8.gguf'),str(prefix),*files,'--paced'],stdout=log,stderr=log,check=True)
    for name in ['test_score.py','validate_models.py','score.py','science.py','technical_score.py','pipeline_score.py','diagnostics.py','report.py','status.py']:
        command=[sys.executable,str(HERE/name)]
        if name not in ['test_score.py','validate_models.py','status.py']:command.append(str(OUT))
        subprocess.run(command,check=True)
    (OUT/'COMPLETE.txt').write_text('All official clip counts, technical slice, paired meeting windows, six isolated native paced cases and checks completed. See REPORT.md.\n',encoding='utf-8')

if __name__=='__main__':main()
