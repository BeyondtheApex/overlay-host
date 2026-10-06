"""Fail closed on converter omissions before comparing candidate quality."""
import hashlib,json,os,sys
from pathlib import Path
ROOT=Path(os.environ.get('MN_EVAL_ROOT','F:/ai-evaluation/nemotron-v10'))
sys.path.insert(0,str(ROOT/'python-deps'))
from gguf import GGUFReader

def digest(path):
    h=hashlib.sha256()
    with open(path,'rb') as f:
        while chunk:=f.read(8*1024*1024):h.update(chunk)
    return h.hexdigest()

def main():
    directory=Path(__file__).resolve().parents[2]
    paths=[directory/'models/asr-q8.gguf',ROOT/'v10-q8.gguf']
    a,b=map(GGUFReader,paths);ta={x.name:x for x in a.tensors};tb={x.name:x for x in b.tensors}
    assert ta.keys()==tb.keys(),(ta.keys()-tb.keys(),tb.keys()-ta.keys())
    assert all(ta[k].shape.tolist()==tb[k].shape.tolist() for k in ta)
    assert all(ta[k].tensor_type==tb[k].tensor_type for k in ta)
    assert (ta['preprocessor.fb'].data==tb['preprocessor.fb'].data).all()
    keys=[k for k in a.fields if k.startswith('asr.preprocessor') or k.startswith('tokenizer')]
    assert all(str(a.fields[k].contents())==str(b.fields[k].contents()) for k in keys)
    report=dict(tensor_count=len(ta),filterbank_exact_match=True,frontend_and_tokenizer_metadata_exact_match=True,
                validation_scope='GGUF metadata, tensor shapes/types and front-end parity; not full PyTorch numerical parity.',
                models={str(p):dict(sha256=digest(p),size=p.stat().st_size) for p in paths})
    (directory/'results/nemotron-v10/model-validation.json').write_text(json.dumps(report,indent=2),encoding='utf-8')
    print(json.dumps(report,indent=2))

if __name__=='__main__':main()
