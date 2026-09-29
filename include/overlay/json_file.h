#pragma once

#include <filesystem>
#include <string>
#include <nlohmann/json_fwd.hpp>

namespace overlay {

// Missing files return a null value. Malformed/unreadable files are errors,
// never an instruction to replace existing user data with defaults.
bool read_json_file(const std::filesystem::path& path, nlohmann::json& value, std::string* error);
// Single-writer store primitive. Commit by same-directory replacement, retaining
// the previous committed file as .bak. Schema validation belongs to each store.
bool write_json_file(const std::filesystem::path& path, const nlohmann::json& value, std::string* error);

} // namespace overlay
