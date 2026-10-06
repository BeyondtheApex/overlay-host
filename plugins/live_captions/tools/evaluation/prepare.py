"""Download pinned public evaluation inputs; large artifacts live outside the plugin."""
import concurrent.futures, hashlib, json, os, sys, time, urllib.request
from pathlib import Path

ROOT = Path(os.environ.get('MN_EVAL_ROOT', 'F:/ai-evaluation/nemotron-v10'))
ROOT.mkdir(parents=True, exist_ok=True)
sys.stdout.reconfigure(encoding='utf-8')

def get_json(url):
    with urllib.request.urlopen(url, timeout=60) as response:
        return json.load(response)

def download(job):
    url, path, expected = job
    path = Path(path); path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists() and (not expected or digest(path) == expected):
        print('CACHED', path.name, flush=True); return
    temporary = path.with_suffix(path.suffix + '.part')
    for attempt in range(5):
        offset = temporary.stat().st_size if temporary.exists() else 0
        try:
            request = urllib.request.Request(url, headers={'Range': f'bytes={offset}-'} if offset else {})
            with urllib.request.urlopen(request, timeout=90) as response:
                if response.status != 206: offset = 0
                with temporary.open('ab' if offset else 'wb') as out:
                    last = time.monotonic()
                    while chunk := response.read(4 * 1024 * 1024):
                        out.write(chunk); offset += len(chunk)
                        if time.monotonic() - last > 20:
                            print('DOWNLOAD', path.name, offset, flush=True); last = time.monotonic()
            if expected and digest(temporary) != expected:
                raise ValueError('SHA256 mismatch: ' + str(path))
            temporary.replace(path)
            print('DONE', path.name, path.stat().st_size, flush=True); return
        except Exception as exc:
            print('RETRY', path.name, repr(exc), flush=True)
            if attempt == 4: raise
            time.sleep(2)

def digest(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as f:
        while b := f.read(8 * 1024 * 1024): h.update(b)
    return h.hexdigest()

def main():
    jobs, provenance = [], []
    specs = [
        ('models', 'smajji/nemotron-3.5-asr-streaming-0.6b-en-zh-ja-v10',
         ['FastConformer-Transducer-BPE-Prompt-Streaming.nemo'], 'v10'),
        ('datasets', 'CAiRE/ASCEND', ['main/test-00000-of-00001.parquet'], 'ascend'),
        ('datasets', 'google/fleurs',
         [f'data/{lang}/{file}' for lang in ['cmn_hans_cn', 'en_us', 'ja_jp']
          for file in ['audio/test.tar.gz', 'test.tsv']], 'fleurs'),
    ]
    for kind, repo, files, name in specs:
        meta = get_json(f'https://huggingface.co/api/{kind}/{repo}')
        rev = meta['sha']
        tree = get_json(f'https://huggingface.co/api/{kind}/{repo}/tree/{rev}?recursive=true&limit=1000')
        indexed = {x['path']: x for x in tree}
        for file in files:
            info = indexed[file]
            url = f'https://huggingface.co/{"datasets/" if kind == "datasets" else ""}{repo}/resolve/{rev}/{file}'
            target = ROOT / 'downloads' / name / file
            sha = info.get('lfs', {}).get('oid')
            jobs.append((url, target, sha))
            provenance.append(dict(repo=repo, revision=rev, file=file, size=info['size'], sha256=sha,
                                   url=url, local=str(target), card=meta.get('cardData')))
    (ROOT / 'sources.json').write_text(json.dumps(provenance, ensure_ascii=False, indent=2), encoding='utf-8')
    with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
        for _ in pool.map(download, jobs): pass
    # The converter is pinned to the native library's upstream version.
    tree = get_json('https://api.github.com/repos/NVIDIA/NeMo-Speech.cpp/git/trees/v0.2.0?recursive=1')
    rev = tree['sha']
    jobs = [(f'https://raw.githubusercontent.com/NVIDIA/NeMo-Speech.cpp/{rev}/{x["path"]}',
             ROOT / 'converter' / x['path'], None) for x in tree['tree']
            if x['type'] == 'blob' and (x['path'].startswith('conversion/') or
                                       x['path'] in ['convert_model.py', 'requirements.txt', 'LICENSE'])]
    with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
        for _ in pool.map(download, jobs): pass
    (ROOT / 'converter-revision.txt').write_text(rev, encoding='utf-8')

if __name__ == '__main__': main()
