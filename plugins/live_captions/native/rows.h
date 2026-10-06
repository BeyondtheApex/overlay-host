#pragma once
#include "merge.h"
#include <set>

namespace captions {
// Projects durable source utterances into sentence/manual display rows. Raw
// hypotheses remain independent so late ASR/LLM revisions cannot undo a join.
std::vector<Json> transcript_rows(const std::deque<Json> &history, const Json &merges);
Json row_merge(const Json &first, const Json &next, const std::string &id);
std::set<std::string> affected_sources(const std::deque<Json> &history,
                                      const std::vector<Json> &previous, uint64_t after);
std::vector<Json> update_rows(std::vector<Json> &rows, const std::deque<Json> &history,
                              const Json &merges, uint64_t after, uint64_t revision, bool full);
} // namespace captions
