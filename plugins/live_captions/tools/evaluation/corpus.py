"""Materialize official test splits as PCM16 WAV plus immutable references."""
import csv, io, json, os, sys, tarfile
from pathlib import Path
ROOT = Path(os.environ.get('MN_EVAL_ROOT', 'F:/ai-evaluation/nemotron-v10'))
sys.path.insert(0, str(ROOT / 'python-deps'))
import soundfile as sf
import pyarrow.parquet as pq

def emit(name, rows):
    out = ROOT / 'manifests'; out.mkdir(exist_ok=True)
    (out / (name + '.jsonl')).write_text(''.join(json.dumps(x, ensure_ascii=False) + '\n' for x in rows), encoding='utf-8')
    print(name, len(rows), round(sum(x['duration'] for x in rows) / 3600, 3), 'hours', flush=True)

def main():
    sys.stdout.reconfigure(encoding='utf-8')
    parquet = ROOT / 'downloads/ascend/main/test-00000-of-00001.parquet'
    if parquet.exists():
        out = ROOT / 'audio/ascend'; out.mkdir(parents=True, exist_ok=True)
        rows = []
        for r in pq.read_table(parquet).to_pylist():
            path = out / (str(r['id']) + '.wav')
            pcm, sr = sf.read(io.BytesIO(r['audio']['bytes']), dtype='float32')
            assert sr == 16000 and pcm.ndim == 1
            if not path.exists(): sf.write(path, pcm, sr, subtype='PCM_16')
            rows.append(dict(id=str(r['id']), dataset='ascend', path=str(path), reference=r['transcription'],
                             duration=len(pcm)/sr, language=r['language'], topic=r['topic'],
                             session=str(r['session_id']), speaker=str(r['original_speaker_id'])))
        emit('ascend', rows)
    for lang in ['cmn_hans_cn', 'en_us', 'ja_jp']:
        source = ROOT / 'downloads/fleurs/data' / lang
        archive, tsv = source / 'audio/test.tar.gz', source / 'test.tsv'
        if not archive.exists() or not tsv.exists(): continue
        out = ROOT / 'audio/fleurs' / lang; out.mkdir(parents=True, exist_ok=True)
        # Flatten only regular audio members; never extract archive paths directly.
        with tarfile.open(archive) as tar:
            for member in tar:
                if not member.isfile() or not member.name.endswith('.wav'): continue
                path = out / Path(member.name).name
                if not path.exists():
                    pcm, sr = sf.read(io.BytesIO(tar.extractfile(member).read()), dtype='float32')
                    assert sr == 16000 and pcm.ndim == 1
                    sf.write(path, pcm, sr, subtype='PCM_16')
        rows = []
        with tsv.open(encoding='utf-8') as f:
            for r in csv.reader(f, delimiter='\t', quoting=csv.QUOTE_NONE):
                # Official FLEURS TSV: id, file, raw text, normalized text, words, samples, gender.
                assert len(r) == 7, r
                path = out / r[1]; info = sf.info(path)
                assert info.frames == int(r[5])
                rows.append(dict(id=r[1], dataset='fleurs-'+lang, path=str(path), reference=r[3],
                                 raw_reference=r[2], duration=info.duration, language=lang,
                                 session=r[1], gender=r[6]))
        emit('fleurs-'+lang, rows)

if __name__ == '__main__': main()
