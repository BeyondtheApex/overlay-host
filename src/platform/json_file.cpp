#include <overlay/json_file.h>

#include <nlohmann/json.hpp>
#include <fstream>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace overlay {
namespace {
void replace_file(const std::filesystem::path& source, const std::filesystem::path& target) {
#if defined(_WIN32)
    if (!MoveFileExW(source.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "replace file");
#else
    std::filesystem::rename(source, target);
#endif
}
void write_file(const std::filesystem::path& path, const std::string& text) {
    if (std::filesystem::is_symlink(path)) throw std::runtime_error("temporary file must not be a symlink");
#if defined(_WIN32)
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "open temporary file");
    DWORD written = 0;
    const bool ok = text.size() <= MAXDWORD &&
        WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
        written == text.size() && FlushFileBuffers(file);
    const DWORD failure = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    if (!ok) throw std::system_error(static_cast<int>(failure), std::system_category(), "flush temporary file");
#else
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << text;
    output.flush();
    if (!output) throw std::runtime_error("flush temporary file failed");
    output.close();
    if (!output) throw std::runtime_error("close temporary file failed");
#endif
}
} // namespace

bool read_json_file(const std::filesystem::path& path, nlohmann::json& value, std::string* error) {
    try {
        if (!std::filesystem::exists(path)) { value = nullptr; return true; }
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("cannot open file");
        auto loaded = nlohmann::json::parse(input);
        if (!loaded.is_object()) throw std::runtime_error("expected a JSON object");
        value = std::move(loaded);
        return true;
    } catch (const std::exception& exception) {
        if (error) *error = path.string() + ": " + exception.what();
        return false;
    }
}

bool write_json_file(const std::filesystem::path& path, const nlohmann::json& value, std::string* error) {
    auto temporary = path; temporary += ".tmp";
    auto backup = path; backup += ".bak";
    auto backup_temporary = backup; backup_temporary += ".tmp";
    try {
        if (path.empty()) throw std::runtime_error("storage path is not configured");
        if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
        if (std::filesystem::is_symlink(path) || std::filesystem::is_symlink(backup_temporary))
            throw std::runtime_error("store file must not be a symlink");
        write_file(temporary, value.dump(2));
        if (std::filesystem::exists(path)) {
            std::filesystem::copy_file(path, backup_temporary, std::filesystem::copy_options::overwrite_existing);
            replace_file(backup_temporary, backup);
        }
        replace_file(temporary, path);
        return true;
    } catch (const std::exception& exception) {
        // Never remove directories (including failure-injection targets) or
        // follow symlinks while cleaning up a failed write.
        for (const auto& file : {temporary, backup_temporary}) {
            std::error_code ignored;
            if (!std::filesystem::is_symlink(file, ignored) && std::filesystem::is_regular_file(file, ignored))
                std::filesystem::remove(file, ignored);
        }
        if (error) *error = path.string() + ": " + exception.what();
        return false;
    }
}
} // namespace overlay
