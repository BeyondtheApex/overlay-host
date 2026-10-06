#include "rows.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <set>

namespace captions {
namespace {
struct Piece {
  const Json *source;
  std::string text, sentence, key;
  Json tokens = Json::array();
  double a = 0, b = 0;
  bool whole = false;
};
void append(std::string &text, const std::string &part) {
  const auto asciiWord = [](unsigned char c) { return (c >= 'a' && c <= 'z') ||
    (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
  if (!text.empty() && !part.empty() && asciiWord(text.back()) && asciiWord(part.front())) text += ' ';
  text += part;
}
std::vector<Piece> split(const Json &source) {
  std::map<std::string, Json> boundaries;
  if (source.contains("cloudParts"))
    for (const auto &part : source["cloudParts"])
      for (const auto &s : part.value("sentences", Json::array()))
        if (s.value("kind", "") == "semantic" || s.value("kind", "") == "vad")
          boundaries[s.at("id").get<std::string>()] = s;
  const auto text = source.value("text", ""), rawKey = source.at("key").get<std::string>();
  const double start = source.value("startMs", 0.), end = source.value("endMs", start);
  auto sentence = [&](double a, double b) {
    std::string id;
    double best = 0;
    for (const auto &[key, s] : boundaries) {
      double l = s.value("startMs", 0.), r = s.value("endMs", l);
      double overlap = b > a ? std::max(0., std::min(b, r) - std::max(a, l)) : (a >= l && a < r ? 1 : 0);
      if (overlap > best && overlap >= .8 * std::max(1., b - a)) { best = overlap; id = key; }
    }
    return id;
  };
  std::vector<Piece> out;
  auto emit = [&](const std::string &t, Json tokens, double a, double b) {
    if (t.empty()) return;
    auto id = sentence(a, b);
    if (!out.empty() && out.back().sentence == id) {
      out.back().text += t;
      out.back().a = std::min(out.back().a, a); out.back().b = std::max(out.back().b, b);
      for (auto &token : tokens) out.back().tokens.push_back(std::move(token));
    } else out.push_back({&source, t, id, {}, std::move(tokens), a, b});
  };
  size_t at = 0;
  double previous = start;
  for (const auto &token : source.value("tokens", Json::array())) {
    if (!token.contains("startMs") || !token.contains("endMs")) continue;
    const auto word = token.value("text", "");
    if (word.empty()) continue;
    const auto pos = text.find(word, at);
    if (pos == std::string::npos) continue;
    const double a = token.value("startMs", previous), b = token.value("endMs", a);
    if (!std::isfinite(a) || !std::isfinite(b) || b < a) continue;
    if (pos > at) {
      auto gap = text.substr(at, pos - at);
      if (!out.empty() && normalize_text(gap).empty()) out.back().text += gap;
      else emit(gap, Json::array(), previous, std::max(previous, a));
    }
    emit(word, Json::array({token}), a, b);
    at = pos + word.size(); previous = b;
  }
  if (at < text.size()) {
    auto tail = text.substr(at);
    if (!out.empty() && normalize_text(tail).empty()) out.back().text += tail;
    else emit(tail, Json::array(), previous, std::max(previous, end));
  }
  for (size_t i = 0; i < out.size(); ++i) {
    auto &p = out[i]; p.whole = out.size() == 1;
    p.key = p.sentence.empty() ? (p.whole ? rawKey : rawKey + ":part:" + std::to_string(i))
      : source.at("stream").get<std::string>() + ":sentence:" + p.sentence;
  }
  return out;
}
Json member(const Json &source) {
  Json result;
  for (auto key : {"key", "stream", "device", "text", "localText", "cloudText", "source", "cloudOnly",
                   "displayChoice", "disputed", "llmSuggestions", "llmChecked", "llmMode", "beforeLlm"})
    if (source.contains(key)) result[key] = source[key];
  return result;
}
} // namespace

std::vector<Json> transcript_rows(const std::deque<Json> &history, const Json &merges) {
  std::vector<Piece> pieces;
  for (const auto &source : history) {
    if (source.value("superseded", false)) continue;
    auto parts = split(source);
    for (auto &p : parts) pieces.push_back(std::move(p));
  }
  std::stable_sort(pieces.begin(), pieces.end(), [](const Piece &a, const Piece &b) { return a.a < b.a; });
  std::vector<size_t> parent(pieces.size()); std::iota(parent.begin(), parent.end(), 0);
  auto root = [&](size_t i) { while (parent[i] != i) { parent[i] = parent[parent[i]]; i = parent[i]; } return i; };
  auto unite = [&](size_t a, size_t b) { a = root(a); b = root(b); parent[std::max(a, b)] = std::min(a, b); };
  std::map<std::string, size_t> sentenceRoots;
  std::map<std::string, std::vector<size_t>> bySource;
  std::map<std::string, std::vector<size_t>> byCloud;
  for (size_t i = 0; i < pieces.size(); ++i) {
    const auto &p = pieces[i];
    bySource[p.source->at("key").get<std::string>()].push_back(i);
    if (!merges.empty() && p.source->contains("cloudParts"))
      for (const auto &part : p.source->at("cloudParts").items()) byCloud[part.key()].push_back(i);
    if (!p.sentence.empty()) {
      auto [it, added] = sentenceRoots.emplace(p.key, i);
      if (!added) unite(it->second, i);
    }
  }
  std::vector<std::set<std::string>> joinIds(pieces.size());
  for (const auto &merge : merges) {
    size_t first = pieces.size();
    for (const auto &ref : merge.at("parts")) {
      const bool cloudRef = ref.contains("cloudIds") && !ref.at("cloudIds").empty();
      std::set<size_t> candidates;
      if (cloudRef) {
        // Cloud-first recovery sources can shrink, split or be superseded when
        // local results arrive. Keep user joins attached to the cloud event's
        // audio interval, not to that temporary recovery row's identity.
        for (const auto &id : ref.at("cloudIds")) {
          auto found = byCloud.find(id.get<std::string>());
          if (found != byCloud.end()) candidates.insert(found->second.begin(), found->second.end());
        }
      } else {
        auto found = bySource.find(ref.at("key").get<std::string>());
        if (found != bySource.end()) candidates.insert(found->second.begin(), found->second.end());
      }
      for (auto i : candidates) {
        const auto &p = pieces[i];
        if (p.source->at("stream") != merge.at("stream")) continue;
        double overlap = std::max(0., std::min(p.b, ref.value("endMs", p.b)) - std::max(p.a, ref.value("startMs", p.a)));
        if ((cloudRef || !ref.value("whole", false)) && overlap < .5 * std::max(1., p.b - p.a)) continue;
        if (first == pieces.size()) first = i; else unite(first, i);
        joinIds[i].insert(merge.at("id").get<std::string>());
      }
    }
  }
  std::map<size_t, Json> groups;
  std::map<size_t, std::set<std::string>> seenMembers, groupJoins;
  for (size_t i = 0; i < pieces.size(); ++i) {
    auto r = root(i); auto &row = groups[r]; const auto &p = pieces[i]; const auto &source = *p.source;
    if (row.is_null()) row = {{"key", pieces[r].key}, {"stream", source.at("stream")},
      {"device", source.value("device", "")}, {"startMs", p.a}, {"endMs", p.b}, {"flags", 1},
      {"text", ""}, {"tokens", Json::array()}, {"members", Json::array()}, {"fragments", Json::array()},
      {"source", source.value("source", "local")}, {"disputed", false}, {"llmChecked", false},
      {"rowMerge", ""}, {"mergeIds", Json::array()}, {"nextKey", ""}, {"lastSource", ""}};
    std::string text = row["text"];
    if (row["lastSource"] == source["key"]) text += p.text; else append(text, p.text);
    row["text"] = std::move(text); row["lastSource"] = source["key"];
    for (const auto &token : p.tokens) row["tokens"].push_back(token);
    row["startMs"] = std::min(row["startMs"].get<double>(), p.a);
    row["endMs"] = std::max(row["endMs"].get<double>(), p.b);
    const int flags = source.value("flags", 0) | (source.value("displayFinal", false) ? 1 : 0);
    row["flags"] = (row["flags"].get<int>() | (flags & ~1)) & ((flags & 1) ? ~0 : ~1);
    if (source.value("source", "local") != row.value("source", "local")) row["source"] = "mixed";
    row["disputed"] = row["disputed"].get<bool>() || source.value("disputed", false);
    row["llmChecked"] = row["llmChecked"].get<bool>() || source.value("llmChecked", false);
    if (source.value("source", "") == "llm" && source.value("llmMode", "") == "context") row["llmContextual"] = true;
    if (source.contains("speakerBasis")) row["speakerBasis"] = source["speakerBasis"];
    if (!p.sentence.empty()) row["rowMerge"] = "cloud";
    Json fragment = {{"key", source.at("key")}, {"startMs", p.a}, {"endMs", p.b}, {"whole", p.whole}};
    if (source.value("cloudOnly", false) && source.contains("cloudParts")) {
      fragment["cloudIds"] = Json::array();
      for (const auto &part : source.at("cloudParts").items()) fragment["cloudIds"].push_back(part.key());
    }
    row["fragments"].push_back(std::move(fragment));
    if (seenMembers[r].insert(source.at("key").get<std::string>()).second) row["members"].push_back(member(source));
    groupJoins[r].insert(joinIds[i].begin(), joinIds[i].end());
  }
  std::vector<Json> rows;
  for (auto &[r, row] : groups) {
    row.erase("lastSource");
    for (const auto &id : groupJoins[r]) row["mergeIds"].push_back(id);
    if (!groupJoins[r].empty()) row["rowMerge"] = "manual";
    // Preserve the existing single-source API fields, and expose all sources
    // separately for a grouped row's version picker and JSON exports.
    for (const auto &m : row["members"]) {
      for (auto key : {"localText", "cloudText"}) {
        auto text = row.value(key, ""); append(text, m.value(key, "")); row[key] = std::move(text);
      }
    }
    rows.push_back(std::move(row));
  }
  std::map<std::string, std::string> next;
  std::stable_sort(rows.begin(), rows.end(), [](const Json &a, const Json &b) {
    if (a.value("startMs", 0.) != b.value("startMs", 0.)) return a.value("startMs", 0.) < b.value("startMs", 0.);
    return a.at("key").get_ref<const std::string &>() < b.at("key").get_ref<const std::string &>();
  });
  for (auto it = rows.rbegin(); it != rows.rend(); ++it) {
    auto stream = it->at("stream").get<std::string>();
    (*it)["nextKey"] = next[stream]; next[stream] = it->at("key").get<std::string>();
  }
  return rows;
}

Json row_merge(const Json &first, const Json &next, const std::string &id) {
  if (first.at("stream") != next.at("stream") || first.at("key") == next.at("key") ||
      first.value("nextKey", "") != next.at("key").get<std::string>())
    throw std::runtime_error("只能合并到本通道紧接着的下一句，请等待字幕刷新");
  Json parts = first.at("fragments");
  for (const auto &part : next.at("fragments")) parts.push_back(part);
  return {{"id", id}, {"stream", first.at("stream")}, {"parts", std::move(parts)}};
}
std::set<std::string> affected_sources(const std::deque<Json> &history,
                                      const std::vector<Json> &previous, uint64_t after) {
  // Rebuild only components touched by a source revision. The graph is for
  // invalidation, not presentation: shared sources never collapse sentences.
  std::map<std::string, size_t> indices;
  std::vector<size_t> parent;
  std::vector<bool> dirty;
  auto index = [&](const std::string &key) {
    auto [it, added] = indices.emplace(key, indices.size());
    if (added) { parent.push_back(it->second); dirty.push_back(false); }
    return it->second;
  };
  auto root = [&](size_t i) { while (parent[i] != i) { parent[i] = parent[parent[i]]; i = parent[i]; } return i; };
  auto unite = [&](size_t a, size_t b) { a = root(a); b = root(b); if (a != b) { parent[b] = a; dirty[a] = dirty[a] || dirty[b]; } };
  std::set<std::string> current;
  for (const auto &source : history) {
    auto key = source.at("key").get<std::string>(); current.insert(key);
    auto i = index(key); dirty[i] = source.value("change", uint64_t(0)) > after;
  }
  for (const auto &row : previous) {
    size_t first = size_t(-1);
    for (const auto &m : row.at("members")) {
      auto key = m.at("key").get<std::string>(); auto i = index(key);
      if (!current.contains(key)) dirty[root(i)] = true;
      if (first == size_t(-1)) first = i; else unite(first, i);
    }
  }
  std::map<std::string, size_t> sentence;
  for (const auto &source : history) {
    if (source.value("superseded", false) || !source.contains("cloudParts")) continue;
    auto i = index(source.at("key").get<std::string>());
    for (const auto &part : source["cloudParts"])
      for (const auto &s : part.value("sentences", Json::array())) {
        const auto key = source.at("stream").get<std::string>() + ":" + s.at("id").get<std::string>();
        auto [it, added] = sentence.emplace(key, i);
        if (!added) unite(it->second, i);
      }
  }
  std::set<std::string> result;
  for (const auto &[key, i] : indices) if (dirty[root(i)]) result.insert(key);
  return result;
}
std::vector<Json> update_rows(std::vector<Json> &rows, const std::deque<Json> &history,
                              const Json &merges, uint64_t after, uint64_t revision, bool full) {
  std::vector<Json> deltas;
  auto affected = full ? std::set<std::string>{} : captions::affected_sources(history, rows, after);
  if (full) for (const auto &source : history) affected.insert(source.at("key").get<std::string>());
  std::deque<Json> sources;
  for (const auto &source : history) if (affected.contains(source.at("key").get<std::string>())) sources.push_back(source);
  auto next = captions::transcript_rows(sources, merges);
  std::map<std::string, const Json *> old;
  for (const auto &row : rows) old[row.at("key").get<std::string>()] = &row;
  std::set<std::string> changed;
  for (auto &row : next) {
    auto it = old.find(row.at("key").get<std::string>());
    row["change"] = it == old.end() ? revision : it->second->at("change").get<uint64_t>();
    if (it != old.end()) row["nextKey"] = it->second->value("nextKey", "");
    if (it == old.end() || row != *it->second) {
      row["change"] = revision; changed.insert(row.at("key").get<std::string>());
    }
    if (it != old.end()) old.erase(it);
  }
  for (auto &row : rows) {
    const auto key = row.at("key").get<std::string>();
    if (!old.contains(key)) continue;
    const bool invalid = full || std::any_of(row.at("members").begin(), row.at("members").end(),
      [&](const Json &member) { return affected.contains(member.at("key").get<std::string>()); });
    if (invalid) deltas.push_back({{"key", key}, {"change", revision}, {"removed", true}});
    else next.push_back(std::move(row));
  }
  std::stable_sort(next.begin(), next.end(), [](const Json &a, const Json &b) {
    if (a.value("startMs", 0.) != b.value("startMs", 0.)) return a.value("startMs", 0.) < b.value("startMs", 0.);
    return a.at("key").get_ref<const std::string &>() < b.at("key").get_ref<const std::string &>();
  });
  std::map<std::string, std::string> following;
  for (auto it = next.rbegin(); it != next.rend(); ++it) {
    auto stream = it->at("stream").get<std::string>(), key = it->at("key").get<std::string>();
    if (it->value("nextKey", "") != following[stream]) { (*it)["nextKey"] = following[stream]; changed.insert(key); }
    following[stream] = key;
  }
  for (auto &row : next) if (changed.contains(row.at("key").get<std::string>())) {
    row["change"] = revision; deltas.push_back(row);
  }
  rows = std::move(next);
  return deltas;
}
} // namespace captions
