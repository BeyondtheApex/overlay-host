# Live captions model evaluation

Artifacts: `F:/ai-evaluation/nemotron-v10` (large model/audio files),
`../../results/nemotron-v10` (hypotheses, events, scores and report).
See PROTOCOL.md for scope and interpretation. Nothing changes the installed
plugin's model or captures personal audio.

Python is an evaluation/conversion dependency only. Run with Python 3.13 x64.
Dependencies are installed into `F:/ai-evaluation/nemotron-v10/python-deps`, not
the deployed plugin. The exact installed versions are recorded in
`results/nemotron-v10/evaluation-dependencies.json`.

```powershell
$py = 'C:/ProgramData/miniconda3/python.exe'
$scripts = 'G:/ai/plugins/live_captions/tools/evaluation'
& $py "$scripts/prepare.py"
& $py "$scripts/prepare_meetings.py"
& $py "$scripts/corpus.py"
& $py "$scripts/meeting_corpus.py"
& $py "$scripts/convert.py" F:/ai-evaluation/nemotron-v10/downloads/v10/FastConformer-Transducer-BPE-Prompt-Streaming.nemo --outfile F:/ai-evaluation/nemotron-v10/v10-q8.gguf --outtype q8_0
& $py "$scripts/validate_models.py"
cmake -S $scripts -B F:/ai-evaluation/nemotron-v10/bench-build -A x64
cmake --build F:/ai-evaluation/nemotron-v10/bench-build --config Release
& $py "$scripts/test_score.py"
& $py "$scripts/suite.py"
& $py "$scripts/score.py" G:/ai/plugins/live_captions/results/nemotron-v10
& $py "$scripts/science.py" G:/ai/plugins/live_captions/results/nemotron-v10
& $py "$scripts/pipeline_score.py" G:/ai/plugins/live_captions/results/nemotron-v10
```

Each result row is flushed after an utterance. Completed rows are skipped on
resume; model, DLL, manifest and settings hashes prevent incompatible resumption.
Only run one GPU suite at a time. Do not include the invalid missing-filterbank
results in any quality claim. Faster-than-real-time Python harness resource usage
includes decoding WAV and harness overhead; use the separately built native paced
benchmark for steady-state performance comparisons.

Expected official clip counts: ASCEND 1,315; FLEURS Mandarin 945, English 647,
Japanese 650. Meeting accuracy uses 20 deterministic windows, while 1/2/4-channel
performance cases use different 120 s excerpts. Keep sample selections fixed
before looking at hypotheses. The 100-utterance explicit-language diagnostic
does not replace the automatic-language full tests.
