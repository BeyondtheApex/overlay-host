"""Finalize only after the suite exits and all required results pass validation."""
import argparse,json,os,subprocess,sys
from pathlib import Path
ROOT=Path(os.environ.get('MN_EVAL_ROOT','F:/ai-evaluation/nemotron-v10'))
sys.path.insert(0,str(ROOT/'python-deps'))
import psutil

def main():
    p=argparse.ArgumentParser();p.add_argument('--wait-pid',type=int);args=p.parse_args()
    if args.wait_pid:
        try:psutil.Process(args.wait_pid).wait()
        except psutil.NoSuchProcess:pass
    here=Path(__file__).resolve().parent;out=here.parents[1]/'results/nemotron-v10'
    subprocess.run([sys.executable,str(here/'technical_corpus.py')],check=True)
    from suite import run
    source=ROOT/'manifests/ascend.jsonl'
    mixed=[json.loads(l) for l in source.read_text(encoding='utf-8').splitlines() if l]
    (ROOT/'manifests/ascend-mixed.jsonl').write_text(''.join(json.dumps(r,ensure_ascii=False)+'\n' for r in mixed if r['language']=='mixed'),encoding='utf-8')
    for model in ['baseline','v10']:
        run(model,'gigaspeechbench-ait-ch')
        run(model,'ascend-mixed',['--language','zh-CN'],'-zh-prompt')
    for name in ['test_score.py','validate_models.py','score.py','science.py','technical_score.py','pipeline_score.py','diagnostics.py','report.py','status.py']:
        cmd=[sys.executable,str(here/name)]
        if name not in ['test_score.py','validate_models.py','status.py']:cmd.append(str(out))
        subprocess.run(cmd,check=True)
    (out/'COMPLETE.txt').write_text('All official clip counts, paired meeting windows, six native paced cases and scoring checks completed. See REPORT.md.\n',encoding='utf-8')

if __name__=='__main__':main()
