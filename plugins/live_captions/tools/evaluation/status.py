"""Write a compact, factual progress snapshot without disturbing GPU execution."""
import datetime,json,os,sys
from pathlib import Path

def main():
    directory=Path(__file__).resolve().parents[2]/'results/nemotron-v10'
    expected={'ascend':1315,'fleurs-cmn_hans_cn':945,'fleurs-en_us':647,'fleurs-ja_jp':650,'aishell4-windows':20}
    lines=['# 实机评测进度','',datetime.datetime.now().isoformat(timespec='seconds'),'',
           '| 数据集 | 原版 | v10 |','|---|---:|---:|'];counts={}
    for dataset,n in expected.items():
        values=[]
        for model in ['baseline','v10']:
            path=directory/f'{model}-{dataset}.jsonl'
            rows=[]
            if path.exists():
                for l in path.read_text(encoding='utf-8').splitlines():
                    try:rows.append(json.loads(l))
                    except json.JSONDecodeError:pass
            values.append(f'{len(rows)}/{n}');counts[model+'-'+dataset]=len(rows)
        lines.append('| '+dataset+' | '+' | '.join(values)+' |')
    complete=[p.name for p in directory.glob('*-paced-*.summary.json')]
    lines+=['','已完成实时压力轮次：'+(', '.join(complete) or '尚未开始'),'','正式结论以 REPORT.md 为准。invalid-missing-mel-filter 中的早期结果无效。']
    (directory/'STATUS.md').write_text('\n'.join(lines)+'\n',encoding='utf-8')
    print(json.dumps(counts))

if __name__=='__main__':main()
