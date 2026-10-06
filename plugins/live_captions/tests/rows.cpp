#include "../native/rows.h"
#include "../native/enhancement.h"
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <filesystem>
#include <fstream>
using captions::Json;
namespace {
int checks = 0;
void expect(bool condition, const char *label) {
  if (!condition) throw std::runtime_error(label);
  ++checks;
}
Json utterance(std::string key, double a, double b, std::string text) {
  Json tokens = Json::array({{{"text", text}, {"startMs", a}, {"endMs", b}, {"speaker", 1}, {"flags", 0}}});
  return {{"key", key}, {"stream", "s"}, {"device", "test"}, {"text", text}, {"localText", text},
          {"tokens", tokens}, {"localTokens", tokens}, {"startMs", a}, {"endMs", b}, {"flags", 1}, {"source", "local"}};
}
Json cloud() {
  return {{"id", "cloud"}, {"stream", "s"}, {"device", "test"}, {"startMs", 0}, {"endMs", 2000},
          {"text", "我们今天讨论模型。下一句。"},
          {"tokens", Json::array({{{"text", "我们今天"}, {"startMs", 0}, {"endMs", 500}, {"speaker", 1}},
                                 {{"text", "讨论模型。"}, {"startMs", 500}, {"endMs", 1000}, {"speaker", 1}},
                                 {{"text", "下一句。"}, {"startMs", 1000}, {"endMs", 2000}, {"speaker", 2}}})},
          {"boundaries", Json::array({{{"startMs", 0}, {"endMs", 1000}, {"kind", "semantic"}},
                                      {{"startMs", 1000}, {"endMs", 2000}, {"kind", "semantic"}}})}};
}
}
void row_tests() {
  const Json none = Json::array();
  // Exercise the reverse completion order, including user actions before local ASR catches up.
  {
    auto remote = cloud();
    std::deque<Json> early;
    captions::align_cloud(early, remote);
    auto displayed = captions::transcript_rows(early, none);
    expect(displayed.size() == 2 && displayed[0]["text"] == "我们今天讨论模型。",
           "cloud-first final sentences display before local results exist");
    auto partialHistory = early;
    auto partial = utterance("partial", 0, 500, "我们"); partial["flags"] = 0;
    partialHistory.push_back(partial); captions::align_cloud(partialHistory, remote);
    auto partialRows = captions::transcript_rows(partialHistory, none);
    expect(partialRows.size() == 2 && partialRows[0]["text"] == "我们今天讨论模型。",
           "late shorter local partial never erases already finalized cloud words");
    expect((partialRows[0]["flags"].get<int>() & 1) != 0 && partialHistory.back()["flags"] == 0,
           "cloud final remains visible with partial display disabled while local state stays partial");
    expect(partialHistory.front()["startMs"] == 500,
           "cloud recovery interval shrinks when earlier words move to a local source");
    auto joins = Json::array({captions::row_merge(displayed[0], displayed[1], "early-join")});
    auto partialJoin = captions::transcript_rows(partialHistory, joins);
    expect(partialJoin.size() == 1 && partialJoin[0]["text"] == remote["text"],
           "cloud-first join survives recovery splitting around a late partial");
    auto evolving = utterance("partial", 0, 1000, "我们今天讨论"); evolving["flags"] = 0;
    partialHistory.back() = evolving; captions::align_cloud(partialHistory, remote);
    partialJoin = captions::transcript_rows(partialHistory, joins);
    expect(partialJoin.size() == 1 && partialJoin[0]["text"] == remote["text"],
           "growing local partial keeps complete finalized cloud text and join");
    auto duplicate = partialHistory; captions::align_cloud(partialHistory, remote);
    expect(partialHistory == duplicate, "repeated identical cloud final is idempotent after partial alignment");
    auto keepLocal = partialHistory.back(); keepLocal["displayChoice"] = "local";
    captions::select_text(keepLocal);
    expect(keepLocal["text"] == evolving["localText"] && !keepLocal.contains("displayFinal"),
           "explicit local choice still overrides cloud-first partial preference");
    for (auto &s : early) s["change"] = 1;
    std::vector<Json> cachedEarly;
    captions::update_rows(cachedEarly, early, joins, 0, 1, true);
    early.push_back(utterance("late-a", 0, 500, "我们今天"));
    early.push_back(utterance("late-b", 500, 1000, "讨论模型。"));
    early.push_back(utterance("late-c", 1000, 2000, "下一句。"));
    captions::align_cloud(early, remote);
    auto joinedEarly = captions::transcript_rows(early, joins);
    expect(joinedEarly.size() == 1 && joinedEarly[0]["text"] == remote["text"] &&
             joinedEarly[0]["rowMerge"] == "manual",
           "manual join made on cloud-first rows survives late local source replacement");
    for (auto &s : early) s["change"] = 2;
    captions::update_rows(cachedEarly, early, joins, 1, 2, false);
    for (auto &s : cachedEarly) s.erase("change");
    expect(cachedEarly == joinedEarly, "cloud-first replacement incrementally updates one merged row without duplicates");
    expect(captions::transcript_rows(early, none).size() == 2, "undo after cloud-first replacement restores semantic sentences");
    auto crossChannel = early;
    for (auto &s : crossChannel) if (!s.value("superseded", false)) s["stream"] = "different";
    expect(captions::transcript_rows(crossChannel, joins).size() == 2,
           "cloud-origin manual joins cannot attach to another device with the same event ID");
  }
  std::deque<Json> h{utterance("a", 0, 500, "我们今天"), utterance("b", 500, 1000, "讨论模型。"),
                     utterance("c", 1000, 2000, "下一句。")};
  auto before = h; auto c = cloud(); captions::align_cloud(h, c);
  auto rows = captions::transcript_rows(h, none);
  expect(rows.size() == 2 && rows[0]["text"] == "我们今天讨论模型。", "cloud sentence combines original local rows");
  expect(rows[0]["members"].size() == 2 && rows[1]["text"] == "下一句。", "cloud sentences keep distinct rows and source provenance");
  expect(h[0]["localTokens"] == before[0]["localTokens"], "row projection never overwrites raw tokens");
  auto merges = Json::array({captions::row_merge(rows[0], rows[1], "m1")});
  auto joined = captions::transcript_rows(h, merges);
  const auto initialRows = rows, mergedRows = joined;
  expect(joined.size() == 1 && joined[0]["text"] == c["text"] && joined[0]["rowMerge"] == "manual", "manual join preserves all text");
  expect(joined[0]["tokens"].back()["speaker"] == 2 && joined[0]["members"].size() == 3,
         "manual row join does not overwrite different speaker identities");
  h[1]["text"] = "讨论新模型。"; h[1]["tokens"][0]["text"] = "讨论新模型。";
  auto late = captions::transcript_rows(h, merges);
  const auto revisedRows = late;
  expect(late.size() == 1 && late[0]["text"] == "我们今天讨论新模型。下一句。", "late revision updates inside manually joined row");
  expect(captions::transcript_rows(h, none).size() == 2, "undo restores automatic sentence rows");
  auto other = utterance("other", 700, 800, "other channel"); other["stream"] = "other"; h.push_back(other);
  rows = captions::transcript_rows(h, none);
  expect(rows.size() == 3 && rows[0]["nextKey"] == rows[2]["key"], "next sentence stays in the same device channel");
  bool rejected = false; try { captions::row_merge(rows[0], rows[1], "bad"); } catch (...) { rejected = true; }
  expect(rejected, "cross-device accidental merge rejected");

  // One local row bridges multiple cloud sentences: never union those sentences
  // transitively just because they share one underlying local utterance.
  auto whole = utterance("whole", 0, 2000, "我们今天讨论模型。下一句。");
  whole["tokens"] = c["tokens"]; whole["localTokens"] = c["tokens"];
  std::deque<Json> bridging{whole}; captions::align_cloud(bridging, c);
  auto split = captions::transcript_rows(bridging, none);
  expect(split.size() == 2 && split[0]["text"] == "我们今天讨论模型。" && split[1]["text"] == "下一句。",
         "one local row splits at cloud sentence boundaries without losing punctuation");
  expect(split[0]["members"][0]["key"] == "whole" && split[1]["members"][0]["key"] == "whole",
         "split display rows retain original source identity");
  auto twoMerged = Json::array({captions::row_merge(split[0], split[1], "same-source")});
  expect(captions::transcript_rows(bridging, twoMerged)[0]["text"] == whole["text"], "manual join of split source exactly restores full text");
  auto textOnly = utterance("missing", 0, 1000, "原文不能因为时间戳不完整而丢失。");
  textOnly["tokens"] = Json::array({{{"text", "mismatch"}, {"startMs", 0}, {"endMs", 200}}});
  expect(captions::transcript_rows({textOnly}, none)[0]["text"] == textOnly["text"], "mismatched word timestamps never discard full source text");
  textOnly["tokens"] = Json::array({{{"text", "原文"}, {"speaker", 2}}});
  expect(captions::transcript_rows({textOnly}, none)[0]["text"] == textOnly["text"], "untimed tokens do not invent sentence boundaries");
  auto recovered = utterance("obsolete", 0, 500, "duplicate"); recovered["superseded"] = true;
  expect(captions::transcript_rows({recovered}, merges).empty(), "superseded cloud recovery never reappears through manual links");
  expect(captions::transcript_rows({h[2]}, merges)[0]["text"] == "下一句。", "evicted merge members cannot be resurrected");
  auto pending = h[2]; pending["flags"] = 0;
  std::deque<Json> unfinished{h[0], h[1], pending};
  expect((captions::transcript_rows(unfinished, merges)[0]["flags"].get<int>() & 1) == 0, "joined row remains partial until every source is final");

  std::deque<Json> context;
  for (int i = 0; i < 30; ++i) context.push_back(utterance(std::to_string(i), i * 1000, i * 1000 + 900, "前文" + std::to_string(i)));
  auto target = utterance("target", 20000, 21000, "当前文字");
  auto options = captions::service_defaults(false);
  context[19]["flags"] = 0; context[18]["superseded"] = true;
  context[17]["source"] = "llm"; context[17]["text"] = "先前AI猜测"; context[17]["beforeLlm"] = "先前原文";
  auto picked = captions::correction_context(context, target, options);
  expect(picked.size() == 12 && picked.back()["text"] == "先前原文", "context uses twelve previous finalized turns without feeding LLM guesses back");
  expect(picked.front()["startMs"] < picked.back()["startMs"] && picked.back()["endMs"] < target["startMs"],
         "context is chronological and never pulls future speech for a late correction");
  options["contextSeconds"] = 10;
  picked = captions::correction_context(context, target, options);
  expect(picked.size() == 8 && picked.front()["startMs"] == 10000, "time window bounds the supplied past context");
  options["contextTurns"] = 0;
  expect(captions::correction_context(context, target, options).empty(), "zero turns disables prior context");
  options["contextTurns"] = 12; options["contextChars"] = 5;
  picked = captions::correction_context({utterance("u", 19000, 19500, "甲乙丙丁中文🎤test")}, target, options);
  expect(picked.size() == 1 && picked[0]["text"] == "🎤test" && picked[0]["truncated"] == true,
         "context budget preserves complete Unicode code points and recent suffix");

  std::deque<Json> large;
  for (int i = 0; i < 2000; ++i) large.push_back(utterance(std::to_string(i), i * 1000, i * 1000 + 900, "用于检查两千行历史的投影开销。"));
  auto started = std::chrono::steady_clock::now();
  for (int i = 0; i < 10; ++i) rows = captions::transcript_rows(large, none);
  double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() / 10;
  expect(rows.size() == 2000, "large history projection preserves every row");
  for (auto &row : large) row["change"] = 1;
  std::vector<Json> cached;
  auto delta = captions::update_rows(cached, large, none, 0, 1, true);
  expect(delta.size() == 2000, "initial presentation snapshot contains all rows");
  auto oldFirst = cached.front();
  large.back()["text"] = "最后一行更新后仍完整显示。"; large.back()["change"] = 2;
  delta = captions::update_rows(cached, large, none, 1, 2, false);
  expect(delta.size() == 1 && cached.front() == oldFirst && cached.back()["text"] == large.back()["text"],
         "a late revision recomputes only affected rows and emits one delta");
  auto compare = [&](std::vector<Json> a, std::vector<Json> b) {
    for (auto &row : a) row.erase("change"); for (auto &row : b) row.erase("change"); return a == b;
  };
  expect(compare(cached, captions::transcript_rows(large, none)), "incremental projection equals full reconstruction");
  large.pop_front();
  delta = captions::update_rows(cached, large, none, 2, 3, false);
  expect(delta.size() == 1 && delta[0].value("removed", false) && cached.size() == 1999, "retention removes exactly the expired display row");
  for (auto &row : h) row["change"] = 1;
  cached.clear(); captions::update_rows(cached, h, merges, 0, 1, true);
  h[1]["text"] = "新的迟到修订。"; h[1]["change"] = 2;
  delta = captions::update_rows(cached, h, merges, 1, 2, false);
  expect(compare(cached, captions::transcript_rows(h, merges)), "manual merged components update coherently with an interleaved device");
  expect(delta.size() == 1 && delta[0]["rowMerge"] == "manual", "unrelated device does not get redrawn by sentence revision");
  auto contextual = utterance("ctx", 0, 1000, "KD plus ma");
  contextual["cloudText"] = "凯蒂普拉斯玛";
  captions::apply_llm(contextual, {{"edits", Json::array({{{"before", "KD plus ma"}, {"after", "KDE Plasma"},
    {"evidence", "context"}, {"reason", "根据 Linux 桌面上下文和发音"}}})}}, "context", "");
  auto contextRows = captions::transcript_rows({contextual}, none);
  expect(contextRows[0]["text"] == "KDE Plasma" && contextRows[0]["llmContextual"] == true &&
         contextRows[0]["members"][0]["beforeLlm"] == "KD plus ma" && contextRows[0]["members"][0]["llmMode"] == "context",
         "contextual projection preserves correction provenance and pre-LLM text");
  auto contextNext = utterance("ctx-next", 1000, 2000, "发布了。");
  auto beforeJoin = captions::transcript_rows({contextual, contextNext}, none);
  auto contextJoin = Json::array({captions::row_merge(beforeJoin[0], beforeJoin[1], "context-join")});
  auto contextMerged = captions::transcript_rows({contextual, contextNext}, contextJoin);
  expect(contextMerged.size() == 1 && contextMerged[0]["text"] == "KDE Plasma发布了。" && contextMerged[0]["llmContextual"] == true,
         "contextual correction remains intact in manual mixed-source row");
  auto fixtures = Json{{"initial", initialRows}, {"merged", mergedRows}, {"revised", revisedRows}, {"contextual", contextRows}};
  auto fixturePath = std::filesystem::path(__FILE__).parent_path().parent_path() / "results/rows-fixtures.json";
  std::ofstream(fixturePath) << fixtures.dump(2);

  cached.clear(); captions::update_rows(cached, large, none, 0, 10, true);
  auto incrementStart = std::chrono::steady_clock::now();
  for (int i = 11; i < 111; ++i) {
    large.back()["text"] = "新的实时字幕 " + std::to_string(i); large.back()["change"] = i;
    captions::update_rows(cached, large, none, i - 1, i, false);
  }
  double incrementalMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - incrementStart).count() / 100;
  std::cout << "PASS " << checks << " row/context behavior checks; 2000-row full projection mean " << ms << " ms (cached until next source revision)\n";
  std::cout << "MEASURE 1999-row incremental update mean " << incrementalMs << " ms (100 last-row revisions)\n";
}
