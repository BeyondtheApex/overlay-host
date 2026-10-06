#include "speakers.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace captions {
namespace {
// Hysteresis policy, not calibrated identity accuracy. Brief flips do not create
// turns; sustained acoustic evidence can override a cloud sentence boundary.
constexpr double turnMs = 800, bridgeMs = 160, overlapMs = 160;
struct Frame {
  double a, b;
  std::array<double, 8> p;
  int strong = 0;
  bool overlap = false;
};
struct Vote { int speaker = 0, flags = 0; double coverage = 0; };
Vote vote(const std::vector<Frame> &frames, double a, double b, bool speechOnly) {
  double weight = 0, covered = 0;
  std::array<double, 8> sum{};
  for (const auto &f : frames) {
    double dt = std::max(0., std::min(b, f.b) - std::max(a, f.a));
    covered += dt;
    if (speechOnly && *std::max_element(f.p.begin(), f.p.end()) < .5)
      continue;
    weight += dt;
    for (int k = 0; k < 8; ++k) sum[k] += dt * f.p[k];
  }
  Vote v;
  v.coverage = b > a ? covered / (b - a) : 0;
  if (weight <= 0) return v;
  auto best = std::max_element(sum.begin(), sum.end());
  double second = 0;
  for (auto it = sum.begin(); it != sum.end(); ++it)
    if (it != best) second = std::max(second, *it);
  v.flags = second / weight >= .5 ? 4 : 0;
  if (*best / weight >= (speechOnly ? .55 : .5) && second / weight < .5 &&
      (*best - second) / weight >= .15)
    v.speaker = int(best - sum.begin()) + 1;
  return v;
}
std::vector<Frame> frames_for(const std::deque<mn_activity> &activity, double a, double b) {
  std::vector<Frame> frames;
  auto it = std::lower_bound(activity.begin(), activity.end(), a,
                             [](const mn_activity &f, double t) { return f.end_ms <= t; });
  for (; it != activity.end() && it->start_ms < b; ++it) {
    Frame f{std::max(a, double(it->start_ms)), std::min(b, double(it->end_ms)), {}};
    if (f.b <= f.a) continue;
    for (int k = 0; k < 8; ++k)
      f.p[k] = std::isfinite(it->probabilities[k]) ? std::clamp(double(it->probabilities[k]), 0., 1.) : 0.;
    auto best = std::max_element(f.p.begin(), f.p.end());
    double second = 0;
    for (auto p = f.p.begin(); p != f.p.end(); ++p)
      if (p != best) second = std::max(second, *p);
    f.overlap = second >= .5;
    if (*best >= .7 && second < .5 && *best - second >= .25)
      f.strong = int(best - f.p.begin()) + 1;
    frames.push_back(f);
  }
  return frames;
}
Json sentence_spans(const std::vector<Frame> &frames, double a, double b, const std::string &kind) {
  Json spans = Json::array();
  // Cloud often finishes before local diarization. Never extrapolate an early
  // prefix's identity over unheard/unanalysed audio; a later reconcile retries.
  if (frames.empty() || frames.front().a > a + 80 || frames.back().b < b - 80 ||
      vote(frames, a, b, true).coverage < .8)
    return spans;
  struct Run { double a, b, evidence; int speaker; };
  std::vector<Run> runs, overlaps;
  for (const auto &f : frames) {
    if (f.strong) {
      if (!runs.empty() && runs.back().speaker == f.strong && f.a - runs.back().b <= bridgeMs) {
        runs.back().b = f.b;
        runs.back().evidence += f.b - f.a;
      } else runs.push_back({f.a, f.b, f.b - f.a, f.strong});
    }
    if (f.overlap) {
      if (!overlaps.empty() && f.a <= overlaps.back().b + 1)
        overlaps.back().b = f.b;
      else overlaps.push_back({f.a, f.b, 0, 0});
    }
  }
  std::erase_if(runs, [](const Run &r) { return r.evidence < turnMs; });
  std::erase_if(overlaps, [](const Run &r) { return r.b - r.a < overlapMs; });
  std::vector<double> cuts{a, b};
  for (size_t i = 1; i < runs.size(); ++i)
    if (runs[i - 1].speaker != runs[i].speaker)
      cuts.push_back((runs[i - 1].b + runs[i].a) / 2);
  for (const auto &r : overlaps) { cuts.push_back(r.a); cuts.push_back(r.b); }
  // An actual gap in activity must not inherit a neighbouring identity.
  for (size_t i = 1; i < frames.size(); ++i)
    if (frames[i].a - frames[i - 1].b > bridgeMs) {
      cuts.push_back(frames[i - 1].b); cuts.push_back(frames[i].a);
    }
  std::sort(cuts.begin(), cuts.end());
  cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
  for (size_t i = 1; i < cuts.size(); ++i) {
    auto v = vote(frames, cuts[i - 1], cuts[i], true);
    if (v.coverage < .8) v.speaker = 0;
    const double middle = (cuts[i - 1] + cuts[i]) / 2;
    for (const auto &r : overlaps)
      if (middle >= r.a && middle < r.b) { v.speaker = 0; v.flags |= 4; }
    if (!spans.empty() && spans.back()["speaker"] == v.speaker && spans.back()["flags"] == v.flags)
      spans.back()["endMs"] = cuts[i];
    else spans.push_back({{"startMs", cuts[i - 1]}, {"endMs", cuts[i]},
                           {"speaker", v.speaker}, {"flags", v.flags}, {"kind", kind}});
  }
  return spans;
}
} // namespace

bool apply_speaker_spans(Json &tokens, const Json &spans) {
  bool applied = false;
  for (auto &t : tokens) {
    if (!t.contains("startMs") || !t.contains("endMs")) continue;
    double a = t.value("startMs", 0.), b = t.value("endMs", a), covered = 0;
    if (!std::isfinite(a) || !std::isfinite(b) || b < a) continue;
    int speaker = -1, flags = 0;
    bool conflict = false;
    for (const auto &s : spans) {
      double l = s.value("startMs", 0.), r = s.value("endMs", l);
      double dt = b > a ? std::max(0., std::min(b, r) - std::max(a, l)) : (a >= l && a < r ? 1. : 0.);
      if (dt <= 0) continue;
      covered += dt;
      int id = s.value("speaker", 0);
      if (speaker >= 0 && speaker != id) conflict = true;
      speaker = id;
      flags |= s.value("flags", 0);
    }
    // Partial boundary coverage must not relabel a long local token/utterance.
    if (covered <= 0 || (b > a && covered < .8 * (b - a))) continue;
    t["speaker"] = conflict ? 0 : speaker;
    t["flags"] = (t.value("flags", 0) & ~4) | flags;
    applied = true;
  }
  return applied;
}

void assign_cloud_speakers(Json &cloud, const std::deque<mn_activity> &activity, bool sentences) {
  const double a = cloud.value("startMs", 0.), b = cloud.value("endMs", a);
  auto frames = frames_for(activity, a, b);
  // Preserve the previous word-level fallback when no usable boundary exists.
  for (auto &t : cloud["tokens"]) {
    auto v = vote(frames, t.value("startMs", 0.), t.value("endMs", 0.), false);
    t["speaker"] = v.speaker;
    t["flags"] = (t.value("flags", 0) & ~4) | v.flags;
  }
  cloud["speakerSpans"] = Json::array();
  if (!sentences) return;
  auto boundaries = cloud.value("boundaries", Json::array());
  std::sort(boundaries.begin(), boundaries.end(), [](const Json &x, const Json &y) {
    return x.value("startMs", 0.) < y.value("startMs", 0.);
  });
  double last = a;
  for (const auto &s : boundaries) {
    double l = s.value("startMs", a), r = s.value("endMs", b);
    auto kind = s.value("kind", "");
    if (!std::isfinite(l) || !std::isfinite(r) || l < last || r <= l || r > b ||
        (kind != "semantic" && kind != "vad" && kind != "segment")) continue;
    auto spans = sentence_spans(frames_for(activity, l, r), l, r, kind);
    for (auto &span : spans) cloud["speakerSpans"].push_back(std::move(span));
    last = r;
  }
  apply_speaker_spans(cloud["tokens"], cloud["speakerSpans"]);
}
} // namespace captions
