#include "meeting_native.h"
#include "ggml-backend.h"
#include "miniaudio.h"
#include "nemo_speech/asr.h"
#include "nemo_speech/diar.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

using Clock = std::chrono::steady_clock;
namespace {
thread_local std::string last_error;
void load_local_backends() {
    // A plugin DLL can live far from its host executable. Resolve backends
    // relative to this module instead of the host's working directory.
    std::filesystem::path module;
#ifdef _WIN32
    HMODULE handle = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&mn_abi_version), &handle)) {
        std::vector<wchar_t> path(32768);
        auto size = GetModuleFileNameW(handle, path.data(), DWORD(path.size()));
        if (size && size < path.size())
            module = std::wstring(path.data(), size);
    }
#else
    Dl_info info{};
    if (dladdr(reinterpret_cast<void *>(&mn_abi_version), &info) && info.dli_fname)
        module = info.dli_fname;
#endif
    if (!module.empty()) {
        auto path = module.parent_path().u8string();
        ggml_backend_load_all_from_path(reinterpret_cast<const char *>(path.c_str()));
    } else {
        throw std::runtime_error("cannot locate native module for backend loading");
    }
}
struct Failure : std::runtime_error {
    int code;
    Failure(int c, const std::string &s) : runtime_error(s), code(c) {}
};
void require(bool b, int c, const char *s) {
    if (!b)
        throw Failure(c, s);
}
void check(nemo_speech_asr_status s) {
    if (s)
        throw Failure(MN_RUNTIME, nemo_speech_asr_last_error());
}
template <class F> mn_status guarded(F &&f) noexcept {
    try {
        last_error.clear();
        f();
        return MN_OK;
    } catch (const Failure &x) {
        last_error = x.what();
        return x.code;
    } catch (const std::bad_alloc &) {
        last_error = "out of memory";
        return MN_NOMEM;
    } catch (const std::exception &x) {
        last_error = x.what();
        return MN_RUNTIME;
    } catch (...) {
        last_error = "unknown native exception";
        return MN_RUNTIME;
    }
}
template <class T> void valid(const T *p) {
    require(p, MN_INVALID, "null struct");
    require(p->size >= sizeof(T), MN_ABI_MISMATCH, "struct size is too small");
}
template <class T> void config(const T *p) {
    valid(p);
    require(p->abi_version == MN_ABI_VERSION, MN_ABI_MISMATCH, "unsupported ABI version");
}
constexpr uint32_t loopback_support() {
#ifdef _WIN32
    return 1;
#else
    return 0;
#endif
}
struct Token {
    std::string text;
    int64_t start = 0, end = 0;
    uint32_t speaker = 0, flags = 0;
    float p = 0;
};
struct Transcript {
    uint64_t id = 0, revision = 0;
    bool final = false;
    std::string text;
    std::vector<Token> tokens;
};
struct Device {
    ma_device_id native{};
    uint32_t kind = 0, is_default = 0;
    std::string id, name;
};
struct AudioContext {
    ma_context context{};
    AudioContext() {
#ifdef _WIN32
        ma_backend backend = ma_backend_wasapi;
        require(ma_context_init(&backend, 1, nullptr, &context) == MA_SUCCESS, MN_RUNTIME,
                "WASAPI initialization failed");
#else
        require(ma_context_init(nullptr, 0, nullptr, &context) == MA_SUCCESS, MN_RUNTIME,
                "audio context initialization failed");
#endif
    }
    ~AudioContext() {
        ma_context_uninit(&context);
    }
};
std::string device_key(const ma_context &c, const ma_device_id &id, uint32_t kind) {
    // Backend IDs contain a zero-terminated native identifier; initialize/copy
    // exactly its active bytes so enumeration padding never changes the key.
    std::string bytes;
    switch (c.backend) {
    case ma_backend_wasapi:
        for (auto ch : id.wasapi) {
            if (!ch)
                break;
            bytes.push_back(char(ch & 255));
            bytes.push_back(char((ch >> 8) & 255));
        }
        break;
    case ma_backend_alsa:
        bytes = id.alsa;
        break;
    case ma_backend_pulseaudio:
        bytes = id.pulse;
        break;
    case ma_backend_coreaudio:
        bytes = id.coreaudio;
        break;
    default:
        bytes.assign(reinterpret_cast<const char *>(&id), sizeof(id));
        break;
    }
    const char hex[] = "0123456789abcdef";
    std::string key = std::to_string(c.backend) + ":" + std::to_string(kind) + ":";
    for (unsigned char b : bytes) {
        key += hex[b >> 4];
        key += hex[b & 15];
    }
    return key;
}
std::vector<Device> enumerate(AudioContext &ctx) {
    ma_device_info *play = nullptr, *cap = nullptr;
    ma_uint32 np = 0, nc = 0;
    require(ma_context_get_devices(&ctx.context, &play, &np, &cap, &nc) == MA_SUCCESS, MN_RUNTIME,
            "device enumeration failed");
    std::vector<Device> out;
    auto add = [&](const ma_device_info &i, uint32_t kind) {
        out.push_back({i.id, kind, i.isDefault, device_key(ctx.context, i.id, kind), i.name});
    };
    for (ma_uint32 i = 0; i < nc; i++)
        add(cap[i], MN_DEVICE_CAPTURE);
    if (loopback_support())
        for (ma_uint32 i = 0; i < np; i++)
            add(play[i], MN_DEVICE_LOOPBACK);
    return out;
}
} // namespace
struct mn_device_list {
    std::vector<Device> devices;
};
struct mn_event {
    mn_event_view view{};
    std::string text;
    std::vector<std::string> strings;
    std::vector<mn_token> tokens;
    std::vector<mn_activity> activity;
    void bind() {
        view.text = text.c_str();
        for (size_t i = 0; i < tokens.size(); ++i)
            tokens[i].text = strings[i].c_str();
        view.tokens = tokens.data();
        view.token_count = uint32_t(tokens.size());
        view.activity = activity.data();
        view.activity_count = uint32_t(activity.size());
    }
};
struct mn_stream {
    mn_engine *engine = nullptr;
    uint64_t id = 0, tag = 0;
    uint32_t rate = 16000, channels = 1, state = MN_RUNNING;
    bool want_diar = true, finishing = false, endpoint = false, finalized = false;
    std::mutex mutex, device_mutex, producer_mutex;
    std::condition_variable cv;
    std::vector<float> ring;
    std::atomic<uint64_t> read_pos{0}, write_pos{0}, max_queue{0};
    std::atomic<bool> accepting{true};
    std::atomic<uint64_t> origin_ns{0};
    uint64_t endpoint_target = 0;
    std::vector<float> chunk;
    mn_audio_observer audio_observer = nullptr;
    void *audio_observer_context = nullptr;
    std::deque<std::unique_ptr<mn_event>> events;
    mn_stats stats{};
    std::atomic<uint64_t> rejected{0};
    std::atomic<bool> capture_fault{false}, capturing{false};
    std::unique_ptr<AudioContext> audio;
    std::unique_ptr<ma_device> device;
    nemo_speech_asr_stream *asr = nullptr;
    nemo_speech_diar_stream *diar = nullptr;
    uint64_t utterance = 1, sequence = 0;
    Transcript current, last_final;
    std::deque<Transcript> pending;
    uint64_t utterance_start_frame = 0;
    std::vector<float> probabilities;
    int64_t prob_base = 0, prob_end = 0;
    int speakers = 0;
    double frame_ms = 10;
    ~mn_stream() {
        if (device)
            ma_device_uninit(device.get());
        if (asr)
            nemo_speech_asr_stream_close(asr);
        if (diar)
            nemo_speech_diar_stream_close(diar);
    }
};
struct mn_engine {
    mn_engine_config config{};
    nemo_speech_asr_recognizer *asr = nullptr;
    nemo_speech_diar_model *diar = nullptr;
    std::mutex mutex;
    std::vector<mn_stream *> streams;
    size_t cursor = 0;
    std::thread worker;
    std::atomic<uint64_t> wake{0};
    std::atomic<bool> stopping{false};
    uint64_t next_id = 1;
    std::string backend;
    void notify() {
        wake.fetch_add(1, std::memory_order_release);
        wake.notify_one();
    }
    ~mn_engine() {
        stopping = true;
        notify();
        if (worker.joinable())
            worker.join();
        if (diar)
            nemo_speech_diar_destroy(diar);
        if (asr)
            nemo_speech_asr_destroy(asr);
    }
};
namespace {
std::unique_ptr<mn_event> make_event(mn_stream &s, uint32_t type) {
    auto e = std::make_unique<mn_event>();
    e->view.size = sizeof(mn_event_view);
    e->view.abi_version = MN_ABI_VERSION;
    e->view.type = type;
    e->view.stream_id = s.id;
    e->view.user_tag = s.tag;
    e->view.emitted_monotonic_ns = mn_monotonic_ns();
    e->view.timeline_origin_ns = s.origin_ns;
    return e;
}
void publish(mn_stream &s, std::unique_ptr<mn_event> e) {
    std::lock_guard lock(s.mutex);
    if (e->view.type == MN_EVENT_TRANSCRIPT) {
        // Complete snapshots replace an unconsumed revision of the same utterance.
        auto it = std::find_if(s.events.begin(), s.events.end(), [&](const auto &old) {
            return old->view.type == MN_EVENT_TRANSCRIPT &&
                   old->view.utterance_id == e->view.utterance_id;
        });
        if (it != s.events.end()) {
            s.events.erase(it);
            ++s.stats.partials_coalesced;
        }
    }
    require(s.events.size() < s.engine->config.event_capacity, MN_WOULD_BLOCK,
            "event queue exhausted; consumer must drain events");
    e->view.sequence = ++s.sequence;
    e->bind();
    s.events.push_back(std::move(e));
    s.cv.notify_all();
}
void state_event(mn_stream &s, uint32_t state, int status = 0, const char *text = "") {
    auto e = make_event(s, status ? MN_EVENT_ERROR : MN_EVENT_STATE);
    e->view.state = state;
    e->view.status = status;
    e->text = text;
    publish(s, std::move(e));
}
bool attribute(mn_stream &s, Transcript &t) {
    bool stable = true;
    for (auto &token : t.tokens) {
        token.speaker = 0;
        token.p = 0;
        token.flags = 0;
        if (!s.diar) {
            token.flags = MN_SPEAKER_STABLE;
            continue;
        }
        // RNNT emission intervals are coarse, not forced alignment. Limit the
        // attribution window to the first 240 ms to reduce turn-boundary bleed.
        int64_t a = std::max<int64_t>(0, int64_t(std::floor(token.start / s.frame_ms)));
        int64_t b = std::max(
            a + 1, int64_t(std::ceil(std::min(token.end, token.start + 240) / s.frame_ms)));
        if (b > s.prob_end && !s.finalized) {
            stable = false;
            continue;
        }
        token.flags = MN_SPEAKER_STABLE;
        b = std::min(b, s.prob_end);
        a = std::max(a, s.prob_base);
        if (b <= a)
            continue;
        std::array<double, 8> sum{};
        bool overlap = false;
        for (int64_t f = a; f < b; ++f) {
            int active = 0;
            for (int j = 0; j < s.speakers; ++j) {
                float p = s.probabilities[size_t(f - s.prob_base) * s.speakers + j];
                sum[j] += p;
                if (p >= 0.5f)
                    ++active;
            }
            overlap |= active > 1;
        }
        int best = int(std::max_element(sum.begin(), sum.begin() + s.speakers) - sum.begin());
        token.p = float(sum[best] / double(b - a));
        if (token.p >= 0.35f)
            token.speaker = best + 1;
        if (overlap)
            token.flags |= MN_OVERLAP;
    }
    return stable;
}
void transcript_event(mn_stream &s, Transcript &t) {
    bool stable = attribute(s, t);
    auto e = make_event(s, MN_EVENT_TRANSCRIPT);
    e->view.utterance_id = t.id;
    e->view.revision = ++t.revision;
    e->view.flags = (t.final ? MN_TEXT_FINAL : 0) | (stable ? MN_SPEAKER_STABLE : 0);
    e->text = t.text;
    for (const auto &w : t.tokens) {
        e->strings.push_back(w.text);
        e->tokens.push_back({w.start, w.end, nullptr, w.speaker, w.flags, w.p, 0});
        e->view.audio_ms = std::max(e->view.audio_ms, w.end);
        if (w.flags & MN_OVERLAP)
            e->view.flags |= MN_OVERLAP;
    }
    publish(s, std::move(e));
}
void read_diar(mn_stream &s) {
    if (!s.diar)
        return;
    const auto end = nemo_speech_diar_frame_count(s.diar);
    const auto count = end - s.prob_end;
    if (count <= 0)
        return;
    auto offset = s.probabilities.size();
    s.probabilities.resize(offset + size_t(count) * s.speakers);
    check(nemo_speech_diar_frame_probs_range(
        s.diar, s.prob_end, count, s.probabilities.data() + offset, size_t(count) * s.speakers));
    auto e = make_event(s, MN_EVENT_ACTIVITY);
    // One row per native 10 ms frame. Frames with no activity are retained.
    for (int64_t f = s.prob_end; f < end; ++f) {
        mn_activity a{};
        a.start_ms = int64_t(std::llround(f * s.frame_ms));
        a.end_ms = int64_t(std::llround((f + 1) * s.frame_ms));
        for (int j = 0; j < s.speakers; ++j) {
            a.probabilities[j] = s.probabilities[size_t(f - s.prob_base) * s.speakers + j];
            if (a.probabilities[j] >= 0.5f)
                a.speaker_mask |= 1u << j;
        }
        e->activity.push_back(a);
    }
    s.prob_end = end;
    e->view.audio_ms = int64_t(std::llround(end * s.frame_ms));
    e->view.flags = MN_SPEAKER_STABLE;
    publish(s, std::move(e));
    for (auto it = s.pending.begin(); it != s.pending.end();) {
        if (attribute(s, *it)) {
            transcript_event(s, *it);
            if (s.last_final.id == it->id)
                s.last_final = *it;
            it = s.pending.erase(it);
        } else
            ++it;
    }
    if (!s.current.text.empty())
        transcript_event(s, s.current);
    // Retain enough probabilities for the currently displayed utterance and
    // pending finals, with a 60-second floor; never retain the whole meeting.
    int64_t keep = std::max<int64_t>(0, end - int64_t(60000 / s.frame_ms));
    auto retain = [&](const Transcript &t) {
        for (const auto &w : t.tokens)
            keep = std::min(keep, int64_t(w.start / s.frame_ms));
    };
    retain(s.current);
    for (const auto &t : s.pending)
        retain(t);
    keep = std::max(keep, s.prob_base);
    if (keep - s.prob_base > int64_t(10000 / s.frame_ms)) {
        s.probabilities.erase(s.probabilities.begin(),
                              s.probabilities.begin() + size_t(keep - s.prob_base) * s.speakers);
        s.prob_base = keep;
    }
    nemo_speech_diar_discard_before(s.diar, s.prob_base);
}
void read_asr(mn_stream &s) {
    for (;;) {
        nemo_speech_asr_result *raw = nullptr;
        check(nemo_speech_asr_stream_next(s.asr, &raw));
        if (!raw)
            break;
        std::unique_ptr<nemo_speech_asr_result, decltype(&nemo_speech_asr_result_destroy)> r(
            raw, nemo_speech_asr_result_destroy);
        const char *late = nemo_speech_asr_result_late_punctuation(raw);
        if (late && *late && !s.last_final.text.empty()) {
            s.last_final.text += late;
            if (!s.last_final.tokens.empty())
                s.last_final.tokens.back().text += late;
            transcript_event(s, s.last_final);
            for (auto &p : s.pending)
                if (p.id == s.last_final.id)
                    p = s.last_final;
        }
        Transcript t;
        t.id = s.utterance;
        t.revision = s.current.revision;
        t.final = nemo_speech_asr_result_is_final(raw);
        const char *text = nemo_speech_asr_result_transcript(raw, 0);
        if (text)
            t.text = text;
        for (size_t i = 0; i < nemo_speech_asr_result_word_count(raw, 0); ++i) {
            Token w;
            const char *p = nemo_speech_asr_result_word_text(raw, 0, i);
            if (p)
                w.text = p;
            w.start = nemo_speech_asr_result_word_start_time(raw, 0, i);
            w.end = nemo_speech_asr_result_word_end_time(raw, 0, i);
            t.tokens.push_back(std::move(w));
        }
        if (!t.text.empty()) {
            transcript_event(s, t);
            if (t.final && !attribute(s, t))
                s.pending.push_back(t);
        }
        if (t.final) {
            if (!t.text.empty())
                s.last_final = t;
            ++s.utterance;
            s.current = {};
            s.utterance_start_frame = s.read_pos;
        } else
            s.current = std::move(t);
    }
}
void fail_stream(mn_stream &s, int code, const char *message) {
    {
        std::lock_guard lock(s.mutex);
        s.state = MN_FAILED;
        s.accepting = false;
        s.read_pos = s.write_pos.load();
    }
    try {
        state_event(s, MN_FAILED, code, message);
    } catch (...) { /* status remains visible through stats/poll */
    }
    s.cv.notify_all();
}
bool step(mn_stream &s) {
    bool finish = false, endpoint = false;
    {
        std::lock_guard lock(s.mutex);
        if (s.state >= MN_FINISHED)
            return false;
        if (s.capture_fault.exchange(false))
            throw Failure(
                MN_RUNTIME,
                "audio device stopped or capture queue overflowed; stream is discontinuous");
        if (s.events.size() + 16 >= s.engine->config.event_capacity)
            return false;
        const auto read = s.read_pos.load(std::memory_order_relaxed),
                   write = s.write_pos.load(std::memory_order_acquire);
        size_t n = std::min(size_t(write - read), size_t(s.rate * 160 / 1000));
        if (s.endpoint && s.endpoint_target >= read)
            n = std::min(n, size_t(s.endpoint_target - read));
        if (n < size_t(s.rate * 160 / 1000) && !s.finishing && !s.endpoint)
            return false;
        if (n == 0 && !s.finishing && !s.endpoint)
            return false;
        s.chunk.resize(n);
        for (size_t i = 0; i < n; ++i)
            s.chunk[i] = s.ring[(read + i) % s.ring.size()];
        s.read_pos.store(read + n, std::memory_order_release);
        finish = s.finishing && read + n == write;
        endpoint = s.endpoint && read + n >= s.endpoint_target;
        if (endpoint)
            s.endpoint = false;
        if (read + n - s.utterance_start_frame >=
            uint64_t(s.rate) * s.engine->config.max_utterance_ms / 1000)
            endpoint = true;
    }
    const auto start = mn_monotonic_ns();
    if (!s.chunk.empty()) {
        if (s.audio_observer)
            s.audio_observer(s.audio_observer_context, s.chunk.data(), uint32_t(s.chunk.size()),
                             s.rate, s.read_pos.load() - s.chunk.size(), s.origin_ns.load());
        if (s.diar) {
            check(nemo_speech_diar_stream_push_f32(s.diar, s.chunk.data(), s.chunk.size(), s.rate));
            read_diar(s);
        }
        check(nemo_speech_asr_stream_push_f32(s.asr, s.chunk.data(), s.chunk.size(), s.rate));
        read_asr(s);
    }
    if (endpoint) {
        check(nemo_speech_asr_stream_force_endpoint(s.asr));
        read_asr(s);
    }
    if (finish) {
        if (s.diar) {
            check(nemo_speech_diar_stream_finish(s.diar));
            s.finalized = true;
            read_diar(s);
        } else
            s.finalized = true;
        check(nemo_speech_asr_stream_finish(s.asr));
        read_asr(s);
        for (auto &t : s.pending)
            transcript_event(s, t);
        s.pending.clear();
    }
    const auto elapsed = mn_monotonic_ns() - start;
    {
        std::lock_guard lock(s.mutex);
        s.stats.processed_frames += s.chunk.size();
        ++s.stats.inference_calls;
        s.stats.inference_ns += elapsed;
        s.stats.max_inference_ns = std::max(s.stats.max_inference_ns, elapsed);
        unsigned bucket = 0;
        uint64_t bound = 500000;
        while (elapsed > bound && bucket < 15) {
            ++bucket;
            bound *= 2;
        }
        ++s.stats.compute_histogram[bucket];
        if (finish)
            s.state = MN_FINISHED;
    }
    if (finish)
        state_event(s, MN_FINISHED);
    return true;
}
void run(mn_engine &e) {
    while (!e.stopping) {
        auto epoch = e.wake.load(std::memory_order_acquire);
        bool worked = false;
        {
            std::lock_guard lock(e.mutex);
            const auto n = e.streams.size();
            for (size_t i = 0; i < n; ++i) {
                auto *s = e.streams[(e.cursor + i) % n];
                try {
                    worked = step(*s);
                } catch (const std::exception &x) {
                    fail_stream(*s, MN_RUNTIME, x.what());
                    worked = true;
                }
                if (worked) {
                    e.cursor = (e.cursor + i + 1) % n;
                    break;
                }
            }
        }
        if (!worked && !e.stopping)
            e.wake.wait(epoch, std::memory_order_acquire);
    }
}
mn_status push(mn_stream &s, const float *data, uint32_t frames, bool capture) {
    require(data || !frames, MN_INVALID, "null PCM buffer");
    require(s.accepting.load(std::memory_order_acquire), MN_CLOSED, "stream does not accept audio");
    const auto write = s.write_pos.load(std::memory_order_relaxed),
               read = s.read_pos.load(std::memory_order_acquire);
    if (frames > s.ring.size() - (write - read)) {
        s.rejected += frames;
        if (capture)
            s.capture_fault = true;
        s.engine->notify();
        return MN_WOULD_BLOCK;
    }
    for (size_t i = 0; i < size_t(frames) * s.channels; ++i)
        require(std::isfinite(data[i]), MN_INVALID, "PCM contains NaN or infinity");
    for (uint32_t i = 0; i < frames; ++i) {
        float sum = 0;
        for (uint32_t c = 0; c < s.channels; ++c)
            sum += data[size_t(i) * s.channels + c] / s.channels;
        s.ring[(write + i) % s.ring.size()] = std::clamp(sum, -1.0f, 1.0f);
    }
    s.write_pos.store(write + frames, std::memory_order_release);
    auto depth = write + frames - read, old = s.max_queue.load();
    while (depth > old && !s.max_queue.compare_exchange_weak(old, depth)) {
    }
    s.engine->notify();
    return MN_OK;
}
void capture_callback(ma_device *d, void *, const void *input, ma_uint32 frames) {
    auto *s = static_cast<mn_stream *>(d->pUserData);
    if (!s->capturing)
        return;
    if (s->write_pos == 0)
        s->origin_ns = mn_monotonic_ns() - uint64_t(frames) * 1000000000 / s->rate;
    try {
        push(*s, static_cast<const float *>(input), frames, true);
    } catch (...) {
        s->capture_fault = true;
        s->engine->notify();
    }
}
void device_notification(const ma_device_notification *n) {
    auto *s = static_cast<mn_stream *>(n->pDevice->pUserData);
    if (s->capturing && (n->type == ma_device_notification_type_stopped ||
                         n->type == ma_device_notification_type_interruption_began ||
                         n->type == ma_device_notification_type_rerouted)) {
        s->capture_fault = true;
        s->engine->notify();
    }
}
void stop_device(mn_stream &s) {
    std::lock_guard lock(s.device_mutex);
    s.capturing = false;
    if (s.device) {
        ma_device_uninit(s.device.get());
        s.device.reset();
        s.audio.reset();
    }
}
} // namespace

extern "C" {
uint32_t MN_CALL mn_abi_version() {
    return MN_ABI_VERSION;
}
const char *MN_CALL mn_last_error() {
    return last_error.c_str();
}
uint64_t MN_CALL mn_monotonic_ns() {
    return uint64_t(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch())
            .count());
}
mn_status MN_CALL mn_engine_config_init(mn_engine_config *c, uint32_t size) {
    return guarded([&] {
        require(c && size >= sizeof(*c), MN_ABI_MISMATCH, "engine config size");
        *c = {sizeof(*c), MN_ABI_VERSION, nullptr, nullptr, 0, 8, 4000, 512, 650, 2, 13, 30000};
    });
}
mn_status MN_CALL mn_stream_config_init(mn_stream_config *c, uint32_t size) {
    return guarded([&] {
        require(c && size >= sizeof(*c), MN_ABI_MISMATCH, "stream config size");
        *c = {sizeof(*c), MN_ABI_VERSION, 0, nullptr, 16000, 1, 1, 0, nullptr, 0, 1};
    });
}
mn_status MN_CALL mn_engine_create(const mn_engine_config *c, mn_engine **out) {
    return guarded([&] {
        require(out, MN_INVALID, "null output");
        *out = nullptr;
        config(c);
        require(c->asr_model && *c->asr_model, MN_INVALID, "ASR model path required");
        require(c->max_streams > 0 && c->max_streams <= 64 && c->audio_queue_ms >= 320 &&
                    c->audio_queue_ms <= 60000 && c->event_capacity >= 32 &&
                    c->event_capacity <= 65536 && c->endpoint_ms >= 160 &&
                    c->endpoint_ms <= 10000 && c->gpu_index >= -1 && c->cpu_threads >= 1 &&
                    c->cpu_threads <= 32 && c->diar_chunk_frames >= 4 &&
                    c->diar_chunk_frames <= 13 && c->max_utterance_ms >= 3000 &&
                    c->max_utterance_ms <= 60000,
                MN_INVALID, "invalid engine configuration");
        auto e = std::make_unique<mn_engine>();
        e->config = *c;
        static std::once_flag backends;
        std::call_once(backends, load_local_backends);
        if (c->gpu_index < 0)
            e->backend = "CPU";
        else {
            int idx = 0;
            for (size_t i = 0; i < ggml_backend_dev_count(); ++i) {
                auto dev = ggml_backend_dev_get(i);
                auto t = ggml_backend_dev_type(dev);
                if (t == GGML_BACKEND_DEVICE_TYPE_GPU || t == GGML_BACKEND_DEVICE_TYPE_IGPU) {
                    if (idx++ == c->gpu_index)
                        e->backend = ggml_backend_dev_description(dev);
                }
            }
            require(!e->backend.empty(), MN_UNSUPPORTED, "requested GPU is unavailable");
        }
        nemo_speech_asr_backend_config b{sizeof(b), c->gpu_index, int32_t(c->cpu_threads)};
        nemo_speech_asr_model_config m{sizeof(m), c->asr_model, nullptr};
        nemo_speech_asr_endpointing_config ep{sizeof(ep), true, false, int32_t(c->endpoint_ms)};
        nemo_speech_asr_batching_config batch{};
        batch.size = sizeof(batch);
        batch.enable = false;
        nemo_speech_asr_recognizer_config cfg{};
        cfg.size = sizeof(cfg);
        cfg.backend = &b;
        cfg.model = &m;
        cfg.endpointing = &ep;
        cfg.batching = &batch;
        check(nemo_speech_asr_create(&cfg, &e->asr));
        if (c->diar_model && *c->diar_model) {
            nemo_speech_diar_model_config dc{};
            dc.size = sizeof(dc);
            dc.model_path = c->diar_model;
            dc.gpu = c->gpu_index;
            dc.preset = "v3-streaming";
            dc.left_context_frames = -1;
            dc.chunk_frames = int32_t(c->diar_chunk_frames);
            check(nemo_speech_diar_create(&dc, &e->diar));
            require(nemo_speech_diar_num_speakers(e->diar) == 8, MN_UNSUPPORTED,
                    "this ABI implementation requires the V3 eight-speaker model");
        }
        e->worker = std::thread([p = e.get()] { run(*p); });
        *out = e.release();
    });
}
mn_status MN_CALL mn_engine_capabilities(mn_engine *e, mn_capabilities *c) {
    return guarded([&] {
        require(e, MN_INVALID, "null engine");
        valid(c);
        *c = {sizeof(*c),         MN_ABI_VERSION,
              e->diar ? 8u : 0u,  e->config.max_streams,
              loopback_support(), 0,
              e->backend.c_str()};
    });
}
mn_status MN_CALL mn_engine_warmup(mn_engine *e) {
    return guarded([&] {
        require(e, MN_INVALID, "null engine");
        std::lock_guard lock(e->mutex);
        require(e->streams.empty(), MN_BUSY, "warm up before opening user streams");
        mn_stream s;
        s.engine = e;
        auto options = nemo_speech_asr_recognition_options_default();
        options.interim_results = true;
        options.enable_word_time_offsets = true;
        check(nemo_speech_asr_streaming_recognize(e->asr, &options, &s.asr));
        if (e->diar)
            check(nemo_speech_diar_stream_open(e->diar, &s.diar));
        std::vector<float> silence(2560, 0);
        for (int i = 0; i < 9; ++i) {
            if (s.diar)
                check(nemo_speech_diar_stream_push_f32(s.diar, silence.data(), silence.size(),
                                                       16000));
            check(nemo_speech_asr_stream_push_f32(s.asr, silence.data(), silence.size(), 16000));
            for (;;) {
                nemo_speech_asr_result *r = nullptr;
                check(nemo_speech_asr_stream_next(s.asr, &r));
                if (!r)
                    break;
                nemo_speech_asr_result_destroy(r);
            }
        }
        if (s.diar)
            check(nemo_speech_diar_stream_finish(s.diar));
        check(nemo_speech_asr_stream_finish(s.asr));
        for (;;) {
            nemo_speech_asr_result *r = nullptr;
            check(nemo_speech_asr_stream_next(s.asr, &r));
            if (!r)
                break;
            nemo_speech_asr_result_destroy(r);
        }
    });
}
mn_status MN_CALL mn_engine_destroy(mn_engine *e) {
    return guarded([&] {
        require(e, MN_INVALID, "null engine");
        {
            std::lock_guard lock(e->mutex);
            require(e->streams.empty(), MN_BUSY, "destroy streams before engine");
        }
        delete e;
    });
}
mn_status MN_CALL mn_devices(mn_device_list **out) {
    return guarded([&] {
        require(out, MN_INVALID, "null output");
        *out = nullptr;
        AudioContext c;
        auto d = std::make_unique<mn_device_list>();
        d->devices = enumerate(c);
        *out = d.release();
    });
}
uint32_t MN_CALL mn_device_count(const mn_device_list *d) {
    return d ? uint32_t(d->devices.size()) : 0;
}
mn_status MN_CALL mn_device_get(const mn_device_list *d, uint32_t i, mn_device_info *out) {
    return guarded([&] {
        valid(out);
        require(d && i < d->devices.size(), MN_INVALID, "device index out of range");
        auto &v = d->devices[i];
        *out = {sizeof(*out), v.kind, v.is_default, 0, v.id.c_str(), v.name.c_str()};
    });
}
void MN_CALL mn_device_list_destroy(mn_device_list *d) {
    delete d;
}
mn_status MN_CALL mn_stream_open(mn_engine *e, const mn_stream_config *c, mn_stream **out) {
    return guarded([&] {
        require(out, MN_INVALID, "null output");
        *out = nullptr;
        require(e, MN_INVALID, "null engine");
        config(c);
        require(c->sample_rate >= 8000 && c->sample_rate <= 96000 && c->channels >= 1 &&
                    c->channels <= 8 && c->diarization <= 1 && c->boost_phrase_count <= 128 &&
                    std::isfinite(c->boost) && c->boost >= 0 && c->boost <= 10 && !c->reserved,
                MN_INVALID, "invalid stream configuration");
        require(!c->diarization || e->diar, MN_UNSUPPORTED, "no diarization model loaded");
        require(!c->boost_phrase_count || c->boost_phrases, MN_INVALID, "null boost phrase array");
        for (uint32_t i = 0; i < c->boost_phrase_count; ++i)
            require(c->boost_phrases[i] && std::strlen(c->boost_phrases[i]) <= 1024, MN_INVALID,
                    "invalid boost phrase");
        std::lock_guard lock(e->mutex);
        require(e->streams.size() < e->config.max_streams, MN_BUSY, "maximum stream count reached");
        auto s = std::make_unique<mn_stream>();
        s->engine = e;
        s->id = e->next_id++;
        s->tag = c->user_tag;
        s->rate = c->sample_rate;
        s->channels = c->channels;
        s->want_diar = c->diarization;
        s->origin_ns = c->timeline_origin_ns ? c->timeline_origin_ns : mn_monotonic_ns();
        s->ring.resize(size_t(c->sample_rate) * e->config.audio_queue_ms / 1000);
        s->chunk.reserve(c->sample_rate * 160 / 1000);
        s->current.id = 1;
        auto opts = nemo_speech_asr_recognition_options_default();
        opts.language_code = c->language;
        opts.interim_results = true;
        opts.enable_word_time_offsets = true;
        opts.enable_automatic_punctuation = true;
        nemo_speech_asr_speech_context sc{sizeof(sc), c->boost_phrases, c->boost_phrase_count,
                                          c->boost};
        if (c->boost_phrase_count) {
            opts.speech_contexts = &sc;
            opts.speech_context_count = 1;
        }
        check(nemo_speech_asr_streaming_recognize(e->asr, &opts, &s->asr));
        if (s->want_diar) {
            check(nemo_speech_diar_stream_open(e->diar, &s->diar));
            s->speakers = nemo_speech_diar_num_speakers(e->diar);
            s->frame_ms = 1000 * nemo_speech_diar_seconds_per_frame(e->diar);
        }
        state_event(*s, MN_RUNNING);
        e->streams.push_back(s.get());
        *out = s.release();
        e->notify();
    });
}
uint64_t MN_CALL mn_stream_id(const mn_stream *s) {
    return s ? s->id : 0;
}
mn_status MN_CALL mn_stream_set_audio_observer(mn_stream *s, mn_audio_observer observer, void *context) {
    return guarded([&] {
        require(s, MN_INVALID, "null stream");
        std::lock_guard engine(s->engine->mutex);
        std::lock_guard producer(s->producer_mutex);
        require(s->write_pos == 0 && !s->capturing, MN_BUSY, "register observer on a fresh stream");
        s->audio_observer = observer;
        s->audio_observer_context = context;
    });
}
mn_status MN_CALL mn_stream_push(mn_stream *s, const float *data, uint32_t frames) {
    return guarded([&] {
        require(s, MN_INVALID, "null stream");
        std::lock_guard lock(s->producer_mutex);
        require(!s->capturing, MN_BUSY, "device capture owns stream input");
        auto rc = push(*s, data, frames, false);
        if (rc)
            throw Failure(rc, "audio queue full; retry the same frames after draining");
    });
}
mn_status MN_CALL mn_stream_start_device(mn_stream *s, uint32_t kind, const char *id) {
    return guarded([&] {
        require(s, MN_INVALID, "null stream");
        require(kind == MN_DEVICE_CAPTURE || kind == MN_DEVICE_LOOPBACK, MN_INVALID,
                "invalid device kind");
        require(kind != MN_DEVICE_LOOPBACK || loopback_support(), MN_UNSUPPORTED,
                "native loopback is not available on this audio backend; use PCM ingress");
        std::lock_guard producer(s->producer_mutex);
        std::lock_guard lock(s->device_mutex);
        require(!s->device, MN_BUSY, "device already attached");
        {
            std::lock_guard l(s->mutex);
            require(s->state == MN_RUNNING && s->write_pos == 0, MN_BUSY,
                    "start device on a fresh stream");
        }
        auto ctx = std::make_unique<AudioContext>();
        auto devices = enumerate(*ctx);
        ma_device_id native{};
        bool found = false;
        if (id && *id) {
            for (const auto &d : devices)
                if (d.kind == kind && d.id == id) {
                    native = d.native;
                    found = true;
                    break;
                }
            require(found, MN_INVALID, "audio device ID not found");
        }
        auto cfg = ma_device_config_init(kind == MN_DEVICE_CAPTURE ? ma_device_type_capture
                                                                   : ma_device_type_loopback);
        cfg.sampleRate = s->rate;
        cfg.capture.format = ma_format_f32;
        cfg.capture.channels = s->channels;
        cfg.capture.pDeviceID = found ? &native : nullptr;
        cfg.dataCallback = capture_callback;
        cfg.notificationCallback = device_notification;
        cfg.pUserData = s;
        cfg.periodSizeInMilliseconds = 20;
        auto d = std::make_unique<ma_device>();
        require(ma_device_init(&ctx->context, &cfg, d.get()) == MA_SUCCESS, MN_RUNTIME,
                "audio device initialization failed");
        s->audio = std::move(ctx);
        s->device = std::move(d);
        s->capturing = true;
        if (ma_device_start(s->device.get()) != MA_SUCCESS) {
            s->capturing = false;
            ma_device_uninit(s->device.get());
            s->device.reset();
            s->audio.reset();
            throw Failure(MN_RUNTIME, "audio device start failed");
        }
    });
}
mn_status MN_CALL mn_stream_stop_device(mn_stream *s) {
    return guarded([&] {
        require(s, MN_INVALID, "null stream");
        stop_device(*s);
    });
}
mn_status MN_CALL mn_stream_endpoint(mn_stream *s) {
    return guarded([&] {
        require(s, MN_INVALID, "null stream");
        std::lock_guard producer(s->producer_mutex);
        std::lock_guard lock(s->mutex);
        require(s->state == MN_RUNNING, MN_CLOSED, "stream closed");
        s->endpoint = true;
        s->endpoint_target = s->write_pos;
        s->engine->notify();
    });
}
mn_status MN_CALL mn_stream_finish(mn_stream *s) {
    return guarded([&] {
        require(s, MN_INVALID, "null stream");
        std::lock_guard producer(s->producer_mutex);
        stop_device(*s);
        std::lock_guard lock(s->mutex);
        require(s->state == MN_RUNNING || s->state == MN_DRAINING, MN_CLOSED, "stream closed");
        s->accepting = false;
        s->finishing = true;
        s->state = MN_DRAINING;
        s->engine->notify();
    });
}
mn_status MN_CALL mn_stream_cancel(mn_stream *s) {
    return guarded([&] {
        require(s, MN_INVALID, "null stream");
        std::lock_guard producer(s->producer_mutex);
        stop_device(*s);
        std::lock_guard engine_lock(s->engine->mutex);
        {
            std::lock_guard lock(s->mutex);
            s->state = MN_CANCELLED;
            s->accepting = false;
            s->read_pos = s->write_pos.load();
        }
        state_event(*s, MN_CANCELLED);
        s->engine->notify();
    });
}
mn_status MN_CALL mn_stream_poll(mn_stream *s, uint32_t timeout, mn_event **out) {
    return guarded([&] {
        require(s && out, MN_INVALID, "null poll argument");
        *out = nullptr;
        require(timeout <= 60000, MN_INVALID, "poll timeout exceeds 60 seconds");
        std::unique_lock lock(s->mutex);
        auto ready = [&] { return !s->events.empty() || s->state >= MN_FINISHED; };
        if (!ready() && timeout)
            s->cv.wait_for(lock, std::chrono::milliseconds(timeout), ready);
        if (s->events.empty())
            throw Failure(s->state >= MN_FINISHED ? MN_CLOSED : MN_TIMEOUT, "no queued event");
        *out = s->events.front().release();
        s->events.pop_front();
        s->engine->notify();
    });
}
mn_status MN_CALL mn_stream_stats(mn_stream *s, mn_stats *out) {
    return guarded([&] {
        require(s, MN_INVALID, "null stream");
        valid(out);
        std::lock_guard lock(s->mutex);
        *out = s->stats;
        out->size = sizeof(*out);
        out->abi_version = MN_ABI_VERSION;
        out->state = s->state;
        out->event_queue_depth = uint32_t(s->events.size());
        auto read = s->read_pos.load();
        auto write = s->write_pos.load();
        out->received_frames = write;
        out->queue_frames = write - read;
        out->max_queue_frames = s->max_queue;
        out->rejected_frames = s->rejected;
    });
}
mn_status MN_CALL mn_stream_destroy(mn_stream *s) {
    return guarded([&] {
        require(s, MN_INVALID, "null stream");
        stop_device(*s);
        auto *e = s->engine;
        std::lock_guard lock(e->mutex);
        std::erase(e->streams, s);
        delete s;
        e->notify();
    });
}
mn_status MN_CALL mn_event_get(const mn_event *e, mn_event_view *out) {
    return guarded([&] {
        require(e, MN_INVALID, "null event");
        valid(out);
        *out = e->view;
    });
}
void MN_CALL mn_event_destroy(mn_event *e) {
    delete e;
}
}
