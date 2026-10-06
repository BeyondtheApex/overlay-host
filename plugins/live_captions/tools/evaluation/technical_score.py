"""Transcript MER plus literal annotated-entity recall for the frozen AIT-CH slice."""
import json,re,sys,unicodedata
from pathlib import Path
from score import errors,aggregate,compare

def norm(s):return re.sub(r'\s+','',unicodedata.normalize('NFKC',s).lower())
def main():
    directory=Path(sys.argv[1]);report={};models={}
    for model in ['baseline','v10']:
        path=directory/f'{model}-gigaspeechbench-ait-ch.jsonl'
        rows=[json.loads(l) for l in path.read_text(encoding='utf-8').splitlines()]
        total=correct=0;term_counts={}
        for r in rows:
            r['score']=errors(r['reference'],r['hypothesis'],'mixed')
            r['retained_entities']=[]
            for entity in set(r['entities']):
                present=norm(entity) in norm(r['hypothesis'])
                total+=1;correct+=present
                term_counts.setdefault(entity,[0,0]);term_counts[entity][0]+=1;term_counts[entity][1]+=present
                if present:r['retained_entities'].append(entity)
        models[model]={r['id']:r for r in rows}
        report[model]=dict(aggregate(rows),term_sentence_pairs=total,retained_term_sentence_pairs=correct,
                           literal_entity_recall=correct/max(1,total),duration_s=sum(r['duration'] for r in rows),
                           sources=len(set(r['session'] for r in rows)),terms=term_counts)
        (directory/f'technical-{model}-details.json').write_text(json.dumps(rows,ensure_ascii=False,indent=2),encoding='utf-8')
    report['comparison']=compare(models['baseline'],models['v10'])
    report['notes']='Annotated entities supplied by dataset publisher. Literal NFKC/lowercase/whitespace-normalized recall; no synonym, translation or phonetic equivalence. Not the official B-CER metric. Fixed subset, not full benchmark.'
    (directory/'technical-scores.json').write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8')
    print(json.dumps({k:{a:b for a,b in v.items() if a!='terms'} if isinstance(v,dict) else v for k,v in report.items()},ensure_ascii=False,indent=2))

if __name__=='__main__':main()
