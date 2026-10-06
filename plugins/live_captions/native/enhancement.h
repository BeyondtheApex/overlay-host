#pragma once
#include "meeting_native.h"
#include "miniaudio.h"
#include "network.h"
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <thread>
#include <unordered_map>

namespace captions {
using Json = nlohmann::json;
Json service_defaults(bool asr);
void validate_service(const Json &service, bool asr);
Json correction_context(const std::deque<Json> &history, const Json &item, const Json &options);
std::string correction_prompt(const std::string &mode);
struct AudioBlock {
  uint64_t first{}, origin{};
  uint32_t rate{};
  std::vector<int16_t> samples;
};
class CloudStream {
public:
  CloudStream(Json config, std::string key, std::string label, uint64_t sessionOrigin,
              std::function<void(Json)> output);
  ~CloudStream();
  static void MN_CALL observe(void *, const float *, uint32_t, uint32_t, uint64_t,
                              uint64_t) noexcept;
  void finish();
  void cancel();
  bool done() const { return done_; }
  Json status();

private:
  void run();
  bool take(AudioBlock &block);
  void realtime();
  void upload();
  void update(const std::string &state, const std::string &message = "");
  Json config_;
  std::string key_, label_;
  uint64_t session_origin_{};
  std::function<void(Json)> output_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<AudioBlock> audio_;
  size_t queued_frames_{};
  bool finished_{};
  std::atomic<bool> cancelled_{}, done_{};
  std::shared_ptr<Network> network_;
  std::thread worker_;
  Json status_;
  std::unique_ptr<ma_data_converter> converter_;
  uint64_t converted_frames_{};
};
class Enhancements {
public:
  explicit Enhancements(const Json &config);
  ~Enhancements();
  CloudStream *add_stream(const std::string &key, const std::string &label, uint64_t origin);
  void request_llm(Json item, Json context);
  std::vector<Json> drain();
  void finish();
  bool idle();
  Json status();
  void disable(const std::string &service);

private:
  void emit(Json value);
  void llm_run();
  Json config_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Json> incoming_, jobs_;
  std::vector<std::unique_ptr<CloudStream>> streams_;
  std::thread llm_worker_;
  std::shared_ptr<Network> llm_network_;
  bool stopping_{}, llm_active_{};
  Json llm_status_;
  std::atomic<bool> llm_disabled_{};
};
} // namespace captions
