#include "meeting_native.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
void check(bool b, const char *s) {
    if (!b)
        throw std::runtime_error(std::string(s) + ": " + mn_last_error());
}
void ok(int r) {
    check(r == 0, "API error");
}
int main(int argc, char **argv) {
    try {
        check(argc == 3, "ASR and diar paths required");
        mn_engine_config cfg;
        ok(mn_engine_config_init(&cfg, sizeof cfg));
        cfg.asr_model = argv[1];
        cfg.diar_model = argv[2];
        cfg.max_streams = 4;
        cfg.audio_queue_ms = 320;
        cfg.event_capacity = 32;
        cfg.max_utterance_ms = 3000;
        mn_engine *e = nullptr;
        ok(mn_engine_create(&cfg, &e));
        ok(mn_engine_warmup(e));
        mn_stream_config sc;
        ok(mn_stream_config_init(&sc, sizeof sc));
        sc.sample_rate = 48000;
        sc.channels = 2;
        std::vector<float> stereo(960 * 2, 0);
        mn_event *retained = nullptr;
        for (int cycle = 0; cycle < 4; ++cycle) {
            mn_stream *s = nullptr;
            ok(mn_stream_open(e, &sc, &s));
            check(mn_engine_destroy(e) == MN_BUSY, "live engine was destroyed");
            check(mn_stream_start_device(s, MN_DEVICE_CAPTURE, "nonexistent-device-id") ==
                      MN_INVALID,
                  "bad device ID accepted");
            float inf = INFINITY;
            check(mn_stream_push(s, &inf, 1) == MN_INVALID, "infinite PCM accepted");
            // Overflow is detected before dereferencing a buffer of this size.
            check(mn_stream_push(s, stereo.data(), 48000) == MN_WOULD_BLOCK, "audio bound missing");
            uint64_t accepted = 0;
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            for (int j = 0; j < 50;) {
                int r = mn_stream_push(s, stereo.data(), 960);
                if (r == MN_OK) {
                    ++j;
                    accepted += 960;
                } else
                    check(r == MN_WOULD_BLOCK, "unexpected push failure");
                mn_event *event = nullptr;
                while (mn_stream_poll(s, 0, &event) == MN_OK) {
                    if (!retained)
                        retained = event;
                    else
                        mn_event_destroy(event);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                check(std::chrono::steady_clock::now() < deadline, "push stalled");
            }
            ok(mn_stream_endpoint(s));
            ok(mn_stream_finish(s));
            check(mn_stream_push(s, nullptr, 0) == MN_CLOSED, "finish accepted new input");
            bool done = false;
            while (!done) {
                mn_event *event = nullptr;
                auto r = mn_stream_poll(s, 100, &event);
                if (r == MN_OK) {
                    mn_event_view v{};
                    v.size = sizeof v;
                    ok(mn_event_get(event, &v));
                    check(v.type != MN_EVENT_ERROR, "silence stream error");
                    check(v.type != MN_EVENT_TRANSCRIPT || !v.text || !*v.text,
                          "silence hallucinated text");
                    done = v.state == MN_FINISHED;
                    mn_event_destroy(event);
                } else
                    check(r == MN_TIMEOUT, "drain failed");
                check(std::chrono::steady_clock::now() < deadline, "drain stalled");
            }
            mn_stats stats{};
            stats.size = sizeof stats;
            ok(mn_stream_stats(s, &stats));
            check(stats.received_frames == accepted && stats.processed_frames == accepted,
                  "resampling input count mismatch");
            ok(mn_stream_destroy(s));
        }
        std::vector<mn_stream *> streams;
        for (int i = 0; i < 4; ++i) {
            mn_stream *s = nullptr;
            ok(mn_stream_open(e, &sc, &s));
            streams.push_back(s);
        }
        mn_stream *excess = nullptr;
        check(mn_stream_open(e, &sc, &excess) == MN_BUSY && excess == nullptr,
              "max streams ignored");
        for (auto *s : streams) {
            ok(mn_stream_cancel(s));
            check(mn_stream_push(s, nullptr, 0) == MN_CLOSED, "cancel accepted audio");
            ok(mn_stream_destroy(s));
        }
        // A stalled consumer must create bounded backpressure, then recover
        // without losing already-accepted audio or blocking destruction.
        mn_stream *stalled = nullptr;
        sc.sample_rate = 16000;
        sc.channels = 1;
        ok(mn_stream_open(e, &sc, &stalled));
        std::vector<float> silence(2560, 0);
        auto until = std::chrono::steady_clock::now() + std::chrono::seconds(25);
        bool pressured = false;
        while (!pressured && std::chrono::steady_clock::now() < until) {
            auto rc = mn_stream_push(stalled, silence.data(), 2560);
            check(rc == MN_OK || rc == MN_WOULD_BLOCK, "stalled producer failed");
            mn_stats stats{};
            stats.size = sizeof stats;
            ok(mn_stream_stats(stalled, &stats));
            pressured = stats.event_queue_depth >= 16 && rc == MN_WOULD_BLOCK;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(pressured, "event backpressure was not exercised");
        ok(mn_stream_finish(stalled));
        bool done = false;
        while (!done) {
            mn_event *event = nullptr;
            int rc = mn_stream_poll(stalled, 100, &event);
            if (rc == MN_OK) {
                mn_event_view event_view{};
                event_view.size = sizeof event_view;
                ok(mn_event_get(event, &event_view));
                check(event_view.type != MN_EVENT_ERROR, "stalled consumer lost a final");
                done = event_view.state == MN_FINISHED;
                mn_event_destroy(event);
            } else
                check(rc == MN_TIMEOUT, "stalled drain failed");
            check(std::chrono::steady_clock::now() < until, "stalled consumer did not recover");
        }
        mn_stats recovered{};
        recovered.size = sizeof recovered;
        ok(mn_stream_stats(stalled, &recovered));
        check(recovered.received_frames == recovered.processed_frames,
              "stalled consumer lost audio");
        uint64_t histogram_calls = 0;
        for (auto count : recovered.compute_histogram)
            histogram_calls += count;
        check(histogram_calls == recovered.inference_calls, "compute histogram lost samples");
        ok(mn_stream_destroy(stalled));
        ok(mn_engine_destroy(e));
        mn_event_view v{};
        v.size = sizeof v;
        ok(mn_event_get(retained, &v));
        check(v.type == MN_EVENT_STATE, "event did not outlive engine");
        mn_event_destroy(retained);
        std::puts("PASS: resampling, silence, endpoints, drain, backpressure, cancel, capacity, "
                  "device ID, event ownership, repeated stream teardown");
        return 0;
    } catch (const std::exception &x) {
        std::fprintf(stderr, "%s\n", x.what());
        return 1;
    }
}
