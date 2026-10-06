"""Duration, tail-context and non-target-script diagnostics, without changing main scores."""
import json,sys,unicodedata
from pathlib import Path
from score import errors,aggregate

def read(path):return list(map(json.loads,path.read_text(encoding='utf-8').splitlines()))
def scored(rows):
    for r in rows:r['score']=errors(r['reference'],r['hypothesis'],r['language'])
    return aggregate(rows)
def foreign_script(text):
    return any(unicodedata.category(c).startswith('L') and any(k in unicodedata.name(c,'') for k in
               ['CYRILLIC','DEVANAGARI','THAI','ARABIC','HEBREW','HANGUL','HIRAGANA','KATAKANA']) for c in text)

def main():
    directory=Path(sys.argv[1]);report={'ascend':{},'non_target_script':{}}
    for model in ['baseline','v10']:
        main=read(directory/f'{model}-ascend.jsonl');report['ascend'][model]={}
        for lo,hi in [(0,1),(1,3),(3,100)]:
            report['ascend'][model][f'{lo}-{hi}s']=scored([dict(r) for r in main if lo<=r['duration']<hi])
        tail=read(directory/f'{model}-ascend-tail-diagnostic.jsonl');ids={r['id'] for r in tail}
        report['ascend'][model]['tail_20']={'original':scored([dict(r) for r in main if r['id'] in ids]),'one_second_silence':scored(tail)}
        for dataset in ['ascend','fleurs-cmn_hans_cn','fleurs-en_us']:
            path=directory/f'{model}-{dataset}.jsonl'
            if not path.exists():continue
            rs=read(path);hits=[r for r in rs if foreign_script(r['hypothesis']) and not foreign_script(r['reference'])]
            report['non_target_script'][model+'-'+dataset]=dict(count=len(hits),total=len(rs),examples=[dict(id=r['id'],reference=r['reference'],hypothesis=r['hypothesis']) for r in hits])
    (directory/'diagnostics.json').write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8')
    print('Diagnostics written')

if __name__=='__main__':main()
