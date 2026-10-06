#include "merge.h"
#include "speakers.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cwctype>
#include <map>
#include <regex>
#include <set>
#include <stdexcept>
#include <windows.h>

namespace captions {
namespace {
std::wstring wide(const std::string &s) {
  if (s.empty())
    return {};
  int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
  if (!n)
    throw std::runtime_error("服务返回无效 UTF-8");
  std::wstring out(n, 0);
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
  return out;
}
bool punctuation(wchar_t c) {
  return std::wstring_view(L" \t\r\n，。！？；：、（）“”‘’.,!?;:'\"()").find(c) !=
         std::wstring_view::npos;
}
std::wstring protected_text(const std::string &s) {
  auto w = wide(s);
  for (auto &c : w)
    c = std::towlower(c);
  static const std::wregex re(
      LR"([0-9]+(?:[.,][0-9]+)*|不|没|無|无|未|非|勿|别|\b(?:not|no|never|without|cannot|can't)\b|[+\-*/%=<>#@\\])");
  std::wstring out;
  for (std::wsregex_iterator i(w.begin(), w.end(), re), end; i != end; ++i) {
    out += i->str();
    out += L'|';
  }
  return out;
}
size_t distance(const std::wstring &a, const std::wstring &b) {
  if (a.size() > 8192 || b.size() > 8192)
    return std::max(a.size(), b.size());
  std::vector<size_t> d(b.size() + 1);
  for (size_t j = 0; j < d.size(); j++)
    d[j] = j;
  for (size_t i = 0; i < a.size(); i++) {
    size_t old = d[0];
    d[0] = i + 1;
    for (size_t j = 1; j < d.size(); j++) {
      auto prev = d[j];
      d[j] = std::min({d[j] + 1, d[j - 1] + 1, old + (a[i] != b[j - 1])});
      old = prev;
    }
  }
  return d.back();
}
void append_text(std::string &out, const std::string &text) {
  if (!out.empty() && !text.empty() && std::isalnum(static_cast<unsigned char>(out.back())) &&
      std::isalnum(static_cast<unsigned char>(text.front())) &&
      static_cast<unsigned char>(out.back()) < 128 &&
      static_cast<unsigned char>(text.front()) < 128)
    out += ' ';
  out += text;
}
} // namespace
std::wstring normalize_text(const std::string &s) {
  std::wstring out;
  for (auto c : wide(s))
    if (!punctuation(c))
      out += c;
  return out;
}
bool safe_format(const std::string &a, const std::string &b) {
  return normalize_text(a) == normalize_text(b) && protected_text(a) == protected_text(b);
}
bool conservative_revision(const std::string &a, const std::string &b) {
  auto x = normalize_text(a), y = normalize_text(b);
  if (x == y)
    return protected_text(a) == protected_text(b);
  if (x.size() < 5 || y.empty() || protected_text(a) != protected_text(b))
    return false;
  if (y.size() * 100 < x.size() * 95 || y.size() * 100 > x.size() * 120)
    return false;
  return distance(x, y) * 100 <= std::max(x.size(), y.size()) * 20;
}
void select_text(Json &j) {
  const auto local = j.value("localText", j.value("text", ""));
  std::vector<Json> parts;
  if (j.contains("cloudParts"))
    for (const auto &p : j["cloudParts"].items())
      parts.push_back(p.value());
  std::sort(parts.begin(), parts.end(), [](const Json &a, const Json &b) {
    return a.value("startMs", 0.) < b.value("startMs", 0.);
  });
  std::string cloud;
  Json tokens = Json::array();
  Json spans = Json::array();
  double begin = 1e30, end = -1;
  for (const auto &p : parts) {
    append_text(cloud, p.value("text", ""));
    for (const auto &t : p.value("tokens", Json::array()))
      tokens.push_back(t);
    for (const auto &s : p.value("speakerSpans", Json::array()))
      spans.push_back(s);
    begin = std::min(begin, p.value("startMs", 0.));
    end = std::max(end, p.value("endMs", 0.));
  }
  j["cloudText"] = cloud;
  j["cloudTokens"] = tokens;
  j["text"] = local;
  j["tokens"] = j.value("localTokens", Json::array());
  j["source"] = "local";
  j["disputed"] = false;
  j.erase("speakerBasis");
  j.erase("displayFinal");
  if (cloud.empty())
    return;
  const double a = j.value("startMs", 0.), b = j.value("endMs", a),
               coverage = std::max(0., std::min(b, end) - std::max(a, begin));
  const bool covered = b <= a || coverage >= .75 * (b - a);
  auto choice = j.value("displayChoice", "auto");
  // A finalized cloud candidate that fully covers a still-growing local
  // hypothesis must not be replaced by the latter's shorter partial text.
  // Keep the raw local final flag unchanged for reconciliation and LLM jobs.
  const bool cloudBeforeLocalFinal = !(j.value("flags", 0) & 1) && begin <= a && end >= b;
  if (j.value("cloudOnly", false) || choice == "cloud" ||
      (choice != "local" && cloudBeforeLocalFinal) ||
      (choice != "local" && (j.value("flags", 0) & 1) && covered &&
       conservative_revision(local, cloud))) {
    j["text"] = cloud;
    j["tokens"] = tokens;
    j["source"] = j.value("cloudOnly", false) ? "cloud-only" : "cloud";
    if (cloudBeforeLocalFinal) j["displayFinal"] = true;
  } else if (choice != "local" && normalize_text(local) != normalize_text(cloud)) {
    j["disputed"] = true;
  }
  // Cloud wording may be rejected or manually kept local. Its timed boundaries
  // can still stabilize local identities; raw localTokens remain untouched.
  if (!spans.empty()) {
    auto display = j["tokens"];
    if (display.empty() && !j.value("text", "").empty())
      display.push_back({{"text", j["text"]}, {"startMs", a}, {"endMs", b}, {"speaker", 0}, {"flags", 0}});
    if (apply_speaker_spans(display, spans)) {
      j["tokens"] = std::move(display);
      j["speakerBasis"] = std::all_of(spans.begin(), spans.end(), [](const Json &s) {
        return s.value("kind", "") == "segment";
      }) ? "cloud-segment" : "cloud-sentence";
    }
  }
}
std::vector<std::string> align_cloud(std::deque<Json> &history, const Json &cloud,
                                     double retainedAfterMs) {
  std::set<std::string> changed;
  auto stream = cloud.at("stream").get<std::string>(), id = cloud.at("id").get<std::string>();
  const double start = cloud.at("startMs"), end = cloud.at("endMs");
  if (!std::isfinite(start) || !std::isfinite(end) || end < start)
    return {};
  const std::string prefix = stream + ":cloud:" + id + ":";
  for (auto &j : history) {
    if (j["stream"] != stream)
      continue;
    if (j.value("cloudOnly", false) && j.value("key", "").starts_with(prefix)) {
      j["superseded"] = true;
      changed.insert(j["key"]);
    } else if (j.contains("cloudParts") && j["cloudParts"].erase(id))
      changed.insert(j["key"]);
  }
  const auto source = cloud.value("text", "");
  auto input = cloud.value("tokens", Json::array());
  Json words = Json::array();
  size_t at = 0;
  double previousEnd = start;
  for (auto w : input) {
    auto text = w.value("text", "");
    if (text.empty())
      continue;
    auto pos = source.find(text, at);
    if (pos == std::string::npos)
      continue;
    if (pos > at) {
      auto gap = source.substr(at, pos - at);
      if (normalize_text(gap).empty())
        w["text"] = gap + text;
      else
        words.push_back({{"text", gap},
                         {"startMs", previousEnd},
                         {"endMs", std::max(previousEnd, w.value("startMs", previousEnd))},
                         {"speaker", 0},
                         {"flags", 0}});
    }
    at = pos + text.size();
    previousEnd = w.value("endMs", previousEnd);
    words.push_back(std::move(w));
  }
  if (at < source.size()) {
    auto tail = source.substr(at);
    if (!words.empty() && normalize_text(tail).empty())
      words.back()["text"] = words.back()["text"].get<std::string>() + tail;
    else
      words.push_back({{"text", tail},
                       {"startMs", previousEnd},
                       {"endMs", std::max(previousEnd, end)},
                       {"speaker", 0},
                       {"flags", 0}});
  }
  // Missing timestamp text is retained above; assign synthetic gap/tail pieces
  // using the same sentence evidence instead of introducing unknown bubbles.
  apply_speaker_spans(words, cloud.value("speakerSpans", Json::array()));
  std::map<std::string, Json> groups;
  size_t orphan = 0;
  std::string lastTarget;
  for (auto w : words) {
    auto text = w.value("text", "");
    double a = w.value("startMs", start), b = w.value("endMs", end);
    if (text.empty() || !std::isfinite(a) || !std::isfinite(b) || b < a || b <= retainedAfterMs)
      continue;
    const double mid = (a + b) / 2;
    Json *best = nullptr;
    double score = -1;
    const auto word = normalize_text(text);
    for (auto &j : history) {
      if (j["stream"] != stream || j.value("cloudOnly", false))
        continue;
      double l = j.value("startMs", 0.), r = j.value("endMs", 0.);
      // Most history is far from this word. Avoid allocating normalized copies
      // of unrelated paragraphs on every late speaker/ASR reconciliation.
      if (a > r + 1000 || b < l - 1000)
        continue;
      double overlap = std::max(0., std::min(b, r) - std::max(a, l));
      auto local = normalize_text(j.value("localText", j.value("text", "")));
      bool anchored = !word.empty() && local.find(word) != std::wstring::npos;
      if (overlap <= 0 && (mid < l - 80 || mid > r + 80) &&
          !(anchored && a <= r + 1000 && b >= l - 1000))
        continue;
      double rank = overlap + (anchored ? 100 : 0);
      if (rank > score) {
        score = rank;
        best = &j;
      }
    }
    std::string target;
    if (best)
      target = best->at("key");
    else {
      if (lastTarget.empty() || !lastTarget.starts_with(prefix))
        ++orphan;
      target = prefix + std::to_string(orphan);
    }
    auto &g = groups[target];
    if (g.is_null())
      g = {{"text", ""},
           {"tokens", Json::array()},
           {"startMs", a},
           {"endMs", b},
           {"cloudOnly", best == nullptr}};
    g["text"] = g["text"].get<std::string>() + text;
    w["text"] = text;
    g["tokens"].push_back(w);
    g["endMs"] = std::max(g["endMs"].get<double>(), b);
    lastTarget = target;
  }

  for (auto &[key, g] : groups) {
    size_t boundaryIndex = 0;
    for (const auto &s : cloud.value("boundaries", Json::array())) {
      if (s.value("endMs", 0.) > g["startMs"].get<double>() &&
          s.value("startMs", 0.) < g["endMs"].get<double>()) {
        auto boundary = s;
        boundary["id"] = id + ":" + std::to_string(boundaryIndex);
        g["sentences"].push_back(std::move(boundary));
      }
      ++boundaryIndex;
    }
    for (const auto &s : cloud.value("speakerSpans", Json::array()))
      if (s.value("endMs", 0.) > g["startMs"].get<double>() &&
          s.value("startMs", 0.) < g["endMs"].get<double>())
        g["speakerSpans"].push_back(s);
    auto it = std::find_if(history.begin(), history.end(),
                           [&](const Json &j) { return j["key"] == key; });
    if (it == history.end()) {
      history.push_back({{"key", key},
                         {"stream", stream},
                         {"device", cloud.value("device", "")},
                         {"startMs", g["startMs"]},
                         {"endMs", g["endMs"]},
                         {"localText", ""},
                         {"localTokens", Json::array()},
                         {"tokens", Json::array()},
                         {"flags", 1},
                         {"revision", 0},
                         {"cloudOnly", true}});
      it = std::prev(history.end());
    }
    (*it)["superseded"] = false;
    if (it->value("cloudOnly", false)) {
      (*it)["startMs"] = g["startMs"];
      (*it)["endMs"] = g["endMs"];
    }
    (*it)["cloudParts"][id] = g;
    changed.insert(key);
  }
  for (auto &j : history)
    if (changed.contains(j.value("key", "")))
      select_text(j);
  return {changed.begin(), changed.end()};
}
namespace {
// Replacement can span several ASR tokens (e.g. "KD", " plus", " ma").
// Reuse their combined audio interval without inventing exact word timings.
// Conflicting identities become unknown; the untouched raw tokens stay intact.
void replace_tokens(Json &item, const std::string &text, size_t pos, size_t length,
                    const std::string &replacement) {
  struct Span { Json token; size_t a, b; };
  std::vector<Span> spans; size_t at = 0, first = size_t(-1), last = size_t(-1);
  for (const auto &token : item.value("tokens", Json::array())) {
    auto word = token.value("text", ""); if (word.empty()) continue;
    auto start = text.find(word, at); if (start == std::string::npos) continue;
    at = start + word.size();
    if (start < pos + length && at > pos) {
      if (first == size_t(-1)) first = spans.size();
      last = spans.size();
    }
    spans.push_back({token, start, at});
  }
  if (first == size_t(-1)) return;
  auto revised = Json::array();
  auto slice = [&](const Span &s, size_t a, size_t b) {
    if (b <= a) return; auto token = s.token; token["text"] = text.substr(a, b - a); revised.push_back(std::move(token));
  };
  for (size_t i = 0; i < first; ++i) revised.push_back(spans[i].token);
  slice(spans[first], spans[first].a, std::min(pos, spans[first].b));
  if (!replacement.empty()) {
    auto token = spans[first].token; token["text"] = replacement;
    int speaker = token.value("speaker", 0), flags = token.value("flags", 0);
    bool timed = true; double start = 1e30, end = -1;
    for (size_t i = first; i <= last; ++i) {
      const auto &t = spans[i].token;
      if (speaker != t.value("speaker", 0)) speaker = 0;
      flags |= t.value("flags", 0);
      if (!t.contains("startMs") || !t.contains("endMs")) timed = false;
      else { start = std::min(start, t.at("startMs").get<double>()); end = std::max(end, t.at("endMs").get<double>()); }
    }
    token["speaker"] = speaker; token["flags"] = flags;
    if (timed) { token["startMs"] = start; token["endMs"] = end; }
    else { token.erase("startMs"); token.erase("endMs"); }
    revised.push_back(std::move(token));
  }
  slice(spans[last], std::max(pos + length, spans[last].a), spans[last].b);
  for (size_t i = last + 1; i < spans.size(); ++i) revised.push_back(spans[i].token);
  item["tokens"] = std::move(revised);
}
}
bool apply_llm(Json &j, const Json &answer, const std::string &mode, const std::string &glossary) {
  const auto base = j.value("text", "");
  if (base.empty())
    return false;
  std::string output = base;
  Json suggestions = Json::array();
  if (answer.contains("formatted_text") && answer["formatted_text"].is_string()) {
    auto formatted = answer["formatted_text"].get<std::string>();
    if (formatted.size() <= base.size() * 3 + 128 && safe_format(base, formatted))
      output = formatted;
  }
  if (answer.contains("edits") && answer["edits"].is_array() && answer["edits"].size() <= 16) {
    for (const auto &e : answer["edits"]) {
      if (!e.is_object() || !e.contains("before") || !e["before"].is_string() ||
          !e.contains("after") || !e["after"].is_string())
        continue;
      if (e.contains("evidence") && !e["evidence"].is_string())
        continue;
      auto before = e["before"].get<std::string>(), after = e["after"].get<std::string>(),
           evidence = e.value("evidence", "uncertain");
      auto pos = output.find(before);
      const bool contextual = mode == "context";
      if (before.empty() || (!contextual && after.empty()) ||
          before.size() > (contextual ? 16384u : 512u) || after.size() > (contextual ? 16384u : 512u) ||
          pos == std::string::npos || output.find(before, pos + before.size()) != std::string::npos)
        continue;
      std::string candidate = output;
      candidate.replace(pos, before.size(), after);
      bool supported =
          (evidence == "cloud" && j.value("cloudText", "").find(after) != std::string::npos) ||
          (evidence == "glossary" && glossary.find(after) != std::string::npos);
      bool accepted = contextual ? evidence != "uncertain" && !candidate.empty() && candidate.size() <= 65536
                                 : mode == "merge" && supported && conservative_revision(base, candidate);
      suggestions.push_back(
          {{"before", before}, {"after", after}, {"evidence", evidence}, {"applied", accepted}});
      if (auto reason = e.find("reason"); reason != e.end() && reason->is_string() && reason->get_ref<const std::string &>().size() <= 4096)
        suggestions.back()["reason"] = *reason;
      if (accepted) {
        replace_tokens(j, output, pos, before.size(), after);
        output = std::move(candidate);
      }
    }
  }
  j["llmSuggestions"] = suggestions;
  j["llmChecked"] = true;
  j["llmMode"] = mode;
  if (output != base) {
    j["beforeLlm"] = base;
    j["text"] = output;
    j["source"] = "llm";
  }
  return output != base || !suggestions.empty();
}
} // namespace captions
