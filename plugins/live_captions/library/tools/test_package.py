"""Exercise an installed C consumer from a different working directory."""
from pathlib import Path
import subprocess, os, wave, struct, json
root=Path(__file__).resolve().parents[1]
package=root/'dist/meeting-native-1.0.0-windows-x64-vulkan'
env=dict(os.environ)
env['PATH']=str(package/'bin')+os.pathsep+env['PATH']
with wave.open(str(root.parent/'research/audio/chinese-public.wav'),'rb') as f:
    assert f.getframerate()==16000 and f.getnchannels()==1 and f.getsampwidth()==2
    samples=struct.unpack('<'+'h'*f.getnframes(),f.readframes(f.getnframes()))
pcm=struct.pack('<'+'f'*len(samples),*(x/32768 for x in samples))
result=subprocess.run([str(root/'build-consumer/Release/consumer.exe'),
    str(root.parent/'research/models/asr-q8.gguf'),str(root.parent/'research/models/diar-q8.gguf')],
    cwd=root.parent,env=env,input=pcm,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
(root/'results/package-consumer.log').write_bytes(result.stdout+result.stderr)
assert result.returncode==0,result.stderr.decode('utf-8',errors='replace')
assert '欢迎大家来体验达摩院推出的语音识别模型' in result.stdout.decode('utf-8')
assert 'backend=Vulkan0' in result.stderr.decode('utf-8')
print('PASS: external CMake consumer, installed C ABI, different executable/working directory, Vulkan models, correct Chinese transcript')
