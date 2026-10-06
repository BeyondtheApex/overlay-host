"""Mixed-token edit scoring and paired, session-clustered bootstrap comparisons."""
import collections, json, os, re, sys, unicodedata
from pathlib import Path
ROOT=Path(os.environ.get('MN_EVAL_ROOT','F:/ai-evaluation/nemotron-v10'))
sys.path.insert(0,str(ROOT/'python-deps'))
import numpy as np
from rapidfuzz.distance import Levenshtein

def tokens(s,language=''):
    s=unicodedata.normalize('NFKC',s).lower()
    s=s.replace('[unk]','')  # ASCEND annotation, not a spoken English word.
    # Preserve spoken words and numbers; remove punctuation only. No homophone,
    # acronym, translation, simplified/traditional or semantic equivalence tricks.
    if language in ['ja_jp','cmn_hans_cn']:return [c for c in s if unicodedata.category(c)[0] in 'LN']
    return re.findall(r'[\u3400-\u9fff]|[a-z]+(?:\x27[a-z]+)*|[0-9]+|[^\W_]',s,re.UNICODE)

def errors(reference,hypothesis,language=''):
    ref,hyp=tokens(reference,language),tokens(hypothesis,language)
    ops=Levenshtein.editops(ref,hyp); counts=collections.Counter(o.tag for o in ops)
    deletion=counts['delete'];insertion=counts['insert'];substitution=counts['replace']
    assert deletion+insertion+substitution==Levenshtein.distance(ref,hyp)
    return dict(n=len(ref),errors=len(ops),deletions=deletion,insertions=insertion,substitutions=substitution,
                empty=int(bool(ref) and not hyp),utterances=1)

def aggregate(rows):
    c=collections.Counter()
    for r in rows:c.update(r['score'])
    return dict(c, error_rate=c['errors']/max(1,c['n']),deletion_rate=c['deletions']/max(1,c['n']),
                empty_rate=c['empty']/max(1,c['utterances']))

def compare(a,b):
    assert a.keys()==b.keys(), 'paired coverage mismatch'
    grouped=collections.defaultdict(list)
    for key in a:
        assert a[key]['reference']==b[key]['reference']
        group=a[key]['reference'] if a[key]['dataset'].startswith('fleurs') else a[key].get('session',key)
        grouped[group].append(key)
    values=np.array([[sum(b[k]['score']['errors']-a[k]['score']['errors'] for k in keys),
                      sum(a[k]['score']['n'] for k in keys)] for keys in grouped.values()],dtype=float)
    rng=np.random.default_rng(20261005)
    samples=[]
    for _ in range(3000):
        v=values[rng.integers(0,len(values),len(values))].sum(axis=0)
        samples.append(v[0]/max(1,v[1]))
    return dict(delta_v10_minus_baseline=values[:,0].sum()/values[:,1].sum(),
                bootstrap_95_percent_ci=np.quantile(samples,[.025,.975]).tolist(),clusters=len(values),
                wins=sum(b[k]['score']['errors']<a[k]['score']['errors'] for k in a),
                losses=sum(b[k]['score']['errors']>a[k]['score']['errors'] for k in a))

def main():
    sys.stdout.reconfigure(encoding='utf-8')
    directory=Path(sys.argv[1]);report={}
    for corpus in ['ascend','fleurs-cmn_hans_cn','fleurs-en_us','fleurs-ja_jp']:
        models={}
        for model in ['baseline','v10']:
            path=directory/f'{model}-{corpus}.jsonl'
            if not path.exists():continue
            rows=[json.loads(s) for s in path.read_text(encoding='utf-8').splitlines()]
            for r in rows:r['score']=errors(r['reference'],r['hypothesis'],r['language'])
            models[model]={r['id']:r for r in rows}
        section={name:aggregate(list(rows.values())) for name,rows in models.items()}
        section['metric']='CER' if corpus in ['fleurs-cmn_hans_cn','fleurs-ja_jp'] else 'WER' if corpus=='fleurs-en_us' else 'MER'
        section['without_unknown_annotations']={name:aggregate([r for r in rows.values() if '[UNK]' not in r['reference']]) for name,rows in models.items()}
        if len(models)==2 and models['baseline'].keys()==models['v10'].keys():
            section['comparison']=compare(models['baseline'],models['v10'])
            if corpus=='ascend':
                section['by_language']={}
                for language in ['zh','en','mixed']:
                    subsets={m:{k:r for k,r in rows.items() if r['language']==language} for m,rows in models.items()}
                    section['by_language'][language]={m:aggregate(list(rows.values())) for m,rows in subsets.items()}
                    section['by_language'][language]['comparison']=compare(subsets['baseline'],subsets['v10'])
            diffs=[]
            for key,a in models['baseline'].items():
                b=models['v10'][key]
                diffs.append(dict(id=key,path=a['path'],reference=a['reference'],baseline=a['hypothesis'],v10=b['hypothesis'],
                                  delta_errors=b['score']['errors']-a['score']['errors'],baseline_score=a['score'],v10_score=b['score']))
            diffs.sort(key=lambda d:d['delta_errors'])
            (directory/f'comparison-{corpus}.json').write_text(json.dumps(diffs,ensure_ascii=False,indent=2),encoding='utf-8')
        report[corpus]=section
    (directory/'scores.json').write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8')
    print(json.dumps(report,ensure_ascii=False,indent=2))

if __name__=='__main__':main()
