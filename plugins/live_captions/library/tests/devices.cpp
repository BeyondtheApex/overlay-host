#include "meeting_native.h"
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
void ok(int rc) {
    if (rc)
        throw std::runtime_error(mn_last_error());
}
int main(int argc, char **argv) {
    try {
        if (argc != 3)
            return 2;
        mn_engine_config cfg;
        ok(mn_engine_config_init(&cfg, sizeof cfg));
        cfg.asr_model = argv[1];
        cfg.diar_model = argv[2];
        mn_engine *engine = nullptr;
        ok(mn_engine_create(&cfg, &engine));
        ok(mn_engine_warmup(engine));
        std::vector<mn_stream *> streams;
        for (uint32_t kind : {uint32_t(MN_DEVICE_CAPTURE), uint32_t(MN_DEVICE_LOOPBACK)}) {
            mn_stream_config c;
            ok(mn_stream_config_init(&c, sizeof c));
            c.sample_rate = 48000;
            c.channels = 1;
            mn_stream *s = nullptr;
            ok(mn_stream_open(engine, &c, &s));
            ok(mn_stream_start_device(s, kind, nullptr));
            streams.push_back(s);
        }
        auto start = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - start < std::chrono::seconds(2)) {
            for (auto *s : streams) {
                mn_event *e = nullptr;
                while (mn_stream_poll(s, 0, &e) == MN_OK)
                    mn_event_destroy(e);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        for (auto *s : streams)
            ok(mn_stream_finish(s));
        for (auto *s : streams) {
            bool done = false;
            while (!done) {
                mn_event *e = nullptr;
                int rc = mn_stream_poll(s, 100, &e);
                if (rc == MN_OK) {
                    mn_event_view v{};
                    v.size = sizeof v;
                    ok(mn_event_get(e, &v));
                    if (v.type == MN_EVENT_ERROR)
                        throw std::runtime_error(v.text);
                    done = v.state == MN_FINISHED;
                    mn_event_destroy(e);
                } else if (rc != MN_TIMEOUT)
                    ok(rc);
                if (std::chrono::steady_clock::now() - start > std::chrono::seconds(20))
                    throw std::runtime_error("device drain timed out");
            }
            mn_stats st{};
            st.size = sizeof st;
            ok(mn_stream_stats(s, &st));
            std::printf(
                "stream=%llu accepted=%llu processed=%llu rejected=%llu max_queue_frames=%llu\n",
                mn_stream_id(s), st.received_frames, st.processed_frames, st.rejected_frames,
                st.max_queue_frames);
            if (!st.received_frames || st.received_frames != st.processed_frames ||
                st.rejected_frames)
                throw std::runtime_error("device audio count failure");
            ok(mn_stream_destroy(s));
        }
        ok(mn_engine_destroy(engine));
        std::puts("PASS simultaneous default microphone and output loopback; audio/transcripts "
                  "were not saved");
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
