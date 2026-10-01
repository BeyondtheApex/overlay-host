#include <overlay/plugin_resources.h>
#include <include/cef_parser.h>
#include <include/cef_scheme.h>
#include <include/cef_browser.h>
#include <include/cef_frame.h>
#include <include/wrapper/cef_stream_resource_handler.h>
#include <algorithm>
#include <mutex>
#include <set>
#include <unordered_map>

namespace overlay {
namespace {
std::mutex network_mutex;
std::unordered_map<std::string, std::set<std::string>> network_domains;
class PluginResources final : public CefSchemeHandlerFactory {
public:
    explicit PluginResources(std::filesystem::path root) : root_(std::filesystem::weakly_canonical(root)) {}
    CefRefPtr<CefResourceHandler> Create(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
        const CefString&, CefRefPtr<CefRequest> request) override {
        CefURLParts parts;
        if (!CefParseURL(request->GetURL(), parts)) return nullptr;
        const auto raw_path = CefString(&parts.path).ToString();
        if (raw_path.starts_with("/_network/")) {
            const auto owner = CefString(&parts.host).ToString();
            const auto start = std::string("/_network/").size();
            const auto end = raw_path.find('/', start);
            if (!browser || !frame || end == std::string::npos) return nullptr;
            CefURLParts frame_url;
            if (!CefParseURL(frame->GetURL(), frame_url) || CefString(&frame_url.scheme) != "ovl-plugin" ||
                CefString(&frame_url.host) != owner) return nullptr;
            const auto domain = raw_path.substr(start, end - start);
            { std::lock_guard lock(network_mutex);
              if (!network_domains[owner].contains(domain)) return nullptr; }
            const auto query = CefString(&parts.query).ToString();
            return create_plugin_network_request("https://" + domain + raw_path.substr(end) +
                (query.empty() ? "" : "?" + query), browser->GetHost()->GetRequestContext());
        }
        auto path = CefURIDecode(CefString(&parts.path), false, static_cast<cef_uri_unescape_rule_t>(UU_PATH_SEPARATORS | UU_SPACES | UU_URL_SPECIAL_CHARS_EXCEPT_PATH_SEPARATORS)).ToString();
        if (path.empty() || path.front() != '/' || path.find('\\') != std::string::npos ||
            path.find(':') != std::string::npos || path.find('\0') != std::string::npos) return nullptr;
        std::error_code ec;
        const auto file = std::filesystem::weakly_canonical(root_ / std::filesystem::u8path(path.substr(1)), ec);
        const auto relative = file.lexically_relative(root_);
        if (ec || relative.empty() || relative.is_absolute() || *relative.begin() == ".." ||
            !std::filesystem::is_regular_file(file, ec)) return nullptr;
        auto stream = CefStreamReader::CreateForFile(file.wstring());
        if (!stream) return nullptr;
        auto extension = file.extension().string();
        if (!extension.empty()) extension.erase(0, 1);
        const auto mime = extension == "wasm" ? CefString("application/wasm") : CefGetMimeType(extension);
        return new CefStreamResourceHandler(mime.empty() ? CefString("application/octet-stream") : mime, stream);
    }
private:
    std::filesystem::path root_;
    IMPLEMENT_REFCOUNTING(PluginResources);
};
}
bool register_plugin_origin(CefRefPtr<CefRequestContext> context, const std::string& id,
                            const std::filesystem::path& root) {
    if (!context || id.empty() || !std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '-' || c == '_';
    })) return false;
    return context->RegisterSchemeHandlerFactory("ovl-plugin", id, new PluginResources(root));
}
bool set_plugin_network_access(const std::string& id, const std::string& domain, bool enabled) {
    if (id.empty() || domain.empty() || domain.front() == '.' || domain.back() == '.' ||
        !std::all_of(domain.begin(), domain.end(), [](unsigned char c) {
            return c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '-' || c == '.';
        })) return false;
    std::lock_guard lock(network_mutex);
    if (enabled) network_domains[id].insert(domain);
    else if (const auto found = network_domains.find(id); found != network_domains.end()) {
        found->second.erase(domain);
        if (found->second.empty()) network_domains.erase(found);
    }
    return true;
}
}
