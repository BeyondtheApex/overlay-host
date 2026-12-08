#pragma once

#include <overlay/browser_profiles.h>
#include <overlay/sqlite_store.h>

#include <overlay/surface_damage.h>
#include <span>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(OVERLAY_WITH_CEF)
#include <include/cef_app.h>
#include <include/cef_client.h>
#endif

namespace overlay {

struct CefAcceleratedFrame {
    int64_t browser_id{};
    uint32_t width{};
    uint32_t height{};
    uint32_t element_type{};
    void* shared_texture_handle{};
    uint32_t format{};
    uint64_t sequence{};
    std::span<const SurfaceDamageRect> dirty_rects; // Borrowed for the callback.
};

using CefFrameCallback = std::function<bool(const CefAcceleratedFrame&)>;
using CefDomRegionsCallback = std::function<void(int64_t, const std::string&)>;
using CefKeyboardFocusCallback = std::function<void(int64_t, bool)>;
using CefImeRangeCallback = std::function<void(int64_t, int, int, int, int)>;
using CefPopupCallback = std::function<void(int64_t, bool, int, int, uint32_t, uint32_t)>;
using CefHostCallCallback = std::function<std::string(int64_t, const std::string&, const std::string&)>;
using CefHostApiPolicy = std::function<bool(const std::string&)>;
using CefNavigationCallback = std::function<void(int64_t, const std::string&, const std::string&, bool, const std::string&)>;

struct DownloadRecord {
    uint32_t id{};
    int64_t page{};
    std::string url;
    std::string path;
    std::string state;
    int percent{-1};
};

class CefRuntime final {
public:
    struct PageStatus {
        int64_t page_id{};
        int64_t browser_id{};
        bool browser_created{};
        bool closing{};
        bool loading{};
        bool devtools{};
        double zoom_level{};
        bool renderer_crashed{};
        std::string url;
    };
    CefRuntime();
    ~CefRuntime();

    CefRuntime(const CefRuntime&) = delete;
    CefRuntime& operator=(const CefRuntime&) = delete;

    static int execute_process(int argc, char** argv);
    // Applies to subsequently created Pages and, once CEF is initialized, to
    // every live windowless browser.
    void set_windowless_frame_rate(uint32_t frame_rate);
    void set_navigation_callback(CefNavigationCallback callback);
    void set_download_directory(std::filesystem::path path);
    std::string downloads_json() const;
    std::vector<int64_t> active_download_pages() const;
    bool start_download(DownloadRecord record);
    void update_download(DownloadRecord record);
    bool cancel_download(int64_t record_id);
    bool open_download(int64_t record_id, std::string* error = nullptr) const;
    uint32_t windowless_frame_rate() const { return windowless_frame_rate_; }
    bool set_capture_protection(bool enabled, std::string* error = nullptr);
    bool initialize(const BrowserStoragePaths& storage, std::string* error);
    bool register_plugin_resources(const std::string& id, const std::filesystem::path& root);
    bool create_page(const std::string& url, uint32_t width, uint32_t height,
                     CefFrameCallback callback, CefDomRegionsCallback dom_callback,
                     CefKeyboardFocusCallback focus_callback, CefImeRangeCallback ime_range_callback,
                     CefPopupCallback popup_callback,
                     int64_t* page_id, std::string* error, bool expose_host_api = false,
                     CefHostCallCallback host_call = {}, CefHostApiPolicy host_api_policy = {});
    // |button| identifies the button held during a drag: 0=left, 1=right,
    // 2=middle. A negative value means no mouse button is held.
    bool send_mouse_move(int64_t page_id, int x, int y, bool leave = false, int button = -1);
    bool send_mouse_click(int64_t page_id, int x, int y, int button, bool mouse_up, int click_count = 1);
    bool send_mouse_wheel(int64_t page_id, int x, int y, int delta_x, int delta_y);
    bool set_focus(int64_t page_id, bool focused);
    bool send_key_event(int64_t page_id, uint32_t virtual_key, uint32_t scan_code,
                        bool key_up, uint32_t modifiers, uint32_t character = 0,
                        bool is_system_key = false);
    bool send_ime_composition(int64_t page_id, const std::string& text,
                              int selection_start, int selection_end, bool commit);
    bool paste_page(int64_t page_id);
    bool cancel_ime_composition(int64_t page_id);
    bool set_page_zoom(int64_t page_id, double level);
    bool resize_page(int64_t page_id, uint32_t width, uint32_t height);
    bool set_page_visible(int64_t page_id, bool visible);
    bool navigate_page(int64_t page_id, const std::string& url);
    bool go_back(int64_t page_id);
    bool go_forward(int64_t page_id);
    bool reload_page(int64_t page_id, bool ignore_cache = false);
    bool show_devtools(int64_t page_id, std::string* error = nullptr);
    bool close_devtools(int64_t page_id, std::string* error = nullptr);
    bool query_page(int64_t page_id, PageStatus* status, std::string* error = nullptr) const;
    std::vector<PageStatus> list_pages() const;
    bool close_page(int64_t page_id, std::string* error = nullptr);
    void close_all_pages();
    void pump();
    void shutdown();
    void send_host_response(int64_t page_id, const std::string& payload);
    bool send_host_event(int64_t page_id, const std::string& payload);
    bool initialized() const { return initialized_; }

private:
#if defined(OVERLAY_WITH_CEF)
    class App;
    class Client;
    CefRefPtr<App> app_;
    std::vector<CefRefPtr<Client>> clients_;
    CefRefPtr<CefRequestContext> host_context_;
    CefRefPtr<CefRequestContext> browser_context_;
    void remove_client(Client* client);
    bool enqueue_host_call(std::function<void()> task);
    std::mutex host_calls_mutex_;
    std::condition_variable host_calls_ready_;
    std::deque<std::function<void()>> host_calls_;
    std::thread host_call_worker_;
    bool host_calls_stopping_{false};
#endif
    std::vector<void*> devtools_windows_;
    bool initialized_{false};
    uint32_t windowless_frame_rate_{60};
    bool capture_protected_{false};
    CefNavigationCallback navigation_callback_;
    uint64_t frame_sequence_{1};
    int64_t next_page_id_{1};
    std::filesystem::path downloads_root_;
    std::filesystem::path default_downloads_root_;
    bool download_directory_override_{};
    SqliteStore records_db_;
    std::unordered_map<uint32_t, int64_t> download_rows_;
};

}
