#pragma once
#include "enhancement.h"
#include "meeting_native.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

using json = nlohmann::json;

// Inference and durable transcript state are independent of CEF lifetime.
// Loading and draining run off the UI thread.
class Session {
public:
  Session(std::filesystem::path package, std::filesystem::path data);
  ~Session();
  json config();
  json configure(const json &value);
  json devices();
  json snapshot(uint64_t after = 0);
  json get_status();
  json start(const json &replay = json::object());
  json stop();
  json clear();
  json rename(const std::string &key, const std::string &name);
  json export_session(const std::string &format);
  json disable_service(const std::string &service);
  json select_revision(const std::string &key, const std::string &source);
  json merge_row(const std::string &key, const std::string &next);
  json split_row(const std::string &key);

private:
  struct Stream {
    mn_stream *handle{};
    std::string key, label, error;
    uint32_t kind{}, state{MN_RUNNING};
    std::vector<float> audio;
    uint32_t rate{16000};
    size_t position{};
    bool finished_input{}, done{};
    mn_stats stats{};
    std::deque<mn_activity> activity;
  };
  void run();
  void begin(const json &replay);
  void pump();
  void release();
  void consume(Stream &stream, const mn_event_view &event);
  void commit_locked(json item, bool schedule_llm = true);
  void reconcile_cloud_locked();
  void pump_enhancements();
  void queue_llm_locked(json &item);
  void refresh_rows_locked();
  void record_row_merges_locked();
  void persist_config(const json &value);
  void status(const std::string &phase, const std::string &error = "");
  json status_locked();
  std::filesystem::path package_, data_, journal_path_;
  std::mutex mutex_;
  std::condition_variable wake_;
  json config_, names_ = json::object(), streams_status_ = json::array();
  std::string phase_{"idle"}, error_, session_, backend_;
  std::deque<json> history_;
  std::vector<json> display_rows_;
  std::deque<json> display_changes_;
  json row_merges_ = json::array();
  uint64_t display_revision_{uint64_t(-1)};
  bool display_full_{true};
  uint64_t revision_{}, reset_revision_{};
  std::thread worker_;
  bool shutting_down_{}, start_pending_{}, stop_pending_{};
  json replay_;
  mn_engine *engine_{};
  std::vector<Stream> streams_;
  std::ofstream journal_;
  uint64_t started_ns_{}, ended_ns_{};
  std::chrono::steady_clock::time_point last_stats_;
  std::unique_ptr<captions::Enhancements> enhancements_;
  std::deque<json> cloud_results_;
  std::map<std::string, double> retained_after_;
  json enhancement_status_ = json::object();
  bool enhancements_finishing_{};
  uint32_t disable_services_{};
  uint64_t basis_sequence_{};
  std::chrono::steady_clock::time_point enhancement_deadline_, last_alignment_;
};
