# Nemotron v10 evaluation protocol

The deployed meeting_native.dll and original ASR Q8 are frozen for this comparison.
Candidate: smajji/nemotron-3.5-asr-streaming-0.6b-en-zh-ja-v10, downloaded at the
commit recorded in F:/ai-evaluation/nemotron-v10/sources.json. The native runtime
uses Vulkan on the RX 9070 XT. Evaluation Python dependencies are separate tools,
not plugin dependencies. No microphone or personal meeting is recorded.

## Inputs and scoring

- ASCEND official test: 1,315 utterances, 0.917 h. Includes Chinese, English and
  actual code switching. Score Chinese characters plus English words (MER).
- FLEURS official tests: Mandarin 945, English 647, Japanese 650; respectively
  3.074, 1.774, 2.364 h. Score Mandarin/Japanese CER and English WER. FLEURS is
  predominantly read speech; separate languages do not establish code switching.
- AISHELL-4: all 20 official test recordings downloaded. Use channel 0, not a
  microphone-array average. Select a fixed ~90 s interval at 45% of each meeting,
  expanding the edges to contain complete annotated turns. Actual total 32.192 min.
  Report this as a stratified sample, never the complete AISHELL-4 test benchmark.
- Technical slice: GigaSpeechBench AIT-CH revision
  680d3057641b7507a1ef14974407c7b0a7964e64. Per source, select up to 20
  entity-bearing 2-30s segments equally spaced by chronological index: 247
  segments from 17 sources, 35.837 minutes and 366 term/sentence pairs. Freeze
  selection before predictions; use publisher references and entity annotations.
- CS-Dialogue is excluded because its terms restrict commercial product development.
- WenetSpeech is not an independent primary test here: the candidate's embedded
  configuration names WenetSpeech training and validation manifests. That is a
  configuration clue, not proof of the exact examples used in training. Training
  overlap with other public tests is unknown for both models.

NFKC, lowercase and punctuation removal are applied identically. Chinese numerals
are not rewritten, traditional and simplified characters are not conflated, and
terms are not corrected by an LLM. ASCEND [UNK] annotations are removed from token
sequences, with a separate report excluding all affected utterances. Retain every
raw reference and hypothesis. Japanese lexical segmentation is avoided through CER.
The paired bootstrap resamples ASCEND sessions and FLEURS shared reference texts
(multiple people read the same sentence). Four ASCEND sessions provide limited
population-level uncertainty estimates; thousands of clips are not thousands of
independent speakers.

## Model and pipeline controls

Same native DLL, Q8_0 block layout, automatic language, 160 ms streaming step,
650 ms endpoint setting, two CPU inference threads, and the original model's
default runtime context. Decoder state is new per official test utterance. No
hotwords or externally supplied transcripts. Diarization is off for isolated ASR
tests and on for full pipeline measurements. Pure accuracy jobs may run as three
independent processes concurrently; discard their timing/resource measurements.
Repeat 100 ASCEND examples per model against the sequential baseline to check
deterministic output. Never overlap native performance cases with accuracy jobs
or other performance cases. Faster-than-real-time timings are not subtitle latency.

Run independent 1/2/4-channel wall-clock replay with distinct public meeting
recordings, 20 ms input packets and the same speaker model. Record complete frame
consumption, backpressure, CPU, working set, sampled dedicated/shared GPU memory,
and model-timestamp-based token delays. These token delays are not human-aligned
speech-onset latency. CPU is normalized by 16 logical processors. Report loading
and warmup separately. Hardware results apply only to this machine and workload.

## Invalid preliminary conversion

The upstream converter allows conversion without librosa, omits preprocessor.fb,
and falls back at runtime to unit-peak mel triangles. This differs from the original
model's serialized Slaney-normalized filterbank and invalidates a quality comparison.
The first v10 ASCEND run used that path; its files are preserved under
results/nemotron-v10/invalid-missing-mel-filter and MUST NOT be used for conclusions.
Require librosa/filterbank availability before conversion and verify the exported
tensor layout and front-end metadata. Re-run candidate recognition after correction.

## Limits

Public science-related utterances will be reported as a reference-keyword-selected
slice with explicit term inventory and counts. They cannot establish performance
on every scientific discipline or natural multilingual scientific meetings.
No synthetic speech or another recognizer's transcript is substituted for human
ground truth. AISHELL text is flattened by turn onset; overlapping simultaneous
speech makes that diagnostic score ordering-sensitive. Additionally compute
per-speaker concatenated CER with an optimal speaker permutation when token
text covers the final transcript. This is not the official full benchmark.
No result establishes a universal best model. Do not switch production defaults
solely because a checkpoint loads or improves one aggregate metric.
