#ifndef MEETING_NATIVE_H
#define MEETING_NATIVE_H
#include <stdint.h>
#if defined(_WIN32)
#define MN_CALL __cdecl
#if defined(MN_BUILD)
#define MN_API __declspec(dllexport)
#else
#define MN_API __declspec(dllimport)
#endif
#else
#define MN_CALL
#define MN_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif
#define MN_ABI_VERSION 0x00010000u
/* ABI v1: 64-bit process, pack(8), UTF-8, cdecl. See docs/ABI.md for ownership.
 * Configuration strings are consumed synchronously. Event pointers remain
 * valid until mn_event_destroy, independently of stream/engine lifetime. */
typedef int32_t mn_status;
enum {
    MN_OK = 0,
    MN_INVALID = 1,
    MN_ABI_MISMATCH = 2,
    MN_RUNTIME = 3,
    MN_BUSY = 4,
    MN_WOULD_BLOCK = 5,
    MN_CLOSED = 6,
    MN_UNSUPPORTED = 7,
    MN_TIMEOUT = 8,
    MN_NOMEM = 9
};
enum { MN_EVENT_TRANSCRIPT = 1, MN_EVENT_ACTIVITY = 2, MN_EVENT_STATE = 3, MN_EVENT_ERROR = 4 };
enum { MN_TEXT_FINAL = 1, MN_SPEAKER_STABLE = 2, MN_OVERLAP = 4 };
enum { MN_RUNNING = 1, MN_DRAINING = 2, MN_FINISHED = 3, MN_FAILED = 4, MN_CANCELLED = 5 };
enum { MN_DEVICE_CAPTURE = 1, MN_DEVICE_LOOPBACK = 2 };
typedef struct mn_engine mn_engine;
typedef struct mn_stream mn_stream;
typedef struct mn_event mn_event;
typedef struct mn_device_list mn_device_list;
#pragma pack(push, 8)
typedef struct mn_engine_config {
    uint32_t size, abi_version;
    const char *asr_model, *diar_model;
    int32_t gpu_index; /* -1 CPU; >=0 GPU ordinal; no implicit CPU fallback. */
    uint32_t max_streams, audio_queue_ms, event_capacity;
    uint32_t endpoint_ms, cpu_threads;
    uint32_t diar_chunk_frames, max_utterance_ms; /* 4..13 coarse 80 ms frames; 3..60 s. */
} mn_engine_config;
typedef struct mn_stream_config {
    uint32_t size, abi_version;
    uint64_t user_tag;
    const char *language;
    uint32_t sample_rate, channels;
    uint32_t diarization, reserved;
    const char *const *boost_phrases;
    uint32_t boost_phrase_count;
    float boost;
    uint64_t timeline_origin_ns; /* PCM frame zero in mn_monotonic_ns clock; 0 = now. */
} mn_stream_config;
typedef struct mn_capabilities {
    uint32_t size, abi_version;
    uint32_t max_speakers, max_streams, loopback_supported, overlap_transcription;
    const char *backend;
} mn_capabilities;
typedef struct mn_device_info {
    uint32_t size, kind, is_default, reserved;
    const char *id, *name;
} mn_device_info;
typedef struct mn_token {
    int64_t start_ms, end_ms;
    const char *text;
    uint32_t speaker, flags;   /* 0 unknown, otherwise stream-scoped 1..8. */
    float speaker_probability; /* Mean model activity, not identity confidence. */
    uint32_t reserved;
} mn_token;
typedef struct mn_activity {
    int64_t start_ms, end_ms;
    uint32_t speaker_mask, reserved;
    float probabilities[8];
} mn_activity;
typedef struct mn_event_view {
    uint32_t size, abi_version, type, flags;
    uint64_t sequence, stream_id, user_tag, utterance_id, revision;
    int64_t audio_ms;
    uint64_t emitted_monotonic_ns;
    const char *text;
    const mn_token *tokens;
    uint32_t token_count, activity_count;
    const mn_activity *activity;
    int32_t status;
    uint32_t state;
    uint64_t timeline_origin_ns;
} mn_event_view;
typedef struct mn_stats {
    uint32_t size, abi_version, state, event_queue_depth;
    uint64_t received_frames, processed_frames, rejected_frames, queue_frames;
    uint64_t inference_calls, inference_ns, max_inference_ns, max_queue_frames;
    uint64_t partials_coalesced;
    uint64_t compute_histogram[16];
} mn_stats;
#pragma pack(pop)
MN_API uint32_t MN_CALL mn_abi_version(void);
MN_API const char *MN_CALL mn_last_error(void);
MN_API uint64_t MN_CALL mn_monotonic_ns(void);
MN_API mn_status MN_CALL mn_engine_config_init(mn_engine_config *, uint32_t size);
MN_API mn_status MN_CALL mn_stream_config_init(mn_stream_config *, uint32_t size);
MN_API mn_status MN_CALL mn_engine_create(const mn_engine_config *, mn_engine **);
MN_API mn_status MN_CALL mn_engine_capabilities(mn_engine *, mn_capabilities *);
MN_API mn_status MN_CALL mn_engine_warmup(mn_engine *);
MN_API mn_status MN_CALL mn_engine_destroy(mn_engine *);
MN_API mn_status MN_CALL mn_devices(mn_device_list **);
MN_API uint32_t MN_CALL mn_device_count(const mn_device_list *);
MN_API mn_status MN_CALL mn_device_get(const mn_device_list *, uint32_t index, mn_device_info *);
MN_API void MN_CALL mn_device_list_destroy(mn_device_list *);
MN_API mn_status MN_CALL mn_stream_open(mn_engine *, const mn_stream_config *, mn_stream **);
MN_API uint64_t MN_CALL mn_stream_id(const mn_stream *);
MN_API mn_status MN_CALL mn_stream_push(mn_stream *, const float *interleaved, uint32_t frames);
/* Optional mono PCM observation for the plugin's cloud-ASR branch. Invoked on
 * the inference worker before decoding accepted audio. Never block or call
 * mn_* functions inside it. The samples are borrowed for this call only.
 * Registration is permitted only before accepting audio. Existing ABI layouts
 * are unchanged. The observer is quiescent when stream_destroy returns. */
typedef void (MN_CALL *mn_audio_observer)(void *context, const float *mono,
    uint32_t frames, uint32_t sample_rate, uint64_t first_frame, uint64_t origin_ns);
MN_API mn_status MN_CALL mn_stream_set_audio_observer(mn_stream *, mn_audio_observer, void *context);
/* Device IDs come from mn_devices; null/empty selects the system default. */
MN_API mn_status MN_CALL mn_stream_start_device(mn_stream *, uint32_t kind, const char *device_id);
MN_API mn_status MN_CALL mn_stream_stop_device(mn_stream *);
MN_API mn_status MN_CALL mn_stream_endpoint(mn_stream *);
MN_API mn_status MN_CALL mn_stream_finish(mn_stream *);
MN_API mn_status MN_CALL mn_stream_cancel(mn_stream *);
MN_API mn_status MN_CALL mn_stream_poll(mn_stream *, uint32_t timeout_ms, mn_event **);
MN_API mn_status MN_CALL mn_stream_stats(mn_stream *, mn_stats *);
MN_API mn_status MN_CALL mn_stream_destroy(mn_stream *);
MN_API mn_status MN_CALL mn_event_get(const mn_event *, mn_event_view *);
MN_API void MN_CALL mn_event_destroy(mn_event *);
#ifdef __cplusplus
}
#endif
#endif
