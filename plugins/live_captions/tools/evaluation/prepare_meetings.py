"""Download all AISHELL-4 test inputs at one recorded revision."""
import concurrent.futures,json
from prepare import ROOT,download,get_json

def main():
    repo='AISHELL/AISHELL-4';rev='aada72727856313b19d4a030383c426364931dbf'
    root=ROOT/'downloads/aishell4';root.mkdir(parents=True,exist_ok=True)
    tree=get_json(f'https://huggingface.co/api/datasets/{repo}/tree/{rev}?recursive=true&limit=1000')
    selected=[x for x in tree if x['type']=='file' and x['path'].startswith('test/')]
    (root/'provenance.json').write_text(json.dumps(dict(repo=repo,revision=rev,files=selected),indent=2))
    jobs=[(f'https://huggingface.co/datasets/{repo}/resolve/{rev}/{x["path"]}',root/x['path'],x.get('lfs',{}).get('oid')) for x in selected]
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as p:list(p.map(download,jobs))

if __name__=='__main__':main()
