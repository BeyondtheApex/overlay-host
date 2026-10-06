# meeting_native C ABI v1

Contract version: **0x00010000**, 64-bit processes, C calling convention, 8-byte maximum structure alignment. Include meeting_native.h; only mn_* symbols form the public ABI. C++ classes, STL containers, vendor objects, allocators and exceptions never cross this boundary.

Future compatible fields are appended. An existing library accepts larger structures and ignores their extra bytes. A future library must continue to accept the v1 size; breaking semantics require a new ABI major version. Bind status as int32 and flags/state/types as uint32. Strings are UTF-8; audio is IEEE float32.

## Ownership and concurrency

- Engine creation consumes configuration synchronously. Model/configuration strings need not outlive creation. Stream creation consumes language/boost strings synchronously.
- Destroy streams before destroying their engine. An engine with live streams returns MN_BUSY on destruction.
- One engine owns a model pair and worker. Each stream has independent encoder, predictor, endpoint and diarization state. The worker schedules ready streams round robin, with backend batching disabled.
- PCM producers on one stream are serialized. Poll and stats may run concurrently with input and inference. Use one logical event consumer per stream. Device operations serialize device lifetime.
- Before destruction, stop other API calls on that handle. Calling any API on a destroyed handle is invalid. Destruction stops capture and waits for active inference; it is not a realtime-thread operation.
- mn_stream_poll transfers an immutable event to the caller. An event and every pointer returned by mn_event_get remain valid until mn_event_destroy, even after stream/engine destruction. Events do not borrow mutable text from another event.
- A device list owns its strings until mn_device_list_destroy. Capability backend text belongs to the engine.
- mn_last_error is thread-local and valid until the next status-returning API call on that thread. Worker errors arrive as events and terminal state.
- Status-returning functions catch native exceptions. Invalid/dangling pointer memory cannot be validated by a C ABI; callers must supply valid memory.

## Input and clocks

PCM is interleaved float32 in [-1,1], 8–96 kHz, 1–8 channels. Channels are averaged to mono; channels in one stream do **not** represent independent devices. Open one stream per device. NaN/infinity reject the entire block before any audio is accepted. Finite out-of-range values are clamped.

mn_stream_push is all-or-nothing. MN_WOULD_BLOCK means no frame was accepted: drain events and retry that block. received_frames excludes retries; rejected_frames counts rejected attempts, so repeated retries can exceed source length. Input format stays fixed within a stream. Resampling is stateful and its tail is flushed at finish.

PCM frame zero has timeline_origin_ns, supplied using mn_monotonic_ns's clock. Zero selects stream-open time. Device capture sets the origin at its first callback, approximately callback time minus callback duration. **This is a host arrival clock, not hardware sample-clock synchronization.** Drivers and resampling add device-specific latency. Every event carries this origin for arranging independent streams on one meeting timeline.

Token/activity timestamps are milliseconds relative to frame zero. Absolute time is timeline_origin_ns + start_ms × 1,000,000. RNNT offsets are model emission intervals (80 ms encoder resolution here), not forced-aligned speech boundaries. CJK text is split at actual model token boundaries; a multi-character token shares its interval. Never divide it into invented character times.

## Events and revisions

### Optional accepted-audio observer

`mn_stream_set_audio_observer(stream, callback, context)` adds an optional tee for the
plugin's cloud ASR branch. Register it on a fresh stream, before pushing PCM or
starting capture; changing it after audio is accepted returns `MN_BUSY`. A null
callback leaves the tee disabled. This adds a function export without changing
the v1 structures or existing calls.

The inference worker calls the observer once for each accepted mono float chunk,
immediately before decoding it. The callback receives the source sample rate,
the first source-frame index, and frame-zero origin in the `mn_monotonic_ns`
clock. The sample pointer is borrowed and valid only during the callback. Copy
into a bounded queue if another thread needs it. Do not block, access UI/network,
throw across the C boundary, or reenter `mn_*` functions in this callback: all
streams on the engine share this worker. The plugin only converts/queues audio
there; network work has its own worker. Stream destruction waits for the worker,
so callbacks are quiescent when destruction returns. Keep `context` alive until
then. Cancelling an optional consumer does not require unregistering the observer.

The tee does not guarantee that local ASR successfully transcribed those frames;
it identifies accepted input on the same clock as local transcript/activity events.

MN_EVENT_TRANSCRIPT is a **complete replacement snapshot** of (stream_id, utterance_id), not text to append. revision increases per utterance. A frontend groups adjacent tokens with the same speaker into bubbles and replaces that utterance on revisions. Keep unknown speaker 0 visible instead of guessing a person.

- MN_TEXT_FINAL: utterance ended. Native late punctuation may still revise its text.
- MN_SPEAKER_STABLE: diarization now covers the intervals. No further attribution revision is expected from this pipeline; the inferred person can still be wrong.
- MN_OVERLAP: at least two activity probabilities exceed 0.5 in a relevant frame. ASR still emits one hypothesis for the mixture, not independent simultaneous transcripts.

Speaker IDs 1–8 are scoped to a stream's lifetime. Use (stream_id,speaker) as a color key. IDs are not names, do not link a person across devices and do not survive reopening. Diarization persists across sentence boundaries. speaker_probability is mean activity in the token's initial window, not calibrated identity confidence. Low activity yields speaker 0.

MN_EVENT_ACTIVITY contains successive native-resolution intervals, 8 probabilities and a bit mask, including silence/overlap. Activity is independent of ASR, so consumers can render it before words arrive. Consecutive intervals may be merged for display.

MN_EVENT_STATE announces lifecycle transitions. MN_EVENT_ERROR contains a terminal stream error. Poll timeouts are normal. MN_CLOSED from poll means no events remain in a terminal stream; use stats to distinguish finish, cancel and failure.

Queues are bounded. Unconsumed revisions of one utterance may coalesce to the newest complete snapshot, including a final replacing a partial. Separate final utterances and activity are not silently dropped. Near event capacity the worker pauses that stream, creating input backpressure. Hardware callbacks cannot retry dropped audio: overflow/interruption fails the stream explicitly. Reopen after resolving the condition.

## Lifecycle

1. Initialize config, set model paths, GPU index, limits and policy. GPU -1 is CPU. A missing requested GPU errors without silently falling back.
2. Create engine and inspect actual backend/capabilities.
3. Warm up before opening user streams. Temporary silence streams compile/allocate common graphs without polluting user speaker state. Speech-specific operations can still incur additional first-use work.
4. Open streams; push PCM or start a selected device on each fresh stream. Windows supports WASAPI capture/loopback. Other platforms accept PCM/miniaudio capture; native loopback is not advertised there.
5. Poll continuously through a worker/UI bridge. Neither capture nor inference calls UI code.
6. mn_stream_endpoint requests a boundary after audio already accepted at that call. Recognition/diarization context persists. Automatic silence endpointing and maximum utterance length also bound retention.
7. mn_stream_finish stops capture, rejects further input, processes accepted audio and emits remaining finals. Poll until finished and empty. Finish is idempotent while draining; terminal streams return closed.
8. Cancel when a final is unnecessary, then destroy. New stream IDs are not recycled within an engine.

mn_stream_stop_device stops capture without flushing. Finish afterwards, or supply continuous PCM on the same format/timeline. Restart a device on a fresh stream; reopening a device on an already-used stream is rejected to avoid silently splicing discontinuous audio.

## Metrics

Stats count source frames. queue_frames excludes the active inference chunk; processed_frames advances after that chunk completes. inference_ns includes ASR, diarization and event construction, excluding queue wait. It is not GPU-only kernel time.

compute_histogram has upper bounds 0.5, 1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192 ms and infinity. Mean = inference_ns / inference_calls. Benchmark CPU includes replay, JSON logging and polling overhead. CPU working set and GPU dedicated/shared memory are separate measurements.
