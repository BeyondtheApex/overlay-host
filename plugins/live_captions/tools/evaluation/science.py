"""Reference-selected science/technology slice; no model-output-based selection."""
import json, os, re, sys
from pathlib import Path
from score import errors,aggregate,tokens
ROOT=Path(os.environ.get('MN_EVAL_ROOT','F:/ai-evaluation/nemotron-v10'))
ZH=['算法','神经网络','量子','物理','化学','基因','蛋白质','科学','数学','计算机','生物','细胞',
    '分子','原子','电磁','引力','卫星','电子','激光','病毒','染色体','突变','光谱','望远镜','太阳系',
    '地球物理','火星','地震','二氧化碳','氧气','氢气','核反应','半导体','人工智能','机器学习']
EN=['algorithm','neural network','quantum','physics','chemistry','gene','protein','computer science',
    'biology','cell','molecule','atom','electromagnetic','gravity','satellite','electron','laser','virus',
    'chromosome','mutation','spectrum','telescope','solar system','geophysics','carbon dioxide',
    'oxygen','hydrogen','semiconductor','artificial intelligence','machine learning','software',
    'hardware','information systems management','big data','AI','DNA','RNA','GPU','CPU']

def has_term(text,term):
    if any('\u3400'<=c<='\u9fff' for c in term):return term in re.sub(r'\s+','',text)
    return bool(re.search(r'(?<![a-z])'+re.escape(term.lower())+r'(?![a-z])',text.lower()))

def main():
    sys.stdout.reconfigure(encoding='utf-8')
    directory=Path(sys.argv[1]);report={}
    for dataset in ['ascend','fleurs-cmn_hans_cn','fleurs-en_us']:
        source=ROOT/'manifests'/f'{dataset}.jsonl'
        rows=[json.loads(l) for l in source.read_text(encoding='utf-8').splitlines()]
        selected={r['id']:dict(r,terms=[term for term in ZH+EN if has_term(r['reference'],term)]) for r in rows}
        selected={k:r for k,r in selected.items() if r['terms']}
        report[dataset]=dict(utterances=len(selected),duration_s=sum(r['duration'] for r in selected.values()),
                             mixed_utterances=sum(r['language']=='mixed' for r in selected.values()),models={})
        for model in ['baseline','v10']:
            path=directory/f'{model}-{dataset}.jsonl'
            if not path.exists():continue
            predictions={r['id']:r for r in map(json.loads,path.read_text(encoding='utf-8').splitlines())}
            if not selected.keys()<=predictions.keys():continue
            evaluated=[];total=correct=0
            for key,row in selected.items():
                pred=predictions[key];r=dict(row,hypothesis=pred['hypothesis'])
                r['score']=errors(r['reference'],r['hypothesis'],r['language'])
                r['retained_terms']=[t for t in r['terms'] if has_term(r['hypothesis'],t)]
                total+=len(r['terms']);correct+=len(r['retained_terms']);evaluated.append(r)
            report[dataset]['models'][model]=dict(aggregate(evaluated),term_sentence_pairs=total,
                                                 retained_term_sentence_pairs=correct,term_recall=correct/max(1,total))
            (directory/f'science-{model}-{dataset}.json').write_text(json.dumps(evaluated,ensure_ascii=False,indent=2),encoding='utf-8')
    report['selection']={'zh_terms':ZH,'en_terms':EN,'method':'Frozen reference-only keyword list. Occurrence counted once per term per sentence.',
                         'limits':'Not manually verified terminology annotations; read science passages are not technical code-switching meetings.'}
    (directory/'science-scores.json').write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8')
    print(json.dumps({k:v for k,v in report.items() if k!='selection'},ensure_ascii=False,indent=2))

if __name__=='__main__':main()
