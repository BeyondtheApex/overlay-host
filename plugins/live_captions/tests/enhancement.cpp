#include "../native/enhancement.h"
#include "../native/merge.h"
#include "../native/session.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>
using captions::Json;
void speaker_tests();
void row_tests();
void check(bool yes, const char *message) {
  if (!yes)
    throw std::runtime_error(message);
}
Json local(std::string key, double a, double b, std::string text) {
  return {{"key", key},
          {"stream", "s"},
          {"device", "test"},
          {"startMs", a},
          {"endMs", b},
          {"flags", 1},
          {"text", text},
          {"localText", text},
          {"localTokens", Json::array()},
          {"tokens", Json::array()}};
}
void core() {
  check(captions::safe_format("我们明天发布", "我们，明天发布。"), "punctuation accepted");
  check(!captions::safe_format("我们不发布", "我们发布"), "negation protected");
  check(!captions::safe_format("C++ 1.2", "C 12"), "technical punctuation protected");
  check(!captions::conservative_revision("项目明天投入100万元", "项目明天投入200万元"),
        "numbers protected");
  check(!captions::conservative_revision("这次我们明确不发布新产品", "这次我们明确发布新产品"),
        "negation revision protected");
  std::deque<Json> h{local("a", 0, 1200, "我们明天发布"), local("b", 1400, 2300, "先测试一下")};
  Json c = {{"id", "c"},
            {"stream", "s"},
            {"device", "test"},
            {"startMs", 0},
            {"endMs", 2300},
            {"text", "我们明天发布，先测试一下。"},
            {"tokens",
             Json::array(
                 {{{"text", "我们明天发布"}, {"startMs", 0}, {"endMs", 1200}, {"speaker", 1}},
                  {{"text", "先测试一下"}, {"startMs", 1400}, {"endMs", 2300}, {"speaker", 2}}})}};
  captions::align_cloud(h, c);
  check(h.size() == 2, "different sentence boundaries don't duplicate rows");
  check(h[0]["text"] == "我们明天发布", "first text intact");
  check(h[1]["text"] == "，先测试一下。", "punctuation survives mapping");
  check(h[0]["tokens"][0]["speaker"] == 1 && h[1]["tokens"][0]["speaker"] == 2,
        "speakers survive mapping");
  std::deque<Json> delayed{local("delayed", 1200, 2300, "我们明天发布先测试一下")};
  captions::align_cloud(delayed, c);
  check(delayed.size() == 1, "timing jitter must not duplicate text already in local hypothesis");
  std::deque<Json> retained;
  captions::align_cloud(retained, c, 1200);
  check(retained.size() == 1 && retained.front()["text"] == "，先测试一下。",
        "evicted cloud words must not reappear in history");
  auto incoherent = c;
  incoherent["id"] = "incomplete-tokens";
  incoherent["text"] = "foobar真的完整";
  incoherent["tokens"] = Json::array({{{"text", "foo"}, {"startMs", 0}, {"endMs", 200}},
                                      {{"text", "wrong"}, {"startMs", 200}, {"endMs", 300}},
                                      {{"text", "bar"}, {"startMs", 300}, {"endMs", 500}}});
  std::deque<Json> full;
  captions::align_cloud(full, incoherent);
  std::string combined;
  for (auto &j : full)
    if (!j.value("superseded", false))
      combined += j["text"].get<std::string>();
  check(combined == "foobar真的完整",
        "word timing mismatch preserves full cloud text without fabricated tokens");
  auto other = c;
  other["id"] = "other";
  other["stream"] = "other";
  captions::align_cloud(h, other);
  check(h.size() > 2 && h[0]["text"] == "我们明天发布", "channels independent");
  std::deque<Json> missing;
  captions::align_cloud(missing, c);
  check(missing.size() == 1 && missing[0]["cloudOnly"] == true, "recover cloud-only speech");
  missing.push_back(local("late", 0, 2300, "我们明天发布先测试一下"));
  captions::align_cloud(missing, c);
  check(missing[0]["superseded"] == true, "late local result supersedes duplicate recovery row");
  check(missing[1]["cloudText"] == "我们明天发布，先测试一下。", "late merge retains cloud words");
  auto j = local("llm", 0, 2500, "亲自水平虽然这边会比较高但是");
  j["cloudText"] = "薪资水平虽然这边会比较高但是";
  captions::apply_llm(
      j,
      {{"formatted_text", "亲自水平虽然这边会比较高，但是。"},
       {"edits", Json::array({{{"before", "亲自"}, {"after", "薪资"}, {"evidence", "cloud"}}})}},
      "merge", "");
  check(j["source"] == "llm" && j["text"].get<std::string>().starts_with("薪资"),
        "grounded correction accepted");
  auto unsafe = local("bad", 0, 1000, "我们不发布100个版本");
  unsafe["cloudText"] = "我们发布200个版本";
  captions::apply_llm(
      unsafe,
      {{"formatted_text", "我们发布200个版本"},
       {"edits",
        Json::array({{{"before", "不发布100"}, {"after", "发布200"}, {"evidence", "cloud"}}})}},
      "merge", "");
  check(unsafe["text"] == "我们不发布100个版本", "unsafe LLM output rejected");
  auto term = local("term", 0, 1000, "KD plus ma");
  term["cloudText"] = "凯蒂普拉斯玛";
  term["tokens"] = Json::array({{{"text", "KD"}, {"startMs", 0}, {"endMs", 200}, {"speaker", 1}},
                                 {{"text", " plus"}, {"startMs", 200}, {"endMs", 500}, {"speaker", 1}},
                                 {{"text", " ma"}, {"startMs", 500}, {"endMs", 1000}, {"speaker", 1}}});
  term["localTokens"] = term["tokens"];
  const auto originalTerm = term;
  const Json inferred = {{"formatted_text", "KD plus ma"}, {"edits", Json::array({
    {{"before", "KD plus ma"}, {"after", "KDE Plasma"}, {"evidence", "context"},
     {"reason", "前文讨论 KWin、Wayland 和 Linux 桌面发布，发音与产品名称一致"}}})}};
  captions::apply_llm(term, inferred, "context", "");
  check(term["text"] == "KDE Plasma" && term["beforeLlm"] == originalTerm["text"] &&
        term["llmMode"] == "context" && term["llmSuggestions"][0]["applied"] == true,
        "context may replace an entirely wrong short term absent from both ASR candidates and glossary");
  check(term["tokens"].size() == 1 && term["tokens"][0]["speaker"] == 1 &&
        term["tokens"][0]["endMs"] == 1000 && term["localTokens"] == originalTerm["tokens"] &&
        term["llmSuggestions"][0].contains("reason"), "multi-token correction retains timing, identity, originals and explanation");
  for (auto mode : {"merge", "format"}) {
    auto strict = originalTerm; captions::apply_llm(strict, inferred, mode, "");
    check(strict["text"] == originalTerm["text"], "existing modes do not silently become contextual");
  }
  auto mixedTerm = originalTerm; mixedTerm["tokens"][1]["speaker"] = 2;
  captions::apply_llm(mixedTerm, inferred, "context", "");
  check(mixedTerm["tokens"][0]["speaker"] == 0, "cross-identity inferred replacement does not invent a speaker");
  auto doubtful = inferred; doubtful["edits"][0]["evidence"] = "uncertain";
  auto unchanged = originalTerm; captions::apply_llm(unchanged, doubtful, "context", "");
  check(unchanged["text"] == originalTerm["text"], "model-declared uncertain suggestion is not automatically applied");
  auto ambiguous = local("repeat", 0, 1000, "KD plus ma KD plus ma");
  captions::apply_llm(ambiguous, {{"edits", inferred["edits"]}}, "context", "");
  check(ambiguous["text"] == "KD plus ma KD plus ma", "ambiguous edit anchors cannot silently change the wrong occurrence");
  auto formatRewrite = originalTerm; captions::apply_llm(formatRewrite, {{"formatted_text", "KDE Plasma"}}, "context", "");
  check(formatRewrite["text"] == originalTerm["text"], "word changes must be traceable edits rather than hidden in formatting");
  auto symbols = local("symbols", 0, 1000, "我们讨论C加加和第六版");
  captions::apply_llm(symbols, {{"edits", Json::array({{{"before", "C加加"}, {"after", "C++"}, {"evidence", "context"}},
    {{"before", "第六版"}, {"after", "第6版"}, {"evidence", "context"}}})}}, "context", "");
  check(symbols["text"] == "我们讨论C++和第6版", "contextual correction is not blocked by conservative technical-symbol or numeric guards");
  check(captions::correction_prompt("context").find("NO edit-distance percentage limit") != std::string::npos &&
        captions::correction_prompt("context").find("Only propose corrections directly supported") == std::string::npos &&
        captions::correction_prompt("format").find("FORMAT ONLY") != std::string::npos, "mode-specific prompts do not retain candidate-only restrictions");
  auto path = std::filesystem::temp_directory_path() /
              ("captions-config-test-" + std::to_string(GetCurrentProcessId()));
  std::filesystem::create_directories(path);
  {
    Session session(path, path / "data");
    auto initial = session.snapshot();
    check(initial["items"].empty() && initial["status"]["speakerNames"].is_object(), "fresh native session serves an empty presentation without malformed collections");
    check(initial["config"]["fontSize"] == 16 && initial["config"]["compact"] == true, "compact native defaults");
    check(initial["config"]["llm"]["mode"] == "context", "new configurations default to requested contextual correction");
    session.configure({{"llm", {{"mode", "context"}}}});
    auto config = session.configure({{"cloudAsr", {{"apiKey", "unit-test-secret"}}}});
    check(config["cloudAsr"]["apiKey"] == "" && config["cloudAsr"]["apiKeySet"] == true,
          "keys redacted");
    check(config["llm"]["contextTurns"] == 12 && config["llm"]["contextChars"] == 6000 && config["llm"]["contextSeconds"] == 120,
          "bounded context defaults migrate with configuration");
    bool invalidContext = false;
    try { session.configure({{"llm", {{"contextTurns", 65}}}}); } catch (...) { invalidContext = true; }
    check(invalidContext && session.config()["llm"]["contextTurns"] == 12, "invalid context does not corrupt existing configuration");
    check(config["cloudAsr"]["sentenceSpeakers"] == true && config["cloudAsr"]["semanticPunctuation"] == true,
          "legacy configuration gets sentence defaults");
    session.configure({{"cloudAsr", {{"sentenceSpeakers", false}, {"semanticPunctuation", false}}}});
    std::ifstream f(path / "data/config.json");
    std::string saved((std::istreambuf_iterator<char>(f)), {});
    check(saved.find("unit-test-secret") == std::string::npos, "DPAPI at rest");
    f.close();
    session.configure({{"cloudAsr", {{"apiKey", ""}}}});
    check(session.config()["cloudAsr"]["apiKeySet"] == true, "blank preserves key");
  }
  {
    Session session(path, path / "data");
    check(session.config()["cloudAsr"]["apiKeySet"] == true, "encrypted key reload");
    check(session.config()["llm"]["mode"] == "context", "contextual mode persists across reload");
    check(session.config()["cloudAsr"]["sentenceSpeakers"] == false &&
          session.config()["cloudAsr"]["semanticPunctuation"] == false, "sentence switches persist independently");
    session.configure({{"cloudAsr", {{"clearKey", true}}}});
    check(session.config()["cloudAsr"]["apiKeySet"] == false, "explicit key removal");
  }
  std::filesystem::remove_all(path);
  std::cout << "PASS merge, alignment, fallback, guarded LLM, encrypted config\n";
}
void network(const std::string &base) {
  auto config = Json{{"cloudAsr", captions::service_defaults(true)},
                     {"llm", captions::service_defaults(false)},
                     {"hotwords", ""}};
  config["cloudAsr"].update({{"enabled", true},
                             {"endpoint", "ws://" + base + "/ws"},
                             {"model", "test"},
                             {"apiKey", "test-key"},
                             {"timeoutMs", 3000}});
  config["llm"].update({{"enabled", true},
                        {"endpoint", "http://" + base + "/llm"},
                        {"model", "test"},
                        {"apiKey", "test-key"},
                        {"timeoutMs", 3000}});
  captions::Enhancements e(config);
  auto origin = uint64_t(1000000000);
  auto *stream = e.add_stream("s", "mock device", origin);
  std::vector<float> block(4800, .1f);
  for (uint64_t i = 0; i < 22; i++)
    captions::CloudStream::observe(stream, block.data(), uint32_t(block.size()), 48000,
                                   i * block.size(), origin);
  auto item = local("request", 0, 2000, "我们明天发布");
  item["basis"] = 1;
  e.request_llm(item, Json::array());
  e.finish();
  int cloud = 0, llm = 0;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  while (std::chrono::steady_clock::now() < deadline) {
    for (auto &r : e.drain()) {
      if (r["type"] == "cloud") {
        ++cloud;
        check(!r["tokens"].empty(), "streaming timestamps returned");
        check(r["boundaries"].size() == 1 && r["boundaries"][0]["kind"] == "semantic" &&
              r["boundaries"][0]["startMs"] == r["startMs"] && r["boundaries"][0]["endMs"] == r["endMs"],
              "final streaming sentence preserves its interval");
      }
      if (r["type"] == "llm") {
        ++llm;
        check(r["basis"] == 1, "LLM basis retained");
      }
    }
    if (e.idle())
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  check(cloud > 0 && llm == 1, "both network services completed");
  {
    auto contextualConfig = config; contextualConfig["cloudAsr"]["enabled"] = false;
    contextualConfig["llm"].update({{"mode", "context"}, {"model", "context-test"}});
    captions::Enhancements contextual(contextualConfig);
    auto target = local("context-request", 2000, 3000, "KD plus ma");
    target["cloudText"] = "凯蒂普拉斯玛"; target["basis"] = 73;
    auto prior = local("context-prior", 0, 1000, "讨论 KWin、Wayland、Xorg 的 Linux 桌面发布");
    auto context = captions::correction_context({prior}, target, contextualConfig["llm"]);
    contextual.request_llm(target, context);
    bool received = false; const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < until) {
      for (auto &r : contextual.drain()) if (r["type"] == "llm") {
        check(r["basis"] == 73 && r["baseText"] == "KD plus ma", "contextual reply remains tied to original request version");
        captions::apply_llm(target, r["result"], "context", "");
        check(target["text"] == "KDE Plasma", "contextual HTTP result applies without a correct candidate");
        received = true;
      }
      if (contextual.idle()) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(received, "contextual request, prompt, history and result complete through loopback HTTP");
  }
  {
    auto vadConfig = config;
    vadConfig["cloudAsr"].update({{"model", "test-vad"}, {"semanticPunctuation", false}});
    vadConfig["llm"]["enabled"] = false;
    captions::Enhancements vad(vadConfig);
    auto *s = vad.add_stream("vad", "vad mock", origin);
    for (uint64_t i = 0; i < 12; i++)
      captions::CloudStream::observe(s, block.data(), uint32_t(block.size()), 48000, i * block.size(), origin);
    vad.finish();
    bool found = false;
    auto until = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    while (std::chrono::steady_clock::now() < until) {
      for (auto &r : vad.drain())
        if (r["type"] == "cloud") {
          found = true;
          check(r["boundaries"][0]["kind"] == "vad", "VAD final is not falsely labelled semantic");
        }
      if (vad.idle()) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(found, "disabling semantic request retains realtime compatibility");
  }
  config["cloudAsr"].update({{"protocol", "transcriptions"},
                             {"endpoint", "http://" + base + "/asr"},
                             {"chunkSeconds", 3}});
  config["llm"]["enabled"] = false;
  for (const auto *model : {"test", "test-no-segments", "test-no-smoothing"}) {
    config["cloudAsr"]["model"] = model;
    config["cloudAsr"]["sentenceSpeakers"] = std::string(model) != "test-no-smoothing";
    captions::Enhancements upload(config);
    auto *s = upload.add_stream("http", "http mock", origin);
    for (uint64_t i = 0; i < 10; i++)
      captions::CloudStream::observe(s, block.data(), uint32_t(block.size()), 48000,
                                     i * block.size(), origin);
    upload.finish();
    int found = 0;
    auto until = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    while (std::chrono::steady_clock::now() < until) {
      for (auto &r : upload.drain())
        if (r["type"] == "cloud") {
          ++found;
          check(r["text"] == "我们明天发布。", "upload boundary handling retains text");
          if (std::string(model) == "test-no-segments")
            check(r["boundaries"].empty(), "HTTP without segments has no fabricated sentence");
          else
            check(r["boundaries"].size() == 1 && r["boundaries"][0]["kind"] == "segment" &&
                  r["boundaries"][0]["endMs"] == 800, "HTTP timed segment is not the full upload block");
        }
      if (upload.idle())
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(found == 1, "HTTP ASR tail flushed");
  }
  {
    captions::Network net;
    bool failed = false;
    try {
      net.post("http://" + base + "/fail", "", "application/json", "{}", 1000);
    } catch (...) {
      failed = true;
    }
    check(failed, "HTTP errors surfaced");
  }
  {
    auto net = std::make_shared<captions::Network>();
    std::thread pending([&] {
      try {
        net->post("http://" + base + "/slow", "", "application/json", "{}", 5000);
      } catch (...) {
      }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    auto start = std::chrono::steady_clock::now();
    net->cancel();
    pending.join();
    check(std::chrono::steady_clock::now() - start < std::chrono::seconds(2),
          "cancel releases blocked request");
  }
  std::cout
      << "PASS real HTTP/WebSocket transport, 48k resampling, tail flush, auth, errors, cancel\n";
}
int main(int argc, char **argv) {
  try {
    core();
    speaker_tests();
    row_tests();
    if (argc > 1)
      network(argv[1]);
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL " << e.what() << '\n';
    return 1;
  }
}
