from pathlib import Path
import json
r=Path(__file__).resolve().parents[1]
def load(n):return json.loads((r/'results'/f'{n}.summary.json').read_text(encoding='utf-8'))
a=json.loads((r/'results/analysis.json').read_text(encoding='utf-8'))
rows=[]
for n,label in [('paced-1','1 stream'),('paced-2','2 streams'),('paced-4','4 streams'),('low-latency-diar','1 stream, 320 ms diar chunk')]:
    x=load(n);v=a['validation'][n]
    rows.append(f"| {label} | {x['cpu_machine_percent']:.2f}% | {x['peak_working_set_bytes']/2**20:.1f} MiB | {x['gpu_dedicated_peak_bytes']/2**30:.3f} GiB | {max(t['max_queue_ms'] for t in x['results']):.0f} ms | {v['first_token_delay_p50_ms']:.0f}/{v['first_token_delay_p95_ms']:.0f} ms | {v['speaker_stable_delay_p95_ms']:.0f} ms |")
long=load('long-5min');single=load('single-en')
cpu=load('cpu-zh') if (r/'results/cpu-zh.summary.json').exists() else None
text='''# Validation report — 2026-10-05

## Tested environment

Windows x64, AMD Radeon RX 9070 XT (16 GB), AMD driver 32.0.31035.1003, Ryzen 7 9700X (8 cores / 16 logical processors), approximately 32 GB RAM. MSVC 19.51, C++23, Release build. NeMo 0.2.0 plus documented integration fixes, Nemotron 3.5 multilingual ASR Q8 and V3 diarization Q8. Vulkan was selected and logged; GPU selection does not silently fall back to CPU.

These are measurements on this machine and these inputs, not promises for other devices. Benchmark processes run sequentially, each with independent model initialization and a temporary silence warmup. The host-load path change after the measurements only changes backend DLL discovery; the packaged binary is checked with the same real models.

## Real-time replay

Each input runs for 60 seconds, delivered in 20 ms blocks against the wall clock. The two-stream case repeats the public Chinese sample while playing AMI; the four-stream case adds a shifted AMI stream and silence. Therefore this is four active processing instances, **three containing speech**, not four unrelated live speakers/microphones. All include diarization.

| Case | CPU, whole machine | Peak CPU working set | Sampled dedicated GPU memory | Maximum input queue | First-token delay P50/P95 | Speaker-stable delay P95 |
|---|---:|---:|---:|---:|---:|---:|
'''+ '\n'.join(rows)+'''

All paced cases: zero input backpressure retries and complete accepted-frame processing. CPU percent is process CPU seconds / elapsed seconds / 16 × 100; it includes trace generation, polling and Windows PDH sampling. It is an average, not peak utilization or GPU utilization. Working set is resident CPU memory, not total committed memory. Dedicated GPU counters are sampled once per second and can miss short peaks; shared GPU memory is reported separately in the JSON.

First-token delay measures first observed token text relative to the model's token end timestamp. It does not use human-aligned acoustic boundaries. Intermediate subword changes count as new token text, and deleted hypotheses are included. Speaker-stable delay uses the first revision carrying a stable speaker result. These are useful pipeline timings, not rigorous speech-onset latency. The older observed_token_revision_delay fields in raw summaries include repeated whole-utterance revisions; use analysis.json's first-token statistics, not those fields, for the table.

Text can appear before speaker identity settles. The API allows initially unknown speaker 0 and revises the same utterance when attribution is available. First subtitle from the beginning of the English file is around 1.8 seconds including initial silence/model context. Shared caches and explicit warmup avoid treating initial model setup as steady-state processing.

## Correctness and lifecycle

- Pure C compilation, fixed struct sizes/alignment, ABI version rejection and invalid arguments passed.
- Only the 26 declared mn_* functions are exported; no C++/vendor API symbols leak.
- Engine lifetime guard rejects destruction while streams exist.
- Independent Chinese, English, shifted-English and silence streams run concurrently. Their normalized final text matches corresponding single-stream baselines with **zero token edit distance**, including silence remaining empty.
- Intermediate Chinese token timing and phrase-final punctuation are emitted; token start/end times come from the decoder. Original sentence-wide Chinese timing and missing intermediate word offsets were fixed in the vendor integration.
- Event revisions are strictly increasing, including delayed punctuation. Final speaker results settle. Events remain usable after stream and engine destruction.
- 48 kHz stereo ingress is downmixed/resampled; accepted/processed source frame counts match.
- NaN/infinite input, invalid device IDs, over-capacity input and streams, post-finish input, repeated stream creation/destruction and cancellation passed.
- Bounded slow-consumer queues produce backpressure and resume after draining; accepted audio/finals are not silently lost. Hardware overrun becomes a terminal error because hardware audio cannot be retried.
- Default microphone and default output-device loopback were captured together for approximately two seconds. At 48 kHz, 97,920 and 96,960 frames were accepted and processed; each had zero rejected frames. Audio and recognized text were not stored. This verifies acquisition/teardown, not recognition accuracy on a live meeting. Physical unplug/replug was not tested.

## Accuracy findings

The public Chinese sample (5.55 s) yields: 欢迎大家来体验达摩院推出的语音识别模型. It is a single clean sample and does not establish broad Mandarin performance.

For the 60 s AMI sample, the supplied reference has 153 normalized words; the hypothesis has 125. Levenshtein distance is 38, giving **24.84% WER** under the documented flattening of overlapping reference turns. Missing interjections/overlap and several substitutions are visible in the trace. Reference normalization and overlap flattening materially affect this number.

Speaker activity, scored at 10 ms, zero collar, overlap included, threshold 0.5:

| Diarization window | Reference / detected speakers | Missed speaker-time | False alarm | Confusion | DER |
|---|---:|---:|---:|---:|---:|
| 13 coarse frames (1040 ms) | 4 / 3 | 13.12 s | 0.41 s | 0.33 s | 29.77% |
| 4 coarse frames (320 ms) | 4 / 3 | 13.47 s | 0.38 s | 0.36 s | 30.53% |

These score raw frame activity, not upstream's padded/hysteresis segment postprocessing. Model capacity of 8 identities does not imply 8 correctly recovered speakers. This sample includes a very short fourth speaker; the current model misses that identity. Reducing the window improves attribution latency with a small accuracy regression here. Default remains the upstream 13-frame geometry; callers can select 4–13 through the ABI.

## Throughput and longer input

'''+f"The 60 s English input processed in {single['wall_s']:.2f} s after warmup, including JSON trace and memory sampling. A 300 s repeated AMI input processed in {long['wall_s']:.2f} s; all 4,800,000 source frames were consumed. Peak working set was {long['peak_working_set_bytes']/2**20:.1f} MiB, sampled GPU dedicated usage {long['gpu_dedicated_peak_bytes']/2**30:.3f} GiB. The tail working-set samples plateaued rather than retaining every past transcript/probability frame. This is a five-minute audio-duration test, **not** an hours-long live soak test.\n\n"+'''
Long-lived retained probabilities and transcript state are bounded; maximum utterance duration enforces periodic boundaries while preserving diarization identity/cache. Faster-than-real-time replay intentionally fills the audio queue and retries blocks; those retries are not audio loss.

The CPU backend was explicitly selected and correctly recognized the 5.55 s Chinese sample. It required approximately 2.38 s after warmup, 4.98 process CPU-seconds and 1.05 GiB peak CPU working set. This is an unpaced throughput measurement, not steady-state meeting CPU. The same build still discovers the available Vulkan device during backend registration; CPU inference is selected explicitly.

The installed package was consumed by a separate pure C project through find_package. Its executable and working directory were both outside the DLL directory. Model inference still used Vulkan and produced the expected full Chinese sentence. This exercises the actual installed header/import-library contract and module-relative backend discovery, not just an in-tree executable.

## Reproduction and remaining coverage

Build with CMake and run mn_integration_test with the two model paths. run_suite.py executes the public-file cases sequentially. analyze.py verifies concurrent text equality/revision order and computes latency, WER and DER. Every report links to machine-readable summaries/traces under results. Models' hashes and sizes are in docs/models.json. Tests use public AMI and Chinese audio; no meeting application integration was involved.

Not established: other GPU vendors; Linux/macOS binaries; platform loopback outside Windows; noisy/far-field multilingual accuracy; hardware-clock synchronization/drift correction; hot unplug recovery; hours-long sessions; 8 simultaneous distinct identities; separation and transcription of overlapping speech; cross-device echo deduplication. The exported capability overlap_transcription is zero. An accurate transcript for every person speaking simultaneously cannot be claimed from this engine's single-mixture hypothesis.

This deliverable implements the native pipeline and a stable integration boundary. It does not establish that the user's entire “accurately capture everybody on every platform” product requirement has been met. Improving those outstanding capabilities requires model evaluation/additional signal processing, with new tests rather than a frontend workaround.
'''
(r/'docs/VALIDATION.md').write_text(text,encoding='utf-8')
print('Validation report generated')
