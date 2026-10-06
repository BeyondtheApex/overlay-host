#pragma once
#include <deque>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>
namespace captions {
using Json = nlohmann::json;
std::wstring normalize_text(const std::string &text);
bool safe_format(const std::string &before, const std::string &after);
bool conservative_revision(const std::string &before, const std::string &after);
void select_text(Json &item);
// Maps one finalized cloud result across existing local utterances, preserving
// each local source and emitting separate rows for words missed by local ASR.
std::vector<std::string> align_cloud(std::deque<Json> &history, const Json &cloud,
                                     double retainedAfterMs = -1);
bool apply_llm(Json &item, const Json &answer, const std::string &mode,
               const std::string &glossary);
} // namespace captions
