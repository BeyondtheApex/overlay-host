#include "session.h"
#include "merge.h"
#include "speakers.h"
#include "rows.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <windows.h>

namespace {
void check(mn_status code) {
  if (code != MN_OK)
    throw std::runtime_error(mn_last_error());
}
std::string utf8(const std::filesystem::path &path) {
  auto u = path.u8string();
  return {reinterpret_cast<const char *>(u.data()), u.size()};
}
std::string stamp() {
  SYSTEMTIME t{};
  GetLocalTime(&t);
  char s[64];
  std::snprintf(s, sizeof s, "%04u%02u%02u-%02u%02u%02u-%03u", t.wYear, t.wMonth, t.wDay, t.wHour,
                t.wMinute, t.wSecond, t.wMilliseconds);
  return s;
}
void bounded_number(const json &j, const char *key, double lo, double hi) {
  if (!j.at(key).is_number())
    throw std::runtime_error(std::string(key) + " 必须是数字");
  double n = j.at(key).get<double>();
  if (!std::isfinite(n) || n < lo || n > hi)
    throw std::runtime_error(std::string(key) + " 超出范围");
}
json public_config(json c) {
  for (auto key : {"cloudAsr", "llm"})
    if (c.contains(key)) {
      c[key]["apiKeySet"] = !c[key].value("apiKey", "").empty();
      c[key]["apiKey"] = "";
      c[key].erase("apiKeyProtected");
    }
  return c;
}
void validate(const json &c) {
  captions::validate_service(c.at("cloudAsr"), true);
  captions::validate_service(c.at("llm"), false);
  for (auto key : {"asrModel", "diarModel", "language", "hotwords"})
    if (!c.contains(key) || !c[key].is_string() ||
        c[key].get_ref<const std::string &>().size() > 16384)
      throw std::runtime_error(std::string("配置字段无效：") + key);
  for (auto key : {"gpu", "cpuThreads", "endpointMs", "diarChunk", "fontSize", "historyLimit"})
    if (!c.at(key).is_number_integer())
      throw std::runtime_error(std::string(key) + " 必须是整数");
  bounded_number(c, "gpu", -1, 15);
  bounded_number(c, "cpuThreads", 1, 16);
  bounded_number(c, "endpointMs", 320, 3000);
  bounded_number(c, "diarChunk", 4, 13);
  bounded_number(c, "fontSize", 12, 40);
  bounded_number(c, "opacity", 0.3, 1);
  bounded_number(c, "historyLimit", 100, 2000);
  bounded_number(c, "boost", 0, 10);
  for (auto key : {"diarization", "saveTranscript", "showPartial", "showTimestamps", "topmost", "compact"})
    if (!c.at(key).is_boolean())
      throw std::runtime_error(std::string(key) + " 必须是布尔值");
  if (!c.at("devices").is_array() || c["devices"].size() > 8)
    throw std::runtime_error("最多选择 8 个音频设备");
  std::vector<std::string> ids;
  for (const auto &d : c["devices"]) {
    if (!d.is_object() || !d.at("id").is_string() || !d.at("label").is_string() ||
        !d.at("kind").is_number_integer())
      throw std::runtime_error("音频设备配置无效");
    int k = d["kind"];
    std::string id = d["id"], label = d["label"];
    if ((k != 1 && k != 2) || id.size() > 2048 || label.size() > 256)
      throw std::runtime_error("音频设备配置超出范围");
    std::string key = std::to_string(k) + ":" + id;
    if (std::find(ids.begin(), ids.end(), key) != ids.end())
      throw std::runtime_error("不能重复选择同一音频设备");
    ids.push_back(key);
  }
}
std::vector<float> read_wav(const std::filesystem::path &path, uint32_t &rate) {
  std::ifstream f(path, std::ios::binary);
  if (!f)
    throw std::runtime_error("无法打开回放音频");
  char header[12];
  f.read(header, 12);
  if (f.gcount() != 12 || std::memcmp(header, "RIFF", 4) || std::memcmp(header + 8, "WAVE", 4))
    throw std::runtime_error("回放需要 PCM16 WAV 文件");
  uint16_t format = 0, channels = 0, bits = 0;
  std::vector<int16_t> pcm;
  while (f) {
    char tag[4];
    uint32_t bytes = 0;
    f.read(tag, 4);
    f.read(reinterpret_cast<char *>(&bytes), 4);
    if (!f)
      break;
    if (bytes > 64 * 1024 * 1024)
      throw std::runtime_error("回放音频超过 64 MiB");
    auto next = f.tellg() + std::streamoff(bytes + (bytes & 1));
    if (!std::memcmp(tag, "fmt ", 4) && bytes >= 16) {
      f.read(reinterpret_cast<char *>(&format), 2);
      f.read(reinterpret_cast<char *>(&channels), 2);
      f.read(reinterpret_cast<char *>(&rate), 4);
      f.seekg(6, std::ios::cur);
      f.read(reinterpret_cast<char *>(&bits), 2);
    }
    if (!std::memcmp(tag, "data", 4)) {
      pcm.resize(bytes / 2);
      f.read(reinterpret_cast<char *>(pcm.data()), bytes - (bytes & 1));
      if (!f)
        throw std::runtime_error("WAV 数据不完整");
    }
    f.seekg(next);
  }
  if (format != 1 || channels < 1 || channels > 8 || bits != 16 || rate < 8000 || rate > 96000 ||
      pcm.empty())
    throw std::runtime_error("回放仅支持 8–96 kHz PCM16 WAV");
  std::vector<float> mono(pcm.size() / channels);
  for (size_t i = 0; i < mono.size(); ++i)
    for (uint16_t c = 0; c < channels; ++c)
      mono[i] += pcm[i * channels + c] / (32768.0f * channels);
  return mono;
}
std::string clock_text(int64_t ms) {
  ms = std::max<int64_t>(0, ms);
  char out[40];
  std::snprintf(out, sizeof out, "%02lld:%02lld:%02lld,%03lld", ms / 3600000, ms / 60000 % 60,
                ms / 1000 % 60, ms % 1000);
  return out;
}
} // namespace

Session::Session(std::filesystem::path package, std::filesystem::path data)
    : package_(std::move(package)), data_(std::move(data)) {
  std::filesystem::create_directories(data_);
  config_ = {{"asrModel", utf8(package_ / "models/asr-q8.gguf")},
             {"diarModel", utf8(package_ / "models/diar-q8.gguf")},
             {"gpu", 0},
             {"cpuThreads", 2},
             {"endpointMs", 800},
             {"diarChunk", 13},
             {"diarization", true},
             {"language", ""},
             {"hotwords", ""},
             {"boost", 2.0},
             {"fontSize", 16},
             {"compact", true},
             {"opacity", 0.94},
             {"historyLimit", 500},
             {"saveTranscript", true},
             {"showPartial", true},
             {"showTimestamps", true},
             {"topmost", true},
             {"devices", json::array()},
             {"cloudAsr", captions::service_defaults(true)},
             {"llm", captions::service_defaults(false)}};
  for (const auto &p : {package_ / "local-defaults.json", data_ / "config.json"}) {
    if (std::filesystem::exists(p)) {
      try {
        std::ifstream f(p);
        json value;
        f >> value;
        auto merged = config_;
        merged.update(value);
        if (!value.contains("compact") && value.value("fontSize", 0) == 20)
          merged["fontSize"] = 16;
        for (auto key : {"cloudAsr", "llm"}) {
          auto service = captions::service_defaults(std::string(key) == "cloudAsr");
          if (value.contains(key))
            service.update(value[key]);
          if (service.contains("apiKeyProtected")) {
            service["apiKey"] = captions::unprotect_secret(service["apiKeyProtected"]);
            service.erase("apiKeyProtected");
          }
          merged[key] = std::move(service);
        }
        validate(merged);
        config_ = std::move(merged);
      } catch (const std::exception &e) {
        error_ = "配置读取失败：" + std::string(e.what());
      }
    }
  }
  worker_ = std::thread([this] { run(); });
}
Session::~Session() {
  {
    std::lock_guard lock(mutex_);
    shutting_down_ = true;
    wake_.notify_all();
  }
  worker_.join();
}
json Session::config() {
  std::lock_guard lock(mutex_);
  return public_config(config_);
}
void Session::persist_config(const json &value) {
  auto temporary = data_ / "config.json.tmp", destination = data_ / "config.json";
  {
    std::ofstream f(temporary, std::ios::binary | std::ios::trunc);
    auto saved = value;
    for (auto key : {"cloudAsr", "llm"}) {
      saved[key]["apiKeyProtected"] = captions::protect_secret(saved[key].value("apiKey", ""));
      saved[key].erase("apiKey");
      saved[key].erase("apiKeySet");
    }
    f << saved.dump(2);
    f.flush();
    if (!f)
      throw std::runtime_error("无法保存配置");
  }
  if (!MoveFileExW(temporary.c_str(), destination.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    throw std::runtime_error("无法替换配置文件");
}
json Session::configure(const json &value) {
  std::lock_guard lock(mutex_);
  if (phase_ == "loading" || phase_ == "running" || phase_ == "stopping")
    throw std::runtime_error("请先停止本次识别再修改配置");
  if (!value.is_object())
    throw std::runtime_error("配置必须是对象");
  auto next = config_;
  for (auto it = value.begin(); it != value.end(); ++it) {
    if (!next.contains(it.key()))
      throw std::runtime_error("未知配置项：" + it.key());
    if (it.key() == "cloudAsr" || it.key() == "llm") {
      if (!it.value().is_object())
        throw std::runtime_error("服务配置必须是对象");
      auto service = next[it.key()];
      for (auto field = it.value().begin(); field != it.value().end(); ++field) {
        if (field.key() == "apiKeySet")
          continue;
        if (field.key() == "clearKey") {
          if (field.value() == true)
            service["apiKey"] = "";
          continue;
        }
        if (!service.contains(field.key()))
          throw std::runtime_error("未知服务配置项：" + field.key());
        if (field.key() == "apiKey" && field.value() == "")
          continue;
        service[field.key()] = field.value();
      }
      next[it.key()] = std::move(service);
    } else
      next[it.key()] = it.value();
  }
  validate(next);
  persist_config(next);
  config_ = next;
  return public_config(config_);
}
json Session::devices() {
  mn_device_list *list = nullptr;
  check(mn_devices(&list));
  struct Guard {
    mn_device_list *p;
    ~Guard() { mn_device_list_destroy(p); }
  } guard{list};
  json result = json::array();
  for (uint32_t i = 0; i < mn_device_count(list); ++i) {
    mn_device_info d{};
    d.size = sizeof d;
    check(mn_device_get(list, i, &d));
    result.push_back(
        {{"id", d.id}, {"label", d.name}, {"kind", d.kind}, {"isDefault", d.is_default != 0}});
  }
  return result;
}
json Session::status_locked() {
  return {
      {"phase", phase_},
      {"error", error_},
      {"session", session_},
      {"backend", backend_},
      {"streams", streams_status_},
      {"journal", utf8(journal_path_)},
      {"elapsedMs",
       started_ns_ ? double((ended_ns_ ? ended_ns_ : mn_monotonic_ns()) - started_ns_) / 1e6 : 0},
      {"speakerNames", names_},
      {"enhancements", enhancement_status_},
      {"services", {{"asr", config_["cloudAsr"]["enabled"]}, {"llm", config_["llm"]["enabled"]}}}};
}
json Session::get_status() {
  std::lock_guard lock(mutex_);
  return status_locked();
}
json Session::snapshot(uint64_t after) {
  std::lock_guard lock(mutex_);
  refresh_rows_locked();
  bool reset = after == 0 || after < reset_revision_ || after > revision_ ||
               (!display_changes_.empty() && after + 1 < display_changes_.front().at("change").get<uint64_t>());
  json items = json::array();
  if (reset)
    for (const auto &h : display_rows_)
      items.push_back(h);
  else
    for (const auto &h : display_changes_)
      if (h.at("change").get<uint64_t>() > after)
        items.push_back(h);
  return {{"cursor", revision_},
          {"reset", reset},
          {"items", std::move(items)},
          {"status", status_locked()},
          {"config", public_config(config_)}};
}
void Session::refresh_rows_locked() {
  if (display_revision_ == revision_) return;
  auto deltas = captions::update_rows(display_rows_, history_, row_merges_, display_revision_, revision_, display_full_);
  for (auto &row : deltas) display_changes_.push_back(std::move(row));
  while (display_changes_.size() > 2048) display_changes_.pop_front();
  display_revision_ = revision_; display_full_ = false;
}
void Session::record_row_merges_locked() {
  ++revision_;
  display_full_ = true;
  if (journal_.is_open()) {
    journal_ << json{{"type", "row-merges"}, {"merges", row_merges_}}.dump() << '\n';
    journal_.flush();
    if (!journal_) { error_ = "合并记录保存失败；当前界面仍保留合并"; journal_.close(); }
  }
}
json Session::merge_row(const std::string &key, const std::string &next) {
  std::lock_guard lock(mutex_);
  refresh_rows_locked();
  auto find = [&](const std::string &k) { return std::find_if(display_rows_.begin(), display_rows_.end(),
    [&](const json &row) { return row.at("key") == k; }); };
  auto first = find(key), second = find(next);
  if (first == display_rows_.end() || second == display_rows_.end())
    throw std::runtime_error("字幕已更新，请重新选择要合并的行");
  row_merges_.push_back(captions::row_merge(*first, *second, "join:" + std::to_string(revision_ + 1)));
  record_row_merges_locked();
  return {{"merged", true}};
}
json Session::split_row(const std::string &key) {
  std::lock_guard lock(mutex_);
  refresh_rows_locked();
  auto it = std::find_if(display_rows_.begin(), display_rows_.end(), [&](const json &row) { return row.at("key") == key; });
  if (it == display_rows_.end()) throw std::runtime_error("该行已更新，请等待刷新");
  std::set<std::string> ids;
  for (const auto &id : it->at("mergeIds")) ids.insert(id.get<std::string>());
  if (ids.empty()) return {{"split", false}};
  auto &merges = row_merges_.get_ref<json::array_t &>();
  std::erase_if(merges, [&](const json &merge) { return ids.contains(merge.at("id").get<std::string>()); });
  record_row_merges_locked();
  return {{"split", true}};
}
json Session::start(const json &replay) {
  std::lock_guard lock(mutex_);
  if (phase_ == "loading" || phase_ == "running" || phase_ == "stopping")
    throw std::runtime_error("识别已经在运行");
  if (replay.empty() && config_["devices"].empty())
    throw std::runtime_error("请先选择麦克风或扬声器设备");
  if (!replay.empty() && (!replay.contains("files") || !replay["files"].is_array() ||
                          replay["files"].empty() || replay["files"].size() > 8))
    throw std::runtime_error("回放需要 1–8 个 WAV 文件");
  phase_ = "loading";
  error_.clear();
  start_pending_ = true;
  stop_pending_ = false;
  replay_ = replay;
  wake_.notify_all();
  return status_locked();
}
json Session::stop() {
  std::lock_guard lock(mutex_);
  if (phase_ == "running" || phase_ == "loading") {
    stop_pending_ = true;
    phase_ = "stopping";
    wake_.notify_all();
  }
  return status_locked();
}
json Session::clear() {
  std::lock_guard lock(mutex_);
  if (phase_ == "running" || phase_ == "loading" || phase_ == "stopping")
    throw std::runtime_error("请先停止识别再清空显示");
  history_.clear();
  display_full_ = true;
  display_rows_.clear(); display_changes_.clear(); row_merges_ = json::array();
  cloud_results_.clear();
  retained_after_.clear();
  reset_revision_ = ++revision_;
  return {{"cleared", true}};
}
json Session::rename(const std::string &key, const std::string &name) {
  if (key.empty() || key.size() > 200 || name.size() > 120)
    throw std::runtime_error("说话人名称超出范围");
  std::lock_guard lock(mutex_);
  names_[key] = name;
  return names_;
}
void Session::status(const std::string &phase, const std::string &error) {
  std::lock_guard lock(mutex_);
  phase_ = phase;
  if (!error.empty())
    error_ = error;
}
void Session::begin(const json &replay) {
  json c;
  {
    std::lock_guard lock(mutex_);
    c = config_;
  }
  std::string asr = c["asrModel"], diar = c["diarModel"];
  if (!std::filesystem::is_regular_file(std::filesystem::u8path(asr)) ||
      std::filesystem::file_size(std::filesystem::u8path(asr)) < 1024)
    throw std::runtime_error("ASR 模型不存在或文件不完整");
  if (c["diarization"].get<bool>() &&
      (!std::filesystem::is_regular_file(std::filesystem::u8path(diar)) ||
       std::filesystem::file_size(std::filesystem::u8path(diar)) < 1024))
    throw std::runtime_error("说话人模型不存在或文件不完整");
  mn_engine_config ec;
  check(mn_engine_config_init(&ec, sizeof ec));
  ec.asr_model = asr.c_str();
  ec.diar_model = c["diarization"].get<bool>() ? diar.c_str() : nullptr;
  ec.gpu_index = c["gpu"];
  ec.cpu_threads = c["cpuThreads"];
  ec.endpoint_ms = c["endpointMs"];
  ec.diar_chunk_frames = c["diarChunk"];
  ec.audio_queue_ms = 10000;
  ec.event_capacity = 1024;
  ec.max_streams = 8;
  check(mn_engine_create(&ec, &engine_));
  check(mn_engine_warmup(engine_));
  mn_capabilities caps{};
  caps.size = sizeof caps;
  check(mn_engine_capabilities(engine_, &caps));
  std::string session = stamp();
  std::filesystem::path journal_path;
  if (c["saveTranscript"]) {
    std::filesystem::create_directories(data_ / "sessions");
    journal_path = data_ / "sessions" / (session + ".jsonl");
    journal_.open(journal_path, std::ios::binary | std::ios::trunc);
    if (!journal_)
      throw std::runtime_error("无法建立字幕日志，请检查磁盘空间");
  }
  {
    std::lock_guard lock(mutex_);
    session_ = session;
    backend_ = caps.backend;
    names_ = json::object();
    journal_path_ = journal_path;
    history_.clear();
    display_full_ = true;
    display_rows_.clear(); display_changes_.clear(); row_merges_ = json::array();
    reset_revision_ = ++revision_;
    streams_status_ = json::array();
  }
  started_ns_ = mn_monotonic_ns();
  ended_ns_ = 0;
  cloud_results_.clear();
  retained_after_.clear();
  enhancements_finishing_ = false;
  last_alignment_ = {};
  if (c["cloudAsr"]["enabled"].get<bool>() || c["llm"]["enabled"].get<bool>())
    enhancements_ = std::make_unique<captions::Enhancements>(c);
  else
    enhancements_.reset();
  std::vector<std::string> phrases;
  std::istringstream words(c["hotwords"].get<std::string>());
  std::string line;
  while (std::getline(words, line))
    if (!line.empty()) {
      if (phrases.size() >= 128)
        throw std::runtime_error("热词最多 128 行");
      phrases.push_back(line);
    }
  std::vector<const char *> pointers;
  for (const auto &p : phrases)
    pointers.push_back(p.c_str());
  auto inputs = replay.empty() ? c["devices"] : replay.at("files");
  std::string language = c["language"];
  for (size_t i = 0; i < inputs.size(); ++i) {
    Stream s;
    s.key = session + ":" + std::to_string(i + 1);
    if (replay.empty()) {
      s.label = inputs[i]["label"];
      s.kind = inputs[i]["kind"];
      s.rate = 48000;
    } else {
      auto path = std::filesystem::u8path(inputs[i].get<std::string>());
      s.label = utf8(path.filename());
      s.audio = read_wav(path, s.rate);
    }
    mn_stream_config sc;
    check(mn_stream_config_init(&sc, sizeof sc));
    sc.sample_rate = s.rate;
    sc.user_tag = i + 1;
    sc.language = language.c_str();
    sc.diarization = c["diarization"].get<bool>() ? 1 : 0;
    sc.boost_phrases = pointers.data();
    sc.boost_phrase_count = uint32_t(pointers.size());
    sc.boost = c["boost"];
    check(mn_stream_open(engine_, &sc, &s.handle));
    if (enhancements_)
      if (auto *cloud = enhancements_->add_stream(s.key, s.label, started_ns_))
        check(mn_stream_set_audio_observer(s.handle, &captions::CloudStream::observe, cloud));
    streams_.push_back(std::move(s));
  }
  // Prepare every stream before beginning capture to reduce start skew.
  if (replay.empty())
    for (size_t i = 0; i < streams_.size(); ++i)
      check(mn_stream_start_device(streams_[i].handle, streams_[i].kind,
                                   inputs[i]["id"].get<std::string>().c_str()));
  {
    std::lock_guard lock(mutex_);
    phase_ = stop_pending_ ? "stopping" : "running";
  }
  last_stats_ = {};
}
void Session::consume(Stream &s, const mn_event_view &e) {
  const double offset = e.timeline_origin_ns && started_ns_
                            ? (double(e.timeline_origin_ns) - double(started_ns_)) / 1e6
                            : 0;
  if (e.type == MN_EVENT_ACTIVITY) {
    for (uint32_t i = 0; i < e.activity_count; i++) {
      auto a = e.activity[i];
      a.start_ms += int64_t(offset);
      a.end_ms += int64_t(offset);
      s.activity.push_back(a);
    }
    if (!s.activity.empty()) {
      auto cutoff = s.activity.back().end_ms - 120000;
      while (!s.activity.empty() && s.activity.front().end_ms < cutoff)
        s.activity.pop_front();
    }
    return;
  }
  if (e.type == MN_EVENT_ERROR) {
    s.error = e.text ? e.text : "识别发生错误";
    s.state = MN_FAILED;
    s.done = true;
    mn_stream_stop_device(s.handle);
    return;
  }
  if (e.type == MN_EVENT_STATE) {
    s.state = e.state;
    if (e.state >= MN_FINISHED)
      s.done = true;
    return;
  }
  if (e.type != MN_EVENT_TRANSCRIPT || !e.text || !*e.text)
    return;
  json item = {{"key", s.key + ":" + std::to_string(e.utterance_id)},
               {"stream", s.key},
               {"device", s.label},
               {"text", e.text},
               {"flags", e.flags},
               {"revision", e.revision},
               {"tokens", json::array()},
               {"startMs", e.token_count ? e.tokens[0].start_ms : e.audio_ms},
               {"endMs", e.audio_ms}};
  for (uint32_t i = 0; i < e.token_count; ++i) {
    auto &t = e.tokens[i];
    item["tokens"].push_back({{"text", t.text ? t.text : ""},
                              {"speaker", t.speaker},
                              {"flags", t.flags},
                              {"startMs", t.start_ms + offset},
                              {"endMs", t.end_ms + offset}});
  }
  if (e.timeline_origin_ns && started_ns_) {
    double offset = (double(e.timeline_origin_ns) - double(started_ns_)) / 1e6;
    item["startMs"] = std::max(0.0, item["startMs"].get<double>() + offset);
    item["endMs"] = std::max(item["startMs"].get<double>(), item["endMs"].get<double>() + offset);
  }
  std::lock_guard lock(mutex_);
  auto old = std::find_if(history_.begin(), history_.end(),
                          [&](const json &j) { return j["key"] == item["key"]; });
  item["localText"] = item["text"];
  item["localTokens"] = item["tokens"];
  item["source"] = "local";
  item["basis"] = ++basis_sequence_;
  if (old != history_.end()) {
    for (auto key : {"cloudParts", "cloudText", "displayChoice"})
      if (old->contains(key))
        item[key] = (*old)[key];
    const bool same = old->value("localText", "") == item["text"].get<std::string>();
    captions::select_text(item);
    if (same) {
      item["basis"] = (*old)["basis"];
      for (auto key : {"llmQueuedBasis", "llmChecked", "llmSuggestions", "beforeLlm", "llmText", "llmMode", "llmTokens"})
        if (old->contains(key))
          item[key] = (*old)[key];
      if (old->value("source", "") == "llm" && !old->value("llmText", "").empty()) {
        item["text"] = (*old)["llmText"];
        item["source"] = "llm";
        if (old->contains("llmTokens")) item["tokens"] = (*old)["llmTokens"];
      }
    }
  }
  const double start = item.value("startMs", 0.), end = item.value("endMs", start);
  const bool cloudOverlap = std::any_of(cloud_results_.begin(), cloud_results_.end(),
      [&](const json &cloud) { return cloud.at("stream") == s.key &&
        cloud.value("startMs", 0.) < end && cloud.value("endMs", 0.) > start; });
  commit_locked(std::move(item));
  // Reconcile a late partial before releasing the snapshot lock, too. Waiting
  // for local finalization/the periodic pass briefly showed it alongside the
  // cloud-first recovery row for the same audio.
  if ((e.flags & MN_TEXT_FINAL) || cloudOverlap)
    reconcile_cloud_locked();
}
void Session::queue_llm_locked(json &item) {
  if (!enhancements_ || !config_["llm"]["enabled"].get<bool>() || !(item.value("flags", 0) & 1) ||
      item.value("superseded", false) || item.value("displayChoice", "") == "local")
    return;
  if (item.value("llmQueuedBasis", uint64_t(0)) == item.value("basis", uint64_t(0)))
    return;
  auto context = captions::correction_context(history_, item, config_["llm"]);
  item["llmQueuedBasis"] = item["basis"];
  enhancements_->request_llm(item, std::move(context));
}
void Session::commit_locked(json item, bool schedule_llm) {
  auto cutoff = retained_after_.find(item.value("stream", ""));
  if (cutoff != retained_after_.end() && item.value("endMs", 0.) <= cutoff->second)
    return;
  if (schedule_llm)
    queue_llm_locked(item);
  item["change"] = ++revision_;
  if (journal_.is_open()) {
    journal_ << item.dump() << '\n';
    if (item.value("flags", 0) & MN_TEXT_FINAL)
      journal_.flush();
    if (!journal_) {
      error_ = "字幕日志写入失败；界面继续显示，请导出当前内容";
      journal_.close();
    }
  }
  auto it = std::find_if(history_.begin(), history_.end(),
                         [&](const json &old) { return old["key"] == item["key"]; });
  if (it != history_.end())
    *it = item;
  else
    history_.push_back(item);
  while (history_.size() > config_["historyLimit"].get<size_t>()) {
    const auto &expired = history_.front();
    auto &floor = retained_after_[expired.value("stream", "")];
    floor = std::max(floor, expired.value("endMs", 0.));
    history_.pop_front();
  }
}
void Session::reconcile_cloud_locked() {
  if (cloud_results_.empty())
    return;
  double newest = 0;
  for (const auto &s : streams_)
    newest = std::max(newest, 1000.0 * s.stats.processed_frames / s.rate);
  std::erase_if(cloud_results_, [&](const json &result) {
    auto floor = retained_after_.find(result.value("stream", ""));
    return result.value("endMs", 0.) < newest - 120000 ||
           (floor != retained_after_.end() && result.value("endMs", 0.) <= floor->second);
  });
  std::map<std::string, json> before;
  for (const auto &j : history_)
    before[j.at("key").get<std::string>()] = j;
  for (auto &cloud : cloud_results_) {
    auto stream = std::find_if(streams_.begin(), streams_.end(), [&](const Stream &s) {
      return s.key == cloud["stream"].get<std::string>();
    });
    if (stream != streams_.end())
      captions::assign_cloud_speakers(cloud, stream->activity,
                                     config_["cloudAsr"]["sentenceSpeakers"].get<bool>());
    auto floor = retained_after_.find(cloud.value("stream", ""));
    captions::align_cloud(history_, cloud, floor == retained_after_.end() ? -1 : floor->second);
  }
  std::vector<json> updates;
  for (auto &j : history_) {
    auto old = before.find(j.at("key").get<std::string>());
    bool textChanged =
        old == before.end() || old->second.value("cloudText", "") != j.value("cloudText", "");
    if (textChanged) {
      j["basis"] = ++basis_sequence_;
      j.erase("llmQueuedBasis");
      j.erase("llmText");
      j.erase("llmTokens");
      j.erase("llmMode");
      j.erase("llmChecked");
      j.erase("llmSuggestions");
      j.erase("beforeLlm");
    } else if (old != before.end() && old->second.value("source", "") == "llm") {
      j["text"] = old->second["text"];
      j["source"] = "llm";
      if (old->second.contains("llmTokens")) j["tokens"] = old->second["llmTokens"];
    }
    if (old == before.end() || old->second != j)
      updates.push_back(j);
  }
  for (auto &j : updates)
    commit_locked(std::move(j));
}
void Session::pump_enhancements() {
  if (!enhancements_)
    return;
  uint32_t disable = 0;
  {
    std::lock_guard lock(mutex_);
    disable = std::exchange(disable_services_, 0u);
  }
  if (disable & 1)
    enhancements_->disable("asr");
  if (disable & 2)
    enhancements_->disable("llm");
  auto incoming = enhancements_->drain();
  auto state = enhancements_->status();
  std::lock_guard lock(mutex_);
  enhancement_status_ = std::move(state);
  bool cloudChanged = false;
  for (auto &r : incoming) {
    try {
      if (r["type"] == "cloud") {
        if (!config_["cloudAsr"]["enabled"].get<bool>())
          continue;
        auto it = std::find_if(cloud_results_.begin(), cloud_results_.end(), [&](const json &old) {
          return old["id"] == r["id"] && old["stream"] == r["stream"];
        });
        if (it == cloud_results_.end())
          cloud_results_.push_back(std::move(r));
        else
          *it = std::move(r);
        while (cloud_results_.size() > 256)
          cloud_results_.pop_front();
        cloudChanged = true;
      } else if (r["type"] == "llm") {
        if (!config_["llm"]["enabled"].get<bool>())
          continue;
        auto it = std::find_if(history_.begin(), history_.end(),
                               [&](const json &j) { return j["key"] == r["key"]; });
        if (it != history_.end() &&
            it->value("basis", uint64_t(0)) == r.value("basis", uint64_t(1)) &&
            (*it)["text"] == r["baseText"] && !it->value("superseded", false)) {
          auto j = *it;
          captions::apply_llm(j, r["result"], config_["llm"]["mode"], config_["hotwords"]);
          j["llmText"] = j["text"];
          j["llmTokens"] = j["tokens"];
          commit_locked(std::move(j), false);
        }
      }
    } catch (const std::exception &e) {
      enhancement_status_["error"] = std::string("增强结果未采用：") + e.what();
    }
  }
  auto now = std::chrono::steady_clock::now();
  if (cloudChanged ||
      (!cloud_results_.empty() && now - last_alignment_ > std::chrono::seconds(1))) {
    reconcile_cloud_locked();
    last_alignment_ = now;
  }
}
json Session::disable_service(const std::string &service) {
  if (service != "asr" && service != "llm" && service != "all")
    throw std::runtime_error("服务名称无效");
  std::lock_guard lock(mutex_);
  auto next = config_;
  if (service == "asr" || service == "all")
    next["cloudAsr"]["enabled"] = false;
  if (service == "llm" || service == "all")
    next["llm"]["enabled"] = false;
  persist_config(next);
  config_ = std::move(next);
  if (service == "asr" || service == "all")
    disable_services_ |= 1;
  if (service == "llm" || service == "all")
    disable_services_ |= 2;
  wake_.notify_all();
  return public_config(config_);
}
json Session::select_revision(const std::string &key, const std::string &source) {
  if (source != "local" && source != "cloud" && source != "auto")
    throw std::runtime_error("版本选择无效");
  std::lock_guard lock(mutex_);
  auto it = std::find_if(history_.begin(), history_.end(),
                         [&](const json &j) { return j["key"] == key; });
  std::vector<std::deque<json>::iterator> targets;
  if (it != history_.end()) targets.push_back(it);
  else {
    refresh_rows_locked();
    auto row = std::find_if(display_rows_.begin(), display_rows_.end(), [&](const json &j) { return j.at("key") == key; });
    if (row == display_rows_.end()) throw std::runtime_error("该片段已不在内存历史中");
    for (const auto &m : row->at("members")) {
      auto raw = std::find_if(history_.begin(), history_.end(), [&](const json &j) { return j.at("key") == m.at("key"); });
      if (raw != history_.end()) targets.push_back(raw);
    }
  }
  for (auto target : targets) {
    if (source == "cloud" && target->value("cloudText", "").empty()) throw std::runtime_error("所选原始片段中有片段没有云端候选");
    if (source == "local" && target->value("cloudOnly", false)) throw std::runtime_error("所选原始片段中有云端补充，不能恢复不存在的本地文字");
  }
  for (auto target : targets) {
    auto j = *target;
    j["displayChoice"] = source;
    j["basis"] = ++basis_sequence_;
    j.erase("llmText");
    j.erase("llmTokens");
    j.erase("llmMode");
    j.erase("llmChecked");
    j.erase("llmSuggestions");
    j.erase("beforeLlm");
    j.erase("llmQueuedBasis");
    captions::select_text(j);
    commit_locked(std::move(j), source == "auto");
  }
  return {{"updated", true}, {"sources", targets.size()}};
}
void Session::pump() {
  bool stop = false;
  {
    std::lock_guard lock(mutex_);
    stop = stop_pending_;
  }
  for (auto &s : streams_) {
    if (s.done)
      continue;
    if (stop && !s.finished_input) {
      auto rc = mn_stream_finish(s.handle);
      if (rc != MN_CLOSED)
        check(rc);
      s.finished_input = true;
    }
    if (!s.audio.empty() && !s.finished_input) {
      auto due = size_t((mn_monotonic_ns() - started_ns_) * s.rate / 1000000000);
      uint32_t n = uint32_t(std::min({s.audio.size() - s.position, size_t(s.rate / 50),
                                      due > s.position ? due - s.position : size_t(0)}));
      if (n) {
        auto rc = mn_stream_push(s.handle, s.audio.data() + s.position, n);
        if (rc == MN_OK)
          s.position += n;
        else if (rc != MN_WOULD_BLOCK)
          check(rc);
      }
      if (s.position == s.audio.size()) {
        check(mn_stream_finish(s.handle));
        s.finished_input = true;
      }
    }
    for (;;) {
      mn_event *event = nullptr;
      auto rc = mn_stream_poll(s.handle, 0, &event);
      if (rc == MN_TIMEOUT || rc == MN_CLOSED)
        break;
      check(rc);
      struct Guard {
        mn_event *e;
        ~Guard() { mn_event_destroy(e); }
      } g{event};
      mn_event_view v{};
      v.size = sizeof v;
      check(mn_event_get(event, &v));
      consume(s, v);
    }
  }
  pump_enhancements();
  auto now = std::chrono::steady_clock::now();
  if (now - last_stats_ >= std::chrono::milliseconds(250) ||
      std::all_of(streams_.begin(), streams_.end(), [](const Stream &s) { return s.done; })) {
    json output = json::array();
    for (auto &s : streams_) {
      s.stats.size = sizeof s.stats;
      check(mn_stream_stats(s.handle, &s.stats));
      if (s.stats.state == MN_FAILED) {
        s.done = true;
        s.state = MN_FAILED;
        mn_stream_stop_device(s.handle);
      }
      output.push_back(
          {{"key", s.key},
           {"label", s.label},
           {"state", s.state},
           {"error", s.error},
           {"receivedFrames", s.stats.received_frames},
           {"processedFrames", s.stats.processed_frames},
           {"rejectedFrames", s.stats.rejected_frames},
           {"queueMs", 1000.0 * s.stats.queue_frames / s.rate},
           {"computeMs",
            s.stats.inference_calls ? s.stats.inference_ns / 1e6 / s.stats.inference_calls : 0}});
    }
    {
      std::lock_guard lock(mutex_);
      streams_status_ = std::move(output);
      if (std::any_of(streams_.begin(), streams_.end(),
                      [](const Stream &s) { return s.stats.rejected_frames > 0; }))
        error_ = "音频队列曾溢出，部分音频未被接受；已保留其余字幕。请减少通道"
                 "数或检查推理设备。";
    }
    last_stats_ = now;
  }
  if (std::all_of(streams_.begin(), streams_.end(), [](const Stream &s) { return s.done; })) {
    if (enhancements_) {
      if (!enhancements_finishing_) {
        enhancements_->finish();
        enhancements_finishing_ = true;
        int timeout;
        {
          std::lock_guard lock(mutex_);
          timeout = std::max(config_["cloudAsr"]["timeoutMs"].get<int>(),
                             config_["llm"]["timeoutMs"].get<int>());
          phase_ = "stopping";
        }
        enhancement_deadline_ = now + std::chrono::milliseconds(timeout + 2000);
      }
      if (!enhancements_->idle() && now < enhancement_deadline_)
        return;
      pump_enhancements();
    }
    bool failed = std::any_of(streams_.begin(), streams_.end(),
                              [](const Stream &s) { return s.state == MN_FAILED; });
    release();
    status(failed ? "error" : "stopped", failed ? "一个或多个音频通道中断，已保留收到的字幕" : "");
  }
}
void Session::release() {
  for (auto &s : streams_)
    if (s.handle) {
      mn_stream_destroy(s.handle);
      s.handle = nullptr;
    }
  streams_.clear();
  enhancements_.reset();
  if (engine_) {
    mn_engine_destroy(engine_);
    engine_ = nullptr;
  }
  std::lock_guard lock(mutex_);
  if (started_ns_ && !ended_ns_)
    ended_ns_ = mn_monotonic_ns();
  if (journal_.is_open()) {
    journal_.flush();
    journal_.close();
  }
}
void Session::run() {
  for (;;) {
    json replay;
    bool begin_now = false;
    {
      std::unique_lock lock(mutex_);
      if (!engine_ && !start_pending_ && !shutting_down_)
        wake_.wait(lock, [&] { return start_pending_ || shutting_down_; });
      if (shutting_down_)
        break;
      if (start_pending_) {
        begin_now = true;
        start_pending_ = false;
        replay = replay_;
      }
    }
    try {
      if (begin_now)
        begin(replay);
      if (engine_)
        pump();
    } catch (const std::exception &e) {
      std::string error = e.what();
      release();
      status("error", error);
    }
    if (engine_) {
      std::unique_lock lock(mutex_);
      wake_.wait_for(lock, std::chrono::milliseconds(10), [&] { return shutting_down_; });
    }
  }
  // Stop accepted device audio and drain queued finals before unloading DLLs.
  if (engine_) {
    try {
      {
        std::lock_guard lock(mutex_);
        stop_pending_ = true;
      }
      auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
      while (engine_ && std::chrono::steady_clock::now() < deadline) {
        pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    } catch (...) {
    }
  }
  release();
}
json Session::export_session(const std::string &format) {
  if (format != "txt" && format != "srt" && format != "json")
    throw std::runtime_error("导出格式无效");
  std::map<std::string, json> latest;
  json names;
  json merges;
  std::string session;
  {
    std::lock_guard lock(mutex_);
    if (journal_.is_open())
      journal_.flush();
    names = names_;
    merges = row_merges_;
    session = session_;
    if (!journal_path_.empty()) {
      std::ifstream file(journal_path_, std::ios::binary);
      std::string line;
      while (std::getline(file, line))
        if (!line.empty()) {
          auto j = json::parse(line);
          if (j.value("type", "") == "row-merges") { merges = j.at("merges"); continue; }
          const auto key = j.at("key").get<std::string>();
          latest[key] = std::move(j);
        }
    }
    for (auto &j : history_)
      latest[j.at("key").get<std::string>()] = j;
  }
  std::deque<json> sources;
  for (auto &[key, j] : latest)
    if (!j.value("superseded", false))
      sources.push_back(std::move(j));
  auto items = captions::transcript_rows(sources, merges);
  auto directory = data_ / "exports";
  std::filesystem::create_directories(directory);
  auto path = directory / ((session.empty() ? stamp() : session) + "-" + stamp() + "." + format);
  std::ofstream out(path, std::ios::binary);
  if (!out)
    throw std::runtime_error("无法创建导出文件");
  if (format == "json")
    out << json{{"session", session}, {"speakerNames", names}, {"utterances", items},
                {"sourceUtterances", sources}, {"rowMerges", merges}}.dump(2);
  else {
    size_t i = 0;
    for (const auto &j : items) {
      auto a = int64_t(j["startMs"].get<double>()), b = int64_t(j["endMs"].get<double>());
      if (format == "srt")
        out << ++i << "\n" << clock_text(a) << " --> " << clock_text(std::max(a + 1, b)) << "\n";
      else
        out << "[" << clock_text(a) << "] ";
      out << "[" << j["device"].get<std::string>();
      std::set<uint32_t> speakers;
      for (const auto &token : j["tokens"])
        speakers.insert(token["speaker"].get<uint32_t>());
      for (auto speaker : speakers) {
        const auto key = j["stream"].get<std::string>() + ":" + std::to_string(speaker);
        auto label = names.value(key, "");
        if (label.empty())
          label = speaker ? "说话人 " + std::to_string(speaker) : "说话人待定";
        out << " / " << label;
      }
      out << "] " << j["text"].get<std::string>() << (format == "srt" ? "\n\n" : "\n");
    }
  }
  out.flush();
  if (!out)
    throw std::runtime_error("字幕导出写入失败");
  return {{"path", utf8(path)}, {"utterances", items.size()}};
}
