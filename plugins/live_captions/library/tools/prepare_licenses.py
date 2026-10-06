from pathlib import Path
import shutil, urllib.request, json, hashlib
root=Path(__file__).resolve().parents[1]
licenses=root/'third_party/licenses/meeting-native-dependencies'
licenses.mkdir(parents=True,exist_ok=True)
for name,url in {
 'miniaudio-LICENSE':'https://raw.githubusercontent.com/mackron/miniaudio/9634bedb5b5a2ca38c1ee7108a9358a4e233f14d/LICENSE',
 'nemotron-asr-model-card.md':'https://huggingface.co/nvidia/nemotron-3.5-asr-streaming-0.6b/resolve/ea30d66debe3740a08b573244286791d423d6b3e/README.md',
 'nemotron-diar-model-card.md':'https://huggingface.co/nvidia/nemotron-3-diarization/resolve/f667ed73aee57d40cc39428eb768b4fd87a0a29e/README.md',
 'OpenMDW-1.1.html':'https://openmdw.ai/license/1-1/',
}.items():
    try:urllib.request.urlretrieve(url,licenses/name)
    except Exception as e:print('License fetch failed',name,e)
shutil.copy2(root/'third_party/sentencepiece-0.2.0/LICENSE',licenses/'sentencepiece-LICENSE')
shutil.copy2(root.parent/'research/ggml-org-llama.cpp-bd4f514/LICENSE',licenses/'llama-ggml-LICENSE')
sdk=root.parent/'research/nemo-speech-0.2.0-vulkan/nemo-speech-0.2.0-windows-x86_64-vulkan/bin'
runtime=root/'third_party/msvc-runtime';runtime.mkdir(exist_ok=True)
for name in ('msvcp140.dll','msvcp140_atomic_wait.dll','vcruntime140.dll','vcruntime140_1.dll','vcomp140.dll'):
    shutil.copy2(sdk/name,runtime/name)
models={}
for name in ('asr-q8.gguf','diar-q8.gguf'):
    p=root.parent/'research/models'/name
    models[name]={'bytes':p.stat().st_size,'sha256':hashlib.file_digest(p.open('rb'),'sha256').hexdigest()}
(root/'docs/models.json').write_text(json.dumps(models,indent=2))
