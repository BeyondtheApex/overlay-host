from pathlib import Path
import shutil, subprocess, os
r = Path(__file__).resolve().parents[1]
src = r.parent/'research/ggml-org-llama.cpp-bd4f514'
dst = r/'third_party/llama-patched'
shutil.copytree(src/'ggml', dst/'ggml', dirs_exist_ok=True)
patchdir = r.parent/'research/NVIDIA-NeMo-Speech.cpp-47f4376/patches'
env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(dst.parent))
for line in (patchdir/'series').read_text().splitlines():
    name = line.strip()
    if not name or name.startswith('#'): continue
    # Only ggml files are needed by this build.
    subprocess.run(['D:/Program Files/Git/cmd/git.exe', 'apply', '--ignore-space-change',
                    '--whitespace=nowarn', '--include=ggml/*', str(patchdir/name)], cwd=dst, env=env, check=True)
print('Matching ggml headers prepared')
