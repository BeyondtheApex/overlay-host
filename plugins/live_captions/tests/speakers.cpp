#include "../native/speakers.h"
#include <chrono>
#include <iostream>
#include <stdexcept>
using captions::Json;
namespace {
int checks = 0;
void require(bool ok, const char *name) {
  if (!ok) throw std::runtime_error(name);
  ++checks;
}
Json cloud() {
  Json j = {{"id", "sentence"}, {"stream", "s"}, {"device", "test"},
            {"startMs", 0}, {"endMs", 4000}, {"text", ""}, {"tokens", Json::array()},
            {"boundaries", Json::array({{{"startMs", 0}, {"endMs", 4000}, {"kind", "semantic"}}})}};
  for (int i = 0; i < 20; ++i) {
    auto text = std::to_string(i) + (i == 19 ? "." : " ");
    j["text"] = j["text"].get<std::string>() + text;
    j["tokens"].push_back({{"text", text}, {"startMs", i * 200}, {"endMs", (i + 1) * 200},
                            {"speaker", 0}, {"flags", 0}});
  }
  return j;
}
std::deque<mn_activity> activity() {
  std::deque<mn_activity> out;
  for (int i = 0; i < 40; ++i) {
    mn_activity f{};
    f.start_ms = i * 100; f.end_ms = f.start_ms + 100;
    f.probabilities[0] = .9f; f.probabilities[1] = .05f;
    out.push_back(f);
  }
  return out;
}
bool all_speaker(const Json &j, int id) {
  for (const auto &t : j.at("tokens")) if (t["speaker"] != id) return false;
  return true;
}
} // namespace
void speaker_tests() {
  auto a = activity();
  for (int i = 10; i < 12; ++i) { a[i].probabilities[0] = .05f; a[i].probabilities[1] = .9f; }
  auto c = cloud(); const auto originalText = c["text"];
  captions::assign_cloud_speakers(c, a, true);
  require(all_speaker(c, 1), "short wrong flip merges into sentence speaker");
  require(c["text"] == originalText && c["tokens"].size() == 20, "smoothing preserves every word");
  captions::assign_cloud_speakers(c, a, false);
  require(c["tokens"][5]["speaker"] == 2 && c["speakerSpans"].empty(), "disabled restores word decisions");
  auto upload = c; upload.erase("boundaries");
  captions::assign_cloud_speakers(upload, a, true);
  require(upload["speakerSpans"].empty() && upload["tokens"][5]["speaker"] == 2,
          "upload block without boundaries must not be flattened");
  captions::assign_cloud_speakers(c, a, true);

  auto turns = activity();
  for (size_t i = 20; i < turns.size(); ++i) { turns[i].probabilities[0] = .05f; turns[i].probabilities[1] = .9f; }
  auto switched = cloud();
  captions::assign_cloud_speakers(switched, turns, true);
  require(switched["tokens"][9]["speaker"] == 1 && switched["tokens"][10]["speaker"] == 2 &&
          switched["speakerSpans"].size() == 2, "sustained turn overrides single sentence");
  switched["boundaries"] = Json::array({{{"startMs", 0}, {"endMs", 2000}, {"kind", "semantic"}},
                                          {{"startMs", 2000}, {"endMs", 4000}, {"kind", "semantic"}}});
  captions::assign_cloud_speakers(switched, turns, true);
  require(switched["tokens"][0]["speaker"] == 1 && switched["tokens"].back()["speaker"] == 2,
          "adjacent sentences can belong to different speakers");

  auto shortReply = cloud(); shortReply["startMs"] = 3600;
  shortReply["tokens"] = Json::array({{{"text", "嗯"}, {"startMs", 3600}, {"endMs", 4000}}});
  shortReply["boundaries"] = Json::array({{{"startMs", 3600}, {"endMs", 4000}, {"kind", "semantic"}}});
  captions::assign_cloud_speakers(shortReply, turns, true);
  require(shortReply["tokens"][0]["speaker"] == 2, "short reply with its own boundary keeps identity");

  auto over = activity();
  for (int i = 10; i < 16; ++i) over[i].probabilities[1] = .8f;
  auto overlapping = cloud(); captions::assign_cloud_speakers(overlapping, over, true);
  require(overlapping["tokens"][5]["speaker"] == 0 && overlapping["tokens"][5]["flags"] == 4,
          "overlap is uncertain and visibly marked");
  require(overlapping["tokens"][4]["speaker"] == 1 && overlapping["tokens"][8]["speaker"] == 1,
          "overlap does not erase neighbouring single-speaker evidence");
  auto ambiguous = activity();
  for (auto &f : ambiguous) { f.probabilities[0] = .55f; f.probabilities[1] = .45f; }
  auto unknown = cloud(); captions::assign_cloud_speakers(unknown, ambiguous, true);
  require(all_speaker(unknown, 0), "ambiguous evidence remains unknown");
  captions::assign_cloud_speakers(unknown, {}, true);
  require(all_speaker(unknown, 0) && unknown["speakerSpans"].empty(), "no activity fabricates no identity");
  auto prefix = activity(); prefix.resize(20);
  auto late = cloud(); captions::assign_cloud_speakers(late, prefix, true);
  require(late["speakerSpans"].empty(), "early diarization cannot label unanalysed sentence tail");
  captions::assign_cloud_speakers(late, a, true);
  require(all_speaker(late, 1), "late activity stabilizes sentence on reconciliation");

  // One cloud sentence spans two local rows. Neither source wording nor raw
  // local identities may be destroyed, including manual local-text selection.
  std::deque<Json> history;
  for (int part = 0; part < 2; ++part) {
    Json raw = Json::array(); std::string text;
    for (int i = part * 10; i < (part + 1) * 10; ++i) {
      auto t = c["tokens"][i]; t["speaker"] = 2; raw.push_back(t); text += t["text"].get<std::string>();
    }
    history.push_back({{"key", std::to_string(part)}, {"stream", "s"}, {"device", "test"},
                       {"text", text}, {"localText", text}, {"tokens", raw}, {"localTokens", raw},
                       {"startMs", part * 2000}, {"endMs", (part + 1) * 2000}, {"flags", 1},
                       {"displayChoice", "local"}});
  }
  auto raw0 = history[0]["localTokens"], raw1 = history[1]["localTokens"];
  auto other = history[0]; other["stream"] = "other"; other["key"] = "other"; history.push_back(other);
  captions::align_cloud(history, c);
  require(all_speaker(history[0], 1) && all_speaker(history[1], 1), "sentence identity crosses local row boundaries");
  require(history[0]["localTokens"] == raw0 && history[1]["localTokens"] == raw1, "raw local identities retained");
  require(history[0]["source"] == "local" && history[0]["text"] == history[0]["localText"] &&
          history[0]["speakerBasis"] == "cloud-sentence", "manual local wording still gets sentence attribution");
  require(history[2] == other, "device channels stay isolated");
  auto rejected = history[0]; rejected["localText"] = "保留这段完全不同的本地文字";
  rejected["localTokens"] = Json::array(); rejected["displayChoice"] = "auto";
  captions::select_text(rejected);
  require(rejected["text"] == rejected["localText"] && rejected["disputed"] == true &&
          rejected["tokens"][0]["speaker"] == 1, "rejected cloud wording still supports sentence identity");
  captions::assign_cloud_speakers(c, a, false); captions::align_cloud(history, c);
  require(history[0]["tokens"] == raw0 && !history[0].contains("speakerBasis"), "disable removes stale attribution");

  c = cloud(); captions::assign_cloud_speakers(c, a, true); c["tokens"] = Json::array();
  std::deque<Json> recovered; captions::align_cloud(recovered, c);
  require(recovered.size() == 1 && recovered[0]["text"] == originalText &&
          recovered[0]["tokens"][0]["speaker"] == 1, "missing word timestamps keep full text and sentence identity");
  auto crossing = Json::array({{{"text", "unsplittable"}, {"startMs", 1500}, {"endMs", 2500}, {"speaker", 1}}});
  captions::apply_speaker_spans(crossing, switched["speakerSpans"]);
  require(crossing[0]["speaker"] == 0 && crossing[0]["text"] == "unsplittable", "token crossing a real turn remains intact and unknown");
  auto incomplete = cloud(); incomplete["boundaries"] = Json::array({{{"startMs", 0}, {"endMs", 5000}, {"kind", "semantic"}}});
  captions::assign_cloud_speakers(incomplete, a, true);
  require(incomplete["speakerSpans"].empty(), "invalid boundary cannot extend beyond audio");

  // Bounded synthetic timing measure; not an ASR accuracy or end-to-end CPU claim.
  std::deque<mn_activity> retained;
  for (int i = 0; i < 12000; ++i) {
    mn_activity f{}; f.start_ms = i * 10; f.end_ms = f.start_ms + 10;
    f.probabilities[0] = .9f; f.probabilities[1] = .05f; retained.push_back(f);
  }
  auto recent = cloud(); recent["startMs"] = 116000; recent["endMs"] = 120000;
  for (auto &t : recent["tokens"]) { t["startMs"] = t["startMs"].get<int>() + 116000; t["endMs"] = t["endMs"].get<int>() + 116000; }
  recent["boundaries"][0]["startMs"] = 116000; recent["boundaries"][0]["endMs"] = 120000;
  auto begin = std::chrono::steady_clock::now();
  for (int i = 0; i < 2000; ++i) captions::assign_cloud_speakers(recent, retained, true);
  auto micros = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count() / 2000;
  require(all_speaker(recent, 1), "retention-window lookup preserves recent evidence");
  std::cout << "PASS " << checks << " sentence-speaker behavior checks; mean " << micros
            << " us / 4s sentence, 20 tokens, 120s retained 10ms activity (2000 iterations)\n";
}
