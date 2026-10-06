"""Use the pinned upstream converter with safe tensor-only checkpoint loading."""
import os, runpy, sys, tempfile
from pathlib import Path
root=Path(os.environ.get('MN_EVAL_ROOT','F:/ai-evaluation/nemotron-v10'))
sys.stdout.reconfigure(encoding='utf-8')
sys.path[:0]=[str(root/'python-deps'),str(root/'converter')]
(root/'temp').mkdir(exist_ok=True); tempfile.tempdir=str(root/'temp')
import torch
import librosa
import numpy as np
# The upstream converter otherwise warns and silently emits a lossy fallback.
assert librosa.filters.mel(sr=16000,n_fft=512,n_mels=128,norm='slaney',htk=False).shape==(128,257)
torch.set_num_threads(2)
original_load=torch.load
def tensor_only_load(*args,**kwargs):
    kwargs['weights_only']=True
    return original_load(*args,**kwargs)
torch.load=tensor_only_load
sys.argv=[str(root/'converter/convert_model.py'),*sys.argv[1:]]
runpy.run_path(sys.argv[0],run_name='__main__')
