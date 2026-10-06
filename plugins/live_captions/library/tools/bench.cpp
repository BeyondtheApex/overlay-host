#include "meeting_native.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <windows.h>
#endif
using Clock = std::chrono::steady_clock;
void ok(int rc) {
    if (rc)
        throw std::runtime_error(std::to_string(rc) + ": " + mn_last_error());
}
void expect(bool b, const char *why) {
    if (!b)
        throw std::runtime_error(why);
}
std::string q(const char *s) {
    std::string out = "\"";
    if (s)
        for (unsigned char c : std::string(s)) {
            switch (c) {
            case '\\':
                out += "\\\\";
                break;
            case '"':
                out += "\\\"";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 32) {
                    char b[7];
                    std::snprintf(b, sizeof b, "\\u%04x", c);
                    out += b;
                } else
                    out += char(c);
            }
        }
    return out + "\"";
}
uint16_t u16(const unsigned char *p) {
    return p[0] | (uint16_t(p[1]) << 8);
}
uint32_t u32(const unsigned char *p) {
    return u16(p) | (uint32_t(u16(p + 2)) << 16);
}
struct Audio {
    uint32_t rate = 0;
    std::vector<float> pcm;
};
Audio wav(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    expect(bool(in), "cannot open WAV");
    std::vector<unsigned char> b((std::istreambuf_iterator<char>(in)), {});
    expect(b.size() >= 12 && !std::memcmp(b.data(), "RIFF", 4) &&
               !std::memcmp(b.data() + 8, "WAVE", 4),
           "expected RIFF WAVE");
    int fmt = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    const unsigned char *data = nullptr;
    size_t size = 0;
    for (size_t p = 12; p + 8 <= b.size();) {
        uint32_t n = u32(b.data() + p + 4);
        expect(n <= b.size() - p - 8, "truncated WAV");
        if (!std::memcmp(b.data() + p, "fmt ", 4)) {
            expect(n >= 16, "invalid WAV format");
            fmt = u16(b.data() + p + 8);
            channels = u16(b.data() + p + 10);
            rate = u32(b.data() + p + 12);
            bits = u16(b.data() + p + 22);
        }
        if (!std::memcmp(b.data() + p, "data", 4)) {
            data = b.data() + p + 8;
            size = n;
        }
        p += 8 + n + (n & 1);
    }
    expect(data && rate && channels >= 1 && channels <= 8 &&
               ((fmt == 1 && bits == 16) || (fmt == 3 && bits == 32)),
           "expected PCM16 or float32 WAV");
    size_t width = bits / 8, frames = size / (width * channels);
    Audio a{rate, {}};
    a.pcm.resize(frames);
    for (size_t f = 0; f < frames; ++f)
        for (int c = 0; c < channels; ++c) {
            auto *p = data + (f * channels + c) * width;
            float x;
            if (fmt == 1)
                x = int16_t(u16(p)) / 32768.0f;
            else
                std::memcpy(&x, p, 4);
            a.pcm[f] += x / channels;
        }
    return a;
}
double cpu_seconds() {
#ifdef _WIN32
    FILETIME a, b, k, u;
    if (GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u)) {
        ULARGE_INTEGER x, y;
        x.LowPart = k.dwLowDateTime;
        x.HighPart = k.dwHighDateTime;
        y.LowPart = u.dwLowDateTime;
        y.HighPart = u.dwHighDateTime;
        return (x.QuadPart + y.QuadPart) / 1e7;
    }
#endif
    return 0;
}
uint64_t rss() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS p{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &p, sizeof p))
        return p.WorkingSetSize;
#endif
    return 0;
}
struct Replay {
    mn_stream *stream = nullptr;
    Audio audio;
    std::string path;
    size_t position = 0;
    bool finish_sent = false, done = false;
    double first_ms = -1;
    std::map<uint64_t, std::string> final;
    uint64_t partial_count = 0, activity_count = 0;
    std::vector<double> latency;
    mn_stats stats{};
};
struct GpuMemory {
    uint64_t dedicated_peak = 0, shared_peak = 0;
    bool available = false;
#ifdef _WIN32
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER dedicated = nullptr, shared = nullptr;
    GpuMemory() {
        if (PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS) {
            if (PdhAddEnglishCounterW(query, L"\\GPU Process Memory(*)\\Dedicated Usage", 0,
                                      &dedicated) != ERROR_SUCCESS)
                dedicated = nullptr;
            if (PdhAddEnglishCounterW(query, L"\\GPU Process Memory(*)\\Shared Usage", 0,
                                      &shared) != ERROR_SUCCESS)
                shared = nullptr;
        }
    }
    uint64_t value(PDH_HCOUNTER counter) {
        if (!counter)
            return 0;
        DWORD bytes = 0, count = 0;
        auto rc = PdhGetFormattedCounterArrayW(counter, PDH_FMT_LARGE, &bytes, &count, nullptr);
        if (rc != PDH_MORE_DATA)
            return 0;
        std::vector<unsigned char> buffer(bytes);
        auto *items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(buffer.data());
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_LARGE, &bytes, &count, items) !=
            ERROR_SUCCESS)
            return 0;
        std::wstring prefix = L"pid_" + std::to_wstring(GetCurrentProcessId()) + L"_";
        uint64_t total = 0;
        for (DWORD i = 0; i < count; ++i)
            if (std::wstring(items[i].szName).starts_with(prefix) &&
                (items[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA ||
                 items[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA)) {
                total += items[i].FmtValue.largeValue;
                available = true;
            }
        return total;
    }
    void sample() {
        if (query && PdhCollectQueryData(query) == ERROR_SUCCESS) {
            dedicated_peak = std::max(dedicated_peak, value(dedicated));
            shared_peak = std::max(shared_peak, value(shared));
        }
    }
    ~GpuMemory() {
        if (query)
            PdhCloseQuery(query);
    }
#else
    void sample() {}
#endif
};
void drain(Replay &r, std::ofstream &events, uint64_t start) {
    for (;;) {
        mn_event *e = nullptr;
        int rc = mn_stream_poll(r.stream, 0, &e);
        if (rc == MN_TIMEOUT || rc == MN_CLOSED)
            break;
        ok(rc);
        mn_event_view v{};
        v.size = sizeof(v);
        ok(mn_event_get(e, &v));
        double elapsed = double(int64_t(v.emitted_monotonic_ns - start)) / 1e6;
        events << "{\"stream\":" << v.stream_id << ",\"tag\":" << v.user_tag
               << ",\"type\":" << v.type << ",\"flags\":" << v.flags
               << ",\"utterance\":" << v.utterance_id << ",\"revision\":" << v.revision
               << ",\"elapsed_ms\":" << elapsed << ",\"audio_ms\":" << v.audio_ms
               << ",\"text\":" << q(v.text) << ",\"tokens\":[";
        for (uint32_t i = 0; i < v.token_count; ++i) {
            auto &t = v.tokens[i];
            if (i)
                events << ",";
            events << "{\"text\":" << q(t.text) << ",\"start\":" << t.start_ms
                   << ",\"end\":" << t.end_ms << ",\"speaker\":" << t.speaker
                   << ",\"flags\":" << t.flags << ",\"p\":" << t.speaker_probability << "}";
        }
        events << "],\"activity\":[";
        for (uint32_t i = 0; i < v.activity_count; ++i) {
            auto &a = v.activity[i];
            if (i)
                events << ",";
            events << "[" << a.start_ms << "," << a.end_ms << "," << a.speaker_mask;
            for (float p : a.probabilities)
                events << "," << p;
            events << "]";
        }
        events << "],\"state\":" << v.state << ",\"status\":" << v.status << "}\n";
        if (v.type == MN_EVENT_TRANSCRIPT && v.text && *v.text) {
            if (r.first_ms < 0)
                r.first_ms = elapsed;
            if (v.flags & MN_TEXT_FINAL)
                r.final[v.utterance_id] = v.text;
            else
                ++r.partial_count;
            for (uint32_t i = 0; i < v.token_count; ++i)
                if (v.tokens[i].end_ms >= 0)
                    r.latency.push_back(elapsed - v.tokens[i].end_ms);
        }
        if (v.type == MN_EVENT_ACTIVITY)
            r.activity_count += v.activity_count;
        int status = v.status;
        bool failed = v.type == MN_EVENT_ERROR;
        std::string message = v.text ? v.text : "";
        if (v.type == MN_EVENT_STATE && v.state == MN_FINISHED)
            r.done = true;
        mn_event_destroy(e);
        if (failed)
            throw std::runtime_error("stream error " + std::to_string(status) + ": " + message);
    }
}
double percentile(std::vector<double> v, double p) {
    if (v.empty())
        return -1;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(p * (v.size() - 1)))];
}
int main(int argc, char **argv) {
    try {
        if (argc == 1 || std::string(argv[1]) == "devices") {
            mn_device_list *d = nullptr;
            ok(mn_devices(&d));
            std::cout << "[";
            for (uint32_t i = 0; i < mn_device_count(d); ++i) {
                mn_device_info v{};
                v.size = sizeof(v);
                ok(mn_device_get(d, i, &v));
                if (i)
                    std::cout << ",";
                std::cout << "{\"kind\":" << v.kind << ",\"default\":" << v.is_default
                          << ",\"name\":" << q(v.name) << ",\"id\":" << q(v.id) << "}";
            }
            std::cout << "]\n";
            mn_device_list_destroy(d);
            return 0;
        }
        expect(argc >= 6, "usage: mn_bench replay ASR DIAR OUTPUT_PREFIX WAV... [--paced] [--cpu] "
                          "[--no-diar] [--slow-consumer] [--duration SECONDS]");
        std::string mode = argv[1], prefix = argv[4];
        bool paced = false, cpu = false, diar = true, slow = false;
        double duration = 0;
        uint32_t diar_chunk = 13;
        std::vector<std::string> paths;
        for (int i = 5; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--paced")
                paced = true;
            else if (a == "--cpu")
                cpu = true;
            else if (a == "--no-diar")
                diar = false;
            else if (a == "--slow-consumer")
                slow = true;
            else if (a == "--diar-chunk" && i + 1 < argc)
                diar_chunk = uint32_t(std::stoul(argv[++i]));
            else if (a == "--duration" && i + 1 < argc)
                duration = std::stod(argv[++i]);
            else
                paths.push_back(a);
        }
        expect(!paths.empty(), "WAV input required");
        mn_engine_config cfg;
        ok(mn_engine_config_init(&cfg, sizeof cfg));
        cfg.asr_model = argv[2];
        cfg.diar_model = diar ? argv[3] : nullptr;
        cfg.gpu_index = cpu ? -1 : 0;
        cfg.diar_chunk_frames = diar_chunk;
        double load_cpu = cpu_seconds();
        auto loading = Clock::now();
        mn_engine *engine = nullptr;
        ok(mn_engine_create(&cfg, &engine));
        double load_ms = std::chrono::duration<double, std::milli>(Clock::now() - loading).count();
        load_cpu = cpu_seconds() - load_cpu;
        mn_capabilities cap{};
        cap.size = sizeof cap;
        ok(mn_engine_capabilities(engine, &cap));
        auto warming = Clock::now();
        ok(mn_engine_warmup(engine));
        double warmup_ms =
            std::chrono::duration<double, std::milli>(Clock::now() - warming).count();
        std::vector<Replay> streams;
        for (size_t i = 0; i < paths.size(); ++i) {
            Replay r;
            r.path = paths[i];
            r.audio = wav(paths[i]);
            if (duration > 0) {
                auto original = r.audio.pcm;
                size_t n = size_t(duration * r.audio.rate);
                r.audio.pcm.resize(n);
                for (size_t j = original.size(); j < n; ++j)
                    r.audio.pcm[j] = original[j % original.size()];
            }
            mn_stream_config sc;
            ok(mn_stream_config_init(&sc, sizeof sc));
            sc.user_tag = i + 1;
            sc.sample_rate = r.audio.rate;
            sc.diarization = diar;
            ok(mn_stream_open(engine, &sc, &r.stream));
            streams.push_back(std::move(r));
        }
        expect(mn_engine_destroy(engine) == MN_BUSY, "engine lifetime guard failed");
        if (mode == "device") {
            expect(streams.size() == 1, "device mode takes one format WAV");
            ok(mn_stream_start_device(streams[0].stream, MN_DEVICE_LOOPBACK, nullptr));
            std::this_thread::sleep_for(std::chrono::seconds(1));
            ok(mn_stream_finish(streams[0].stream));
            streams[0].finish_sent = true;
        } else
            expect(mode == "replay", "unknown mode");
        if (mode == "replay") {
            float nan = std::nanf("");
            expect(mn_stream_push(streams[0].stream, &nan, 1) == MN_INVALID, "NaN PCM accepted");
        }
        std::ofstream events(prefix + ".events.jsonl");
        expect(bool(events), "cannot create event trace");
        uint64_t start = mn_monotonic_ns();
        double begin_cpu = cpu_seconds();
        auto begin = Clock::now();
        uint64_t peak = rss();
        uint64_t iteration = 0, backpressure = 0;
        GpuMemory gpu;
        auto next_memory = begin;
        std::ofstream memory(prefix + ".memory.jsonl");
        while (true) {
            bool all = true;
            auto target = begin + std::chrono::milliseconds(iteration * 20);
            if (paced && Clock::now() < target)
                std::this_thread::sleep_until(target);
            for (auto &r : streams) {
                if (!r.done)
                    all = false;
                if (!r.finish_sent) {
                    uint32_t n = uint32_t(
                        std::min(r.audio.pcm.size() - r.position,
                                 size_t(paced ? r.audio.rate / 50 : r.audio.rate * 160 / 1000)));
                    if (n) {
                        int rc = mn_stream_push(r.stream, r.audio.pcm.data() + r.position, n);
                        if (rc == MN_WOULD_BLOCK)
                            ++backpressure;
                        else {
                            ok(rc);
                            r.position += n;
                        }
                    }
                    if (r.position == r.audio.pcm.size()) {
                        ok(mn_stream_finish(r.stream));
                        r.finish_sent = true;
                        expect(mn_stream_push(r.stream, nullptr, 0) == MN_CLOSED,
                               "post-finish push accepted");
                    }
                }
                if (!slow || std::chrono::duration<double>(Clock::now() - begin).count() > 3)
                    drain(r, events, start);
                r.stats.size = sizeof r.stats;
                ok(mn_stream_stats(r.stream, &r.stats));
                expect(r.stats.state != MN_FAILED, "stream failed without error event");
            }
            peak = std::max(peak, rss());
            if (all)
                break;
            ++iteration;
            if (Clock::now() >= next_memory) {
                gpu.sample();
                memory << "{\"elapsed_s\":"
                       << std::chrono::duration<double>(Clock::now() - begin).count()
                       << ",\"working_set_bytes\":" << rss()
                       << ",\"gpu_dedicated_peak_bytes\":" << gpu.dedicated_peak << "}\n";
                next_memory = Clock::now() + std::chrono::seconds(1);
            }
            expect(std::chrono::duration<double>(Clock::now() - begin).count() < 600,
                   "replay exceeded ten-minute timeout");
            if (!paced ||
                std::all_of(streams.begin(), streams.end(), [](auto &r) { return r.finish_sent; }))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        double wall = std::chrono::duration<double>(Clock::now() - begin).count(),
               used_cpu = cpu_seconds() - begin_cpu;
        std::ofstream summary(prefix + ".summary.json");
        summary << "{\"backend\":" << q(cap.backend) << ",\"streams\":" << streams.size()
                << ",\"paced\":" << (paced ? "true" : "false")
                << ",\"diarization\":" << (diar ? "true" : "false") << ",\"load_ms\":" << load_ms
                << ",\"load_cpu_s\":" << load_cpu << ",\"wall_s\":" << wall
                << ",\"cpu_s\":" << used_cpu << ",\"cpu_machine_percent\":"
                << 100 * used_cpu / wall / std::max(1u, std::thread::hardware_concurrency())
                << ",\"peak_working_set_bytes\":" << peak
                << ",\"backpressure_retries\":" << backpressure << ",\"results\":[";
        for (size_t i = 0; i < streams.size(); ++i) {
            auto &r = streams[i];
            if (i)
                summary << ",";
            std::string text;
            for (auto &[id, t] : r.final) {
                if (!text.empty())
                    text += " ";
                text += t;
            }
            summary << "{\"source\":" << q(r.path.c_str()) << ",\"text\":" << q(text.c_str())
                    << ",\"audio_s\":" << double(r.audio.pcm.size()) / r.audio.rate
                    << ",\"first_text_ms\":" << r.first_ms << ",\"partials\":" << r.partial_count
                    << ",\"activity_frames\":" << r.activity_count
                    << ",\"observed_token_revision_delay_p50_ms\":" << percentile(r.latency, .5)
                    << ",\"observed_token_revision_delay_p95_ms\":" << percentile(r.latency, .95)
                    << ",\"processed_frames\":" << r.stats.processed_frames
                    << ",\"max_queue_ms\":" << 1000.0 * r.stats.max_queue_frames / r.audio.rate
                    << ",\"compute_mean_ms\":"
                    << r.stats.inference_ns / 1e6 / std::max<uint64_t>(1, r.stats.inference_calls)
                    << ",\"compute_max_ms\":" << r.stats.max_inference_ns / 1e6
                    << ",\"coalesced\":" << r.stats.partials_coalesced << "}";
            expect(r.stats.processed_frames == r.audio.pcm.size() || mode == "device",
                   "accepted audio was lost");
            ok(mn_stream_destroy(r.stream));
        }
        summary << "],\"warmup_ms\":" << warmup_ms << ",\"diar_chunk_frames\":" << diar_chunk
                << ",\"gpu_memory_available\":" << (gpu.available ? "true" : "false")
                << ",\"gpu_dedicated_peak_bytes\":" << gpu.dedicated_peak
                << ",\"gpu_shared_peak_bytes\":" << gpu.shared_peak << "}\n";
        ok(mn_engine_destroy(engine));
        std::cout << "wall=" << wall << "s cpu=" << used_cpu << "s rss=" << peak << " bytes; "
                  << prefix << ".summary.json\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
