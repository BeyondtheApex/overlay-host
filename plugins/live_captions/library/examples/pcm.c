#include "meeting_native.h"
#include <stdio.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
/* Raw 16 kHz mono float32 PCM from stdin. */
int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: pcm ASR.gguf DIAR.gguf < audio.f32\n");
        return 2;
    }
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    mn_engine_config ec;
    mn_stream_config sc;
    mn_engine *engine = NULL;
    mn_stream *stream = NULL;
    mn_engine_config_init(&ec, sizeof ec);
    ec.asr_model = argv[1];
    ec.diar_model = argv[2];
    if (mn_engine_create(&ec, &engine) || mn_engine_warmup(engine))
        goto error;
    mn_stream_config_init(&sc, sizeof sc);
    sc.timeline_origin_ns = mn_monotonic_ns();
    if (mn_stream_open(engine, &sc, &stream))
        goto error;
    float audio[2560];
    size_t n = 0;
    int finishing = 0, done = 0;
    while (!done) {
        if (!finishing) {
            if (!n)
                n = fread(audio, sizeof(float), 2560, stdin);
            if (!n) {
                if (mn_stream_finish(stream))
                    goto error;
                finishing = 1;
            } else {
                int rc = mn_stream_push(stream, audio, (uint32_t)n);
                if (rc == MN_OK)
                    n = 0;
                else if (rc != MN_WOULD_BLOCK)
                    goto error;
            }
        }
        mn_event *event = NULL;
        int rc = mn_stream_poll(stream, 10, &event);
        if (rc == MN_OK) {
            mn_event_view v = {0};
            v.size = sizeof v;
            mn_event_get(event, &v);
            if (v.type == MN_EVENT_TRANSCRIPT)
                printf("utterance=%llu revision=%llu flags=%u %s\n",
                       (unsigned long long)v.utterance_id, (unsigned long long)v.revision, v.flags,
                       v.text);
            if (v.type == MN_EVENT_ERROR) {
                fprintf(stderr, "stream error: %s\n", v.text);
                mn_event_destroy(event);
                goto cleanup;
            }
            done = v.type == MN_EVENT_STATE && v.state == MN_FINISHED;
            mn_event_destroy(event);
        } else if (rc != MN_TIMEOUT && rc != MN_CLOSED)
            goto error;
    }
    mn_stream_destroy(stream);
    mn_engine_destroy(engine);
    return 0;
error:
    fprintf(stderr, "%s\n", mn_last_error());
cleanup:
    if (stream)
        mn_stream_destroy(stream);
    if (engine)
        mn_engine_destroy(engine);
    return 1;
}
