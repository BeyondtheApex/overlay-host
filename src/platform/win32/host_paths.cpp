#include <overlay/host_paths.h>

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <vector>
#include <stdexcept>

namespace overlay::platform {
bool resolve_host_paths(HostPaths& paths, std::string* error) {
    try {
        std::vector<wchar_t> buffer(32768);
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (!length || length == buffer.size()) throw std::runtime_error("cannot resolve executable path");
        paths.executable = std::filesystem::path(std::wstring(buffer.data(), length)).parent_path();
        int count = 0;
        LPWSTR* args = CommandLineToArgvW(GetCommandLineW(), &count);
        if (!args) throw std::runtime_error("cannot read command line");
        std::vector<std::wstring> arguments(args + 1, args + count);
        LocalFree(args);
        bool portable = false;
        std::filesystem::path explicit_root;
        for (size_t i = 0; i < arguments.size(); ++i) {
            const auto& arg = arguments[i];
            const auto option = [&](const std::wstring& name) -> std::wstring {
                if (arg.starts_with(name + L"=")) return arg.substr(name.size() + 1);
                if (i + 1 >= arguments.size() || arguments[i + 1].starts_with(L"--"))
                    throw std::runtime_error("missing startup option value");
                return arguments[++i];
            };
            if (arg == L"--portable") portable = true;
            else if (arg == L"--data-dir" || arg.starts_with(L"--data-dir=")) {
                explicit_root = option(L"--data-dir");
                if (explicit_root.empty() || !explicit_root.is_absolute())
                    throw std::runtime_error("--data-dir requires an absolute directory");
            } else if (arg == L"--profile" || arg.starts_with(L"--profile=")) {
                const auto id = option(L"--profile");
                if (id.empty() || id.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789-") != std::wstring::npos)
                    throw std::runtime_error("invalid --profile id");
                paths.profile.clear();
                for (const wchar_t character : id) paths.profile.push_back(static_cast<char>(character));
            }
        }
        if (portable && !explicit_root.empty()) throw std::runtime_error("--portable conflicts with --data-dir");
        if (!explicit_root.empty()) paths.data = explicit_root;
        else if (portable) paths.data = paths.executable / "data";
        else {
            PWSTR user_data = nullptr;
            if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &user_data)))
                throw std::runtime_error("cannot resolve local application data directory");
            paths.data = std::filesystem::path(user_data) / "OverlayHost";
            CoTaskMemFree(user_data);
        }
        paths.data = std::filesystem::weakly_canonical(paths.data);
        return true;
    } catch (const std::exception& exception) {
        if (error) *error = exception.what();
        return false;
    }
}
} // namespace overlay::platform
