import os, pathlib, subprocess, sys
sys.stdout.reconfigure(encoding="utf-8")
root=pathlib.Path(__file__).resolve().parents[1]
env=os.environ.copy()
env['PATH']=os.pathsep.join(str(root/p) for p in ['build/bin/Release','library/third_party/ggml/bin','library/third_party/msvc-runtime'])+os.pathsep+env.get('PATH','')
server=subprocess.Popen([sys.executable,str(root/'tests/mock_services.py'),'--port','0'],stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,creationflags=getattr(subprocess,'CREATE_NO_WINDOW',0))
try:
    ready=server.stdout.readline().strip()
    if not ready.startswith('READY '):raise RuntimeError(ready)
    result=subprocess.run([str(root/'build/Release/captions_enhancement_test.exe'),'127.0.0.1:'+ready.split()[1]],env=env,capture_output=True,text=True,encoding='utf-8',errors='replace',timeout=30)
    output=result.stdout+result.stderr
    (root/'results/enhancement-tests.log').write_text(output,encoding='utf-8')
    print(output,end='');sys.exit(result.returncode)
finally:
    server.terminate();server.wait(timeout=5)
