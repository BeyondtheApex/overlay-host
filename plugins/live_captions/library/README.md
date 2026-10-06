# meeting_native

Standalone C++23 meeting-caption library with a versioned C ABI. NeMo-Speech.cpp ASR and Nemotron V3 diarization run locally with shared model weights and independent state for every device/PCM stream. No Python, server, ONNX Runtime or UI framework is required at runtime.

Implemented: streaming multilingual ASR, native punctuation/endpoints, token timing, stream-scoped speaker IDs/activity/overlap flags, subtitle revisions, phrase boosting, bounded queues/backpressure, audio capture/device lifecycle and performance counters. Windows WASAPI capture and output loopback use miniaudio. PCM ingress lets other capture systems use the same ABI.

See [ABI contract](docs/ABI.md), [C example](examples/pcm.c), [build instructions](docs/BUILD.md) and [validation report](docs/VALIDATION.md). Model files are external paths, shared by all streams in an engine.

## Build/run

~~~powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build build --config Release -j 8
ctest --test-dir build -C Release --output-on-failure
build/bin/Release/mn_bench.exe devices
build/bin/Release/mn_bench.exe replay ../research/models/asr-q8.gguf ../research/models/diar-q8.gguf results/example ../research/audio/ami-60s.wav --paced
~~~

Selected checkpoints: Nemotron 3.5 ASR Streaming 0.6B Q8 and Nemotron 3 Diarization Q8. GPU -1 selects CPU; zero selects the first GPU. The verified local backend is Vulkan on AMD RX 9070 XT.

## Capability boundaries

The diarizer has at most 8 identities per stream. Short interjections can be missed and identities confused. Mixed audio still produces one ASR transcript even when multiple speakers are active. Recovering every simultaneous utterance needs source separation/multitalker ASR beyond these checkpoints. Capabilities report overlap_transcription=0.

Windows x64/AMD Vulkan is the validated target. Other platform source paths and PCM ingress are present, but those builds/hardware have not been run here. Native loopback adapters outside Windows are not complete. Device clock alignment uses callback arrival, not hardware timestamps. These limits remain explicit in validation.
