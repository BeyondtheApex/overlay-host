#include <overlay/cef_runtime.h>
#include <overlay/plugin_resources.h>
#include <overlay/window_capture_protection.h>

#if defined(OVERLAY_WITH_CEF)

#include <include/cef_browser.h>
#include <include/cef_scheme.h>
#include <include/cef_download_handler.h>
#include <include/cef_download_item.h>
#include <include/cef_render_handler.h>
#include <include/cef_process_message.h>
#include <include/cef_frame_handler.h>
#include <include/cef_v8.h>
#include <include/cef_version_info.h>
#include <overlay/json_file.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <filesystem>
#include <memory>
#include <optional>
#include <iostream>
#include <thread>
#include <unordered_map>
#include <vector>
#include <nlohmann/json.hpp>
#include <sqlite3.h>

#if defined(_MSC_VER) && !_HAS_EXCEPTIONS
#error Overlay CEF bridge requires the same exception ABI as the host
#endif

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#endif

namespace overlay {

namespace {

constexpr char kDomRegionsMessage[] = "overlay.dom.regions";
constexpr char kKeyboardFocusMessage[] = "overlay.keyboard.focus";
constexpr char kHostCallMessage[] = "overlay.host.call";
constexpr char kHostResponseMessage[] = "overlay.host.response";
constexpr char kHostEventMessage[] = "overlay.host.event";
constexpr char kInputTraceMessage[] = "overlay.input.trace";

// OnAfterCreated runs inside Chromium's browser construction. Closing there
// can destroy services that the rest of construction still needs. A plugin
// may fail (or be stopped) while CreateBrowser is pending, so always finish
// construction before honoring its close request.
class CloseBrowserTask final : public CefTask {
public:
    explicit CloseBrowserTask(CefRefPtr<CefBrowser> browser) : browser_(std::move(browser)) {}
    void Execute() override { browser_->GetHost()->CloseBrowser(true); }
private:
    CefRefPtr<CefBrowser> browser_;
    IMPLEMENT_REFCOUNTING(CloseBrowserTask);
};

class HostResponseTask final : public CefTask {
public:
    HostResponseTask(CefRuntime* runtime, int64_t page_id, std::string payload)
        : runtime_(runtime), page_id_(page_id), payload_(std::move(payload)) {}
    void Execute() override {
        if (runtime_) runtime_->send_host_response(page_id_, payload_);
    }
private:
    CefRuntime* runtime_{};
    int64_t page_id_{};
    std::string payload_;
    IMPLEMENT_REFCOUNTING(HostResponseTask);
};

class OverlayV8Handler final : public CefV8Handler {
public:
    OverlayV8Handler(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame)
        : browser_(browser), frame_(frame) {}

    bool Execute(const CefString& name, CefRefPtr<CefV8Value>, const CefV8ValueList& arguments,
                 CefRefPtr<CefV8Value>& retval, CefString& exception) override {
        if (!frame_ || !browser_) {
            exception = "overlay bridge is unavailable";
            return true;
        }
        // The bridge keeps this method private as __syncRegions.  Match the
        // installed name here; otherwise the V8 call returns false and the
        // browser process never receives the DOM hit-test snapshot.
        if (name == "syncRegions" || name == "__syncRegions") {
            if (arguments.size() != 1 || !arguments[0]->IsString()) {
                exception = "syncRegions expects a JSON string";
                return true;
            }
            auto message = CefProcessMessage::Create(kDomRegionsMessage);
            message->GetArgumentList()->SetString(0, arguments[0]->GetStringValue());
            frame_->SendProcessMessage(PID_BROWSER, message);
            retval = CefV8Value::CreateBool(true);
            return true;
        }
        if (name == "requestKeyboardFocus" || name == "releaseKeyboardFocus") {
            auto message = CefProcessMessage::Create(kKeyboardFocusMessage);
            message->GetArgumentList()->SetBool(0, name == "requestKeyboardFocus");
            frame_->SendProcessMessage(PID_BROWSER, message);
            retval = CefV8Value::CreateBool(true);
            return true;
        }
        if (name == "__traceInput" && arguments.size() == 1 && arguments[0]->IsString()) {
            auto message = CefProcessMessage::Create(kInputTraceMessage);
            message->GetArgumentList()->SetString(0, arguments[0]->GetStringValue());
            frame_->SendProcessMessage(PID_BROWSER, message);
            retval = CefV8Value::CreateBool(true);
            return true;
        }
        if (name == "hostCall") {
            if (arguments.size() != 1 || !arguments[0]->IsString()) {
                exception = "hostCall expects a JSON string";
                return true;
            }
            auto message = CefProcessMessage::Create(kHostCallMessage);
            message->GetArgumentList()->SetString(0, arguments[0]->GetStringValue());
            frame_->SendProcessMessage(PID_BROWSER, message);
            retval = CefV8Value::CreateBool(true);
            return true;
        }
        return false;
    }

private:
    CefRefPtr<CefBrowser> browser_;
    CefRefPtr<CefFrame> frame_;
    IMPLEMENT_REFCOUNTING(OverlayV8Handler);
};

class OverlayRenderProcessHandler final : public CefRenderProcessHandler {
public:
    bool OnProcessMessageReceived(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame,
                                  CefProcessId source_process, CefRefPtr<CefProcessMessage> message) override {
        if (source_process != PID_BROWSER || !frame || !message) return false;
        if (message->GetName() == kHostEventMessage) {
            auto args = message->GetArgumentList();
            if (!args || args->GetSize() == 0) return true;
            auto context = frame->GetV8Context();
            if (!context || !context->Enter()) return true;
            const std::string source = "window.overlayHostBridge&&window.overlayHostBridge.__emit(" +
                nlohmann::json(args->GetString(0).ToString()).dump() + ");";
            CefRefPtr<CefV8Value> ignored; CefRefPtr<CefV8Exception> ignored_exception;
            context->Eval(source, CefString("overlay://host-event.js"), 1, ignored, ignored_exception);
            context->Exit();
            return true;
        }
        if (message->GetName() != kHostResponseMessage) return false;
        auto args = message->GetArgumentList();
        if (!args || args->GetSize() == 0) return true;
        auto context = frame->GetV8Context();
        if (!context || !context->Enter()) return true;
        // The value is serialized as a JavaScript string literal, not pasted
        // as executable page data.
        const std::string source = "window.overlay&&window.overlay.host&&window.overlay.host.__resolve(" +
            nlohmann::json(args->GetString(0).ToString()).dump() + ");";
        CefRefPtr<CefV8Value> ignored; CefRefPtr<CefV8Exception> ignored_exception;
        context->Eval(source, CefString("overlay://host-bridge.js"), 1, ignored, ignored_exception);
        context->Exit();
        return true;
    }
    void OnContextCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                           CefRefPtr<CefV8Context> context) override {
        if (!frame || !context) return;
        context->Enter();
        auto global = context->GetGlobal();
        auto overlay = global->GetValue("overlay");
        if (!overlay || !overlay->IsObject()) overlay = CefV8Value::CreateObject(nullptr, nullptr);
        auto input = overlay->GetValue("input");
        if (!input || !input->IsObject()) input = CefV8Value::CreateObject(nullptr, nullptr);
        auto handler = new OverlayV8Handler(browser, frame);
        input->SetValue("__syncRegions", CefV8Value::CreateFunction("__syncRegions", handler), V8_PROPERTY_ATTRIBUTE_NONE);
        input->SetValue("requestKeyboardFocus", CefV8Value::CreateFunction("requestKeyboardFocus", handler), V8_PROPERTY_ATTRIBUTE_NONE);
        input->SetValue("releaseKeyboardFocus", CefV8Value::CreateFunction("releaseKeyboardFocus", handler), V8_PROPERTY_ATTRIBUTE_NONE);
        if (std::getenv("OVERLAY_INPUT_TRACE")) {
            input->SetValue("__traceInputEnabled", CefV8Value::CreateBool(true), V8_PROPERTY_ATTRIBUTE_NONE);
            input->SetValue("__traceInput", CefV8Value::CreateFunction("__traceInput", handler), V8_PROPERTY_ATTRIBUTE_NONE);
        }
        overlay->SetValue("input", input, V8_PROPERTY_ATTRIBUTE_NONE);
        auto host = overlay->GetValue("host");
        if (!host || !host->IsObject()) host = CefV8Value::CreateObject(nullptr, nullptr);
        host->SetValue("__hostCall", CefV8Value::CreateFunction("hostCall", handler), V8_PROPERTY_ATTRIBUTE_DONTENUM);
        overlay->SetValue("host", host, V8_PROPERTY_ATTRIBUTE_NONE);
        global->SetValue("overlay", overlay, V8_PROPERTY_ATTRIBUTE_NONE);
        CefRefPtr<CefV8Value> ignored_result;
        CefRefPtr<CefV8Exception> ignored_exception;
        const bool bridge_installed = context->Eval(CefString(kBridgeScript), CefString("overlay://dom-bridge.js"), 1,
                                                     ignored_result, ignored_exception);
        if (std::getenv("OVERLAY_INPUT_TRACE")) {
            auto message = CefProcessMessage::Create(kInputTraceMessage);
            message->GetArgumentList()->SetString(0, std::string("bridge-init ok=") +
                (bridge_installed ? "1" : "0") + " error=" +
                (ignored_exception ? ignored_exception->GetMessage().ToString() : ""));
            frame->SendProcessMessage(PID_BROWSER, message);
        }
        context->Exit();
    }

    private:
    static constexpr char kBridgeScript[] = R"JS((function() {
        if (window.__overlayDomBridgeInstalled) return;
        var sync = function(payload) {
            try { window.overlay.input.__syncRegions(JSON.stringify(payload)); } catch (_) {}
        };
        var scheduled = false;
        var roots = [];
        var observedRoots = [];
        var schedule;
        var discoverShadows = function(node) {
            if (!node || (node.nodeType !== 1 && node.nodeType !== 11)) return;
            if (node.shadowRoot) watchRoot(node.shadowRoot);
            var descendants = node.querySelectorAll ? node.querySelectorAll('*') : [];
            for (var i = 0; i < descendants.length; ++i)
                if (descendants[i].shadowRoot) watchRoot(descendants[i].shadowRoot);
        };
        var watchRoot = function(root) {
            if (root && roots.indexOf(root) < 0) roots.push(root);
            if (root && observedRoots.indexOf(root) < 0) {
                observedRoots.push(root);
                new MutationObserver(function(records) {
                    for (var i = 0; i < records.length; ++i)
                        for (var j = 0; j < records[i].addedNodes.length; ++j)
                            discoverShadows(records[i].addedNodes[j]);
                    if (schedule) schedule();
                }).observe(root,
                    {subtree:true, childList:true, attributes:true, attributeFilter:['data-ovl-input','data-window-action','style','class']});
                discoverShadows(root);
            }
            return root;
        };
        var attachShadow = Element.prototype.attachShadow;
        if (!attachShadow.__overlayWrapped) {
            var wrapped = function(init) { return watchRoot(attachShadow.call(this, init)); };
            wrapped.__overlayWrapped = true;
            Element.prototype.attachShadow = wrapped;
        }
        var refresh = function() {
            scheduled = false;
            var result = {width: window.innerWidth || 0, height: window.innerHeight || 0,
                          dpr: window.devicePixelRatio || 1, regions: [],
                          embedX: 0, embedY: 0};
            if (window.frameElement) { var embed = window.frameElement.getBoundingClientRect(); result.embedX = embed.left; result.embedY = embed.top; }
            var elements = [];
            var collect = function(root) {
                if (!root || !root.querySelectorAll) return;
                // Inherited capture is already covered by its declared ancestor.
                var found = root.querySelectorAll('[data-ovl-input], [data-window-action], [data-ovl-input="capture-children"] *');
                for (var j = 0; j < found.length; ++j) elements.push(found[j]);
            };
            collect(document);
            for (var rootIndex = 0; rootIndex < roots.length; ++rootIndex) collect(roots[rootIndex]);
            for (var i = 0; i < elements.length && result.regions.length < 4096; ++i) {
                var element = elements[i], mode = 'inherit', node = element, childCapture = false;
                var ownMode = element.getAttribute && element.getAttribute('data-ovl-input');
                if (getComputedStyle(element).pointerEvents === 'none' && ownMode !== 'passthrough') continue;
                while (node) {
                    var declared = node.getAttribute && node.getAttribute('data-ovl-input');
                    if (declared === 'capture-children') childCapture = true;
                    if (declared === 'capture' || declared === 'passthrough') { mode = declared; break; }
                    node = node.parentElement || (node.getRootNode && node.getRootNode().host);
                }
                var windowAction = element.getAttribute && element.getAttribute('data-window-action') || '';
                if (mode === 'inherit' && !childCapture && !windowAction) continue;
                if (childCapture && mode === 'inherit') mode = 'capture';
                var rect = element.getBoundingClientRect();
                if (rect.width <= 0 || rect.height <= 0) continue;
                result.regions.push({x: rect.left, y: rect.top, w: rect.width, h: rect.height,
                                     mode: mode, inputDeclared: mode !== 'inherit', windowAction: windowAction, order: i});
            }
            sync(result);
        };
        schedule = function() {
            if (scheduled) return;
            scheduled = true;
            if (window.requestAnimationFrame) requestAnimationFrame(refresh);
            else setTimeout(refresh, 0);
        };
        var input = window.overlay.input;
        input.__refresh = refresh;
        var host = window.overlay.host;
        var hostPending = {}, hostNext = 1;
        host.__resolve = function(payload) {
            try { var message = JSON.parse(payload), pending = hostPending[message.id]; if (!pending) return;
                delete hostPending[message.id]; message.ok ? pending.resolve(message.result) : pending.reject(new Error(message.error || 'host call failed'));
            } catch (_) {}
        };
        host.call = function(command, args) {
            return new Promise(function(resolve, reject) {
                var id = hostNext++; hostPending[id] = {resolve:resolve, reject:reject};
                try { host.__hostCall(JSON.stringify({id:id, command:String(command), args:args === undefined ? {} : args})); }
                catch (error) { delete hostPending[id]; reject(error); }
            });
        };
        // Native plugins use this small, browser-independent bridge.  It is
        // intentionally layered over the existing request/response channel so
        // the page never receives a privileged CEF object directly.
        var bridgeListeners = [];
        window.overlayHostBridge = {
            request: function(method, payload) { return host.call(String(method), payload === undefined ? {} : payload); },
            send: function(method, payload) {
                host.call(String(method), payload === undefined ? {} : payload).catch(function() {});
            },
            subscribe: function(listener) {
                if (typeof listener !== 'function') return function() {};
                bridgeListeners.push(listener);
                return function() {
                    var index = bridgeListeners.indexOf(listener);
                    if (index >= 0) bridgeListeners.splice(index, 1);
                };
            },
            __emit: function(serialized) {
                var message;
                try { message = typeof serialized === 'string' ? JSON.parse(serialized) : serialized; }
                catch (_) { return; }
                if (!message || typeof message.method !== 'string') return;
                bridgeListeners.slice().forEach(function(listener) {
                    try { listener(message); } catch (_) {}
                });
            }
        };
        new MutationObserver(function(records) {
            for (var i = 0; i < records.length; ++i)
                for (var j = 0; j < records[i].addedNodes.length; ++j)
                    discoverShadows(records[i].addedNodes[j]);
            schedule();
        }).observe(document.documentElement || document, {subtree:true, childList:true, attributes:true, attributeFilter:['data-ovl-input','data-window-action','style','class']});
        discoverShadows(document.documentElement);
        if (window.ResizeObserver) {
            var resizeObserver = new ResizeObserver(schedule);
            var observeDocumentSize = function() {
                if (document.documentElement) resizeObserver.observe(document.documentElement);
            };
            if (document.documentElement) observeDocumentSize();
            else document.addEventListener('DOMContentLoaded', observeDocumentSize, {once:true});
        }
        window.addEventListener('resize', schedule, {passive:true});
        window.addEventListener('scroll', schedule, {passive:true, capture:true});
        var isTextInput = function(target) {
            if (!target || target.nodeType !== 1) return false;
            var name = (target.tagName || '').toLowerCase();
            if (name === 'textarea' || name === 'select') return name !== 'select';
            if (name === 'input') return !/^(button|checkbox|color|file|hidden|image|radio|range|reset|submit)$/i.test(target.type || 'text');
            return target.isContentEditable || target.getAttribute('role') === 'textbox';
        };
        var updateTextFocus = function(target) {
            try {
                if (isTextInput(target || document.activeElement)) input.requestKeyboardFocus();
                else input.releaseKeyboardFocus();
            } catch (_) {}
        };
        document.addEventListener('mousedown', function(event) {
            var active = document.activeElement;
            if (!isTextInput(event.target) && isTextInput(active) && active.blur) active.blur();
            updateTextFocus(document.activeElement);
        }, true);
        window.addEventListener('focusin', function(event) { updateTextFocus(event.target); }, true);
        window.addEventListener('focusout', function() { setTimeout(function() { updateTextFocus(document.activeElement); }, 0); }, true);
        if (input.__traceInputEnabled) {
            ['mouseover', 'mouseout', 'mousedown', 'mouseup', 'click', 'pointerdown', 'pointerup'].forEach(function(type) {
                document.addEventListener(type, function(event) {
                    var target = event.target;
                    try { input.__traceInput(JSON.stringify({type:type, x:event.clientX, y:event.clientY,
                        tag:target && target.tagName || '', id:target && target.id || '',
                        className:target && typeof target.className === 'string' ? target.className : '',
                        focus:document.hasFocus()})); } catch (_) {}
                }, true);
            });
        }
        if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', schedule, {once:true});
        // Some windowless pages do not produce a RAF until their first paint.
        // Publish the initial snapshot from a timer as well so hit testing does
        // not depend on browser focus or an animation frame.
        schedule();
        setTimeout(function() { try { refresh(); } catch (_) {} }, 0);
        window.__overlayDomBridgeInstalled = true;
    })())JS";
    IMPLEMENT_REFCOUNTING(OverlayRenderProcessHandler);
};

class DevToolsClient final : public CefClient, public CefLifeSpanHandler {
public:
    DevToolsClient(std::shared_ptr<std::atomic<bool>> state,
                   std::function<void(void*, bool)> window_callback)
        : state_(std::move(state)), window_callback_(std::move(window_callback)) {}

    CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }

    void OnAfterCreated(CefRefPtr<CefBrowser> browser) override {
#if defined(_WIN32)
        if (browser && browser->GetHost() && window_callback_) {
            auto handle = browser->GetHost()->GetWindowHandle();
            if (handle) {
                window_ = reinterpret_cast<void*>(handle);
                window_callback_(window_, true);
            }
        }
#else
        (void)browser;
#endif
    }

    bool DoClose(CefRefPtr<CefBrowser>) override { return false; }

    void OnBeforeClose(CefRefPtr<CefBrowser>) override {
        if (state_) state_->store(false, std::memory_order_release);
        if (window_callback_) window_callback_(window_, false);
    }

private:
    std::shared_ptr<std::atomic<bool>> state_;
    std::function<void(void*, bool)> window_callback_;
    void* window_{};
    IMPLEMENT_REFCOUNTING(DevToolsClient);
};

}

class CefRuntime::App final : public CefApp {
public:
    void OnRegisterCustomSchemes(CefRawPtr<CefSchemeRegistrar> registrar) override {
        registrar->AddCustomScheme("ovl-plugin", CEF_SCHEME_OPTION_STANDARD | CEF_SCHEME_OPTION_SECURE |
            CEF_SCHEME_OPTION_CORS_ENABLED | CEF_SCHEME_OPTION_FETCH_ENABLED);
    }
    CefRefPtr<CefRenderProcessHandler> GetRenderProcessHandler() override { return new OverlayRenderProcessHandler(); }

    void OnBeforeCommandLineProcessing(const CefString& process_type,
                                       CefRefPtr<CefCommandLine> command_line) override {
        // CEF 154's GPU subprocess cannot initialize the shared D3D context
        // used by this OSR host on affected Windows drivers. Keeping GPU in
        // the browser process preserves accelerated shared-texture painting
        // and prevents the asynchronous GPU fatal path from terminating the
        // host when a native DevTools window is opened.
        if (process_type.empty() && command_line) command_line->AppendSwitch("in-process-gpu");
    }

private:
    IMPLEMENT_REFCOUNTING(App);
};

class CefRuntime::Client final : public CefClient,
                                 public CefLifeSpanHandler,
                                 public CefFrameHandler,
                                 public CefRenderHandler,
                                 public CefRequestHandler,
                                 public CefDisplayHandler,
                                 public CefLoadHandler,
                                 public CefDownloadHandler {
public:
    Client(int64_t page_id, uint32_t width, uint32_t height, CefFrameCallback callback,
           CefDomRegionsCallback dom_callback, CefKeyboardFocusCallback focus_callback,
           CefImeRangeCallback ime_range_callback, CefPopupCallback popup_callback,
           bool expose_host_api, CefHostCallCallback host_call, CefHostApiPolicy host_api_policy,
           CefNavigationCallback navigation_callback, CefRuntime* runtime)
        : page_id_(page_id), width_(width), height_(height), callback_(std::move(callback)),
          dom_callback_(std::move(dom_callback)), focus_callback_(std::move(focus_callback)),
          ime_range_callback_(std::move(ime_range_callback)), popup_callback_(std::move(popup_callback)),
           expose_host_api_(expose_host_api), host_call_(std::move(host_call)),
           host_api_policy_(std::move(host_api_policy)), navigation_callback_(std::move(navigation_callback)), runtime_(runtime) {}

    CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
    CefRefPtr<CefFrameHandler> GetFrameHandler() override { return this; }
    CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
    CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
    CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
    CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
    CefRefPtr<CefDownloadHandler> GetDownloadHandler() override { return this; }

    bool OnBeforePopup(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame>,
                       int, const CefString& target_url, const CefString&,
                       CefLifeSpanHandler::WindowOpenDisposition, bool,
                       const CefPopupFeatures&, CefWindowInfo&,
                       CefRefPtr<CefClient>&, CefBrowserSettings&,
                       CefRefPtr<CefDictionaryValue>&, bool*) override {
        // Windowless Pages are owned by the scene and have no independent
        // popup HWND. Letting CEF create a second browser here reuses this
        // Client; when that popup closes it removes the original Page too.
        // Treat links/window.open as same-page navigation instead.
        if (browser && browser->GetMainFrame() && !target_url.empty())
            browser->GetMainFrame()->LoadURL(target_url);
        return true;
    }

    bool OnBeforeDownload(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem> item,
                          const CefString& suggested_name, CefRefPtr<CefBeforeDownloadCallback> callback) override {
        if (!runtime_ || !item || !item->IsValid() || !callback) return false;
        // CEF names and Windows paths are Unicode. Keep UTF-16 for filesystem
        // operations and encode UTF-8 only at the JSON/SQLite boundary.
        std::wstring leaf = std::filesystem::path(suggested_name.ToWString()).filename().wstring();
        for (wchar_t& ch : leaf)
            if (ch < 32 || std::wstring_view(L"<>:\"/\\|?*").find(ch) != std::wstring_view::npos) ch = L'_';
        if (leaf.empty() || leaf == L"." || leaf == L"..") leaf = L"download";
        std::error_code ec;
        std::filesystem::create_directories(runtime_->downloads_root_, ec);
        if (ec) return false;
        auto target = runtime_->downloads_root_ / leaf;
        const auto extension = target.extension();
        const auto stem = target.stem().wstring();
        for (uint32_t suffix = 1; std::filesystem::exists(target, ec) && suffix < 10000; ++suffix)
            target = runtime_->downloads_root_ / (stem + L" (" + std::to_wstring(suffix) + L")" + extension.wstring());
        if (!runtime_->start_download({item->GetId(), page_id_, item->GetURL().ToString(), CefString(target.wstring()).ToString(), "in-progress", -1})) return false;
        callback->Continue(target.wstring(), false);
        return true;
    }

    void OnDownloadUpdated(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem> item,
                           CefRefPtr<CefDownloadItemCallback> callback) override {
        if (!runtime_ || !item || !item->IsValid()) return;
        std::string state = item->IsComplete() ? "complete" : item->IsCanceled() ? "canceled" :
            item->IsInterrupted() ? "failed" : item->IsInProgress() ? "in-progress" : "pending";
        const int percent = item->GetPercentComplete();
        if (item->IsInProgress() && callback) download_callbacks_[item->GetId()] = callback;
        else download_callbacks_.erase(item->GetId());
        runtime_->update_download({item->GetId(), page_id_, item->GetURL().ToString(), item->GetFullPath().ToString(),
                                   std::move(state), percent});
    }

    void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus,
                                   int, const CefString&) override {
        page_frame_valid_ = popup_frame_valid_ = false;
        renderer_crashed_ = true;
        if (browser && browser->GetHost()) browser->Reload();
    }

    void OnDocumentAvailableInMainFrame(CefRefPtr<CefBrowser>) override {
        renderer_crashed_ = false;
    }

    void OnAddressChange(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, const CefString& url) override {
        if (frame && frame->IsMain()) {
            current_url_ = url.ToString();
            if (host_api_policy_) expose_host_api_ = host_api_policy_(current_url_);
            notify_navigation(loading_, {});
        }
    }

    void OnTitleChange(CefRefPtr<CefBrowser>, const CefString& title) override {
        current_title_ = title.ToString();
        notify_navigation(loading_, {});
    }

    void OnLoadingStateChange(CefRefPtr<CefBrowser>, bool is_loading, bool, bool) override {
        loading_ = is_loading;
        notify_navigation(is_loading, {});
    }

    void OnLoadError(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, ErrorCode code, const CefString&, const CefString& failed_url) override {
        // Downloads and superseded navigations abort without replacing the
        // committed document. Do not persist an attachment URL as the tab.
        if (code == ERR_ABORTED) return;
        if (frame && frame->IsMain()) {
            current_url_ = failed_url.ToString();
            loading_ = false;
            notify_navigation(false, "page load failed");
        }
    }

    void OnImeCompositionRangeChanged(CefRefPtr<CefBrowser>, const CefRange& selected_range,
                                      const RectList& character_bounds) override {
        if (!ime_range_callback_ || character_bounds.empty()) return;
        size_t index = selected_range.from;
        if (index >= character_bounds.size()) index = character_bounds.size() - 1;
        const CefRect& rect = character_bounds[index];
        ime_range_callback_(page_id_, rect.x, rect.y, rect.width, rect.height);
    }

    bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                  CefProcessId source_process, CefRefPtr<CefProcessMessage> message) override {
        if (source_process != PID_RENDERER || !message) return false;
        const auto name = message->GetName();
        const auto args = message->GetArgumentList();
        if (name == kDomRegionsMessage && args && args->GetSize() > 0) {
            if (dom_callback_ && frame) {
                try {
                    auto value = nlohmann::json::parse(args->GetString(0).ToString());
                    value["frameId"] = frame->GetIdentifier().ToString();
                    auto parent = frame->GetParent();
                    value["parentFrameId"] = parent ? parent->GetIdentifier().ToString() : std::string{};
                    value["mainFrame"] = frame->IsMain();
                    dom_callback_(page_id_, value.dump());
                } catch (...) {}
            }
            return true;
        }
        if (name == kInputTraceMessage && args && args->GetSize() > 0) {
            if (std::getenv("OVERLAY_INPUT_TRACE"))
                std::cerr << "dom-input page=" << page_id_ << " frame="
                          << (frame ? frame->GetIdentifier().ToString() : "")
                          << " event=" << args->GetString(0).ToString() << '\n';
            return true;
        }
        if (name == kKeyboardFocusMessage && args && args->GetSize() > 0) {
            if (focus_callback_) focus_callback_(page_id_, args->GetBool(0));
            return true;
        }
        if (name == kHostCallMessage && args && args->GetSize() > 0) {
            nlohmann::json request;
            int64_t request_id = 0;
            try {
                request = nlohmann::json::parse(args->GetString(0).ToString());
                request_id = request.value("id", int64_t{0});
                if (!expose_host_api_ || !host_call_ || !frame || !frame->IsMain()) {
                    nlohmann::json response{{"id", request_id}, {"ok", false}, {"error", "host API is unavailable for this page"}};
                    auto reply = CefProcessMessage::Create(kHostResponseMessage);
                    reply->GetArgumentList()->SetString(0, response.dump());
                    if (frame) frame->SendProcessMessage(PID_RENDERER, reply);
                    return true;
                }
                const std::string command = request.at("command").get<std::string>();
                const std::string arguments = request.value("args", nlohmann::json::object()).dump();
                const int64_t page_id = page_id_;
                const auto host_call = host_call_;
                CefRuntime* runtime = runtime_;
                // Completion of a host-initiated page action must bypass the
                // ordinary worker queue: that worker may be waiting for the
                // main-thread command which initiated this action.
                if (command == "overlay.page.complete" || command == "ime.hotkey.default.register" ||
                    command == "ime.hotkey.default.remove" || command == "ime.hotkey.get" ||
                    command == "ime.hotkey.put" || command == "ime.hotkey.remove" ||
                    command == "ime.identity") {
                    nlohmann::json response{{"id", request_id}};
                    try {
                        response["result"] = nlohmann::json::parse(host_call(page_id, command, arguments));
                        response["ok"] = true;
                    } catch (const std::exception& exception) {
                        response["ok"] = false;
                        response["error"] = exception.what();
                    } catch (...) {
                        response["ok"] = false;
                        response["error"] = "host command failed";
                    }
                    auto reply = CefProcessMessage::Create(kHostResponseMessage);
                    reply->GetArgumentList()->SetString(0, response.dump());
                    frame->SendProcessMessage(PID_RENDERER, reply);
                    return true;
                }
                if (!runtime || !runtime->enqueue_host_call([runtime, page_id, request_id, command, arguments, host_call] {
                    nlohmann::json response{{"id", request_id}};
                    try {
                        const std::string result = host_call(page_id, command, arguments);
                        response["ok"] = true;
                        response["result"] = nlohmann::json::parse(result.empty() ? "{}" : result);
                    } catch (const std::exception& exception) {
                        response["ok"] = false;
                        response["error"] = exception.what();
                    } catch (...) {
                        response["ok"] = false;
                        response["error"] = "host command failed";
                    }
                    const std::string payload = response.dump();
                    CefPostTask(TID_UI, new HostResponseTask(runtime, page_id, payload));
                })) {
                    nlohmann::json response{{"id", request_id}, {"ok", false}, {"error", "host command queue is full or shutting down"}};
                    auto reply = CefProcessMessage::Create(kHostResponseMessage);
                    reply->GetArgumentList()->SetString(0, response.dump());
                    frame->SendProcessMessage(PID_RENDERER, reply);
                }
            } catch (const std::exception& exception) {
                // Do not parse the untrusted request again while handling a
                // parse/type error (e.g. an array or a non-numeric request id).
                nlohmann::json response{{"id", request_id}, {"ok", false}, {"error", exception.what()}};
                auto reply = CefProcessMessage::Create(kHostResponseMessage);
                reply->GetArgumentList()->SetString(0, response.dump());
                if (frame) frame->SendProcessMessage(PID_RENDERER, reply);
            }
            return true;
        }
        return false;
    }

    void OnAfterCreated(CefRefPtr<CefBrowser> browser) override {
        browser_ = browser;
        browser_id_ = browser->GetIdentifier();
        browser_->GetHost()->WasHidden(!visible_);
        if (requested_zoom_) browser_->GetHost()->SetZoomLevel(*requested_zoom_);
        if (close_requested_) CefPostTask(TID_UI, new CloseBrowserTask(browser_));
    }

    bool DoClose(CefRefPtr<CefBrowser>) override { return false; }
    void OnBeforeClose(CefRefPtr<CefBrowser>) override {
        browser_ = nullptr;
        devtools_client_ = nullptr;
        if (runtime_) runtime_->remove_client(this);
    }

    void OnFrameDestroyed(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame) override {
        if (!dom_callback_ || !frame) return;
        dom_callback_(page_id_, nlohmann::json{
            {"frameId", frame->GetIdentifier().ToString()},
            {"detached", true}
        }.dump());
    }

    void OnFrameAttached(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                         bool reattached) override {
        if (!browser || !frame || !frame->IsMain() || !reattached) return;
        // CEF can restore a cross-origin history entry from the BackForward
        // Cache without changing the browser or scene View. Re-apply the OSR
        // visibility state so the restored renderer resumes producing frames.
        auto host = browser->GetHost();
        host->WasHidden(!visible_);
        if (visible_) host->NotifyScreenInfoChanged();
    }

    void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) override {
        rect = CefRect(0, 0, static_cast<int>(width_), static_cast<int>(height_));
    }

    void OnPopupShow(CefRefPtr<CefBrowser>, bool show) override {
        if (std::getenv("OVERLAY_INPUT_TRACE"))
            std::cerr << "cef-popup page=" << page_id_ << " show=" << show << " visible=" << visible_ << '\n';
        popup_frame_valid_ = false;
        popup_visible_ = show;
        if (popup_callback_) popup_callback_(page_id_, show, popup_rect_.x, popup_rect_.y,
                                             static_cast<uint32_t>(std::max(0, popup_rect_.width)),
                                             static_cast<uint32_t>(std::max(0, popup_rect_.height)));
    }

    void OnPopupSize(CefRefPtr<CefBrowser> browser, const CefRect& rect) override {
        if (std::getenv("OVERLAY_INPUT_TRACE"))
            std::cerr << "cef-popup page=" << page_id_ << " rect=" << rect.x << ',' << rect.y << ',' << rect.width << ',' << rect.height << '\n';
        if (popup_rect_.width != rect.width || popup_rect_.height != rect.height) popup_frame_valid_ = false;
        popup_rect_ = rect;
        if (popup_visible_ && popup_callback_) popup_callback_(page_id_, true, rect.x, rect.y,
            static_cast<uint32_t>(std::max(0, rect.width)), static_cast<uint32_t>(std::max(0, rect.height)));
        browser->GetHost()->Invalidate(PET_POPUP);
    }

    void OnAcceleratedPaint(CefRefPtr<CefBrowser> browser,
                            PaintElementType type,
                            const RectList& dirty_rects,
                            const CefAcceleratedPaintInfo& info) override {
        if (!callback_) return;
        CefAcceleratedFrame frame;
        frame.browser_id = page_id_;
        // The popup rectangle is in view coordinates. The shared texture can
        // be padded (and may be device-scaled), so import using CEF's coded
        // texture dimensions rather than the logical popup rectangle.
        const auto coded_width = static_cast<uint32_t>(std::max(0, info.extra.coded_size.width));
        const auto coded_height = static_cast<uint32_t>(std::max(0, info.extra.coded_size.height));
        frame.width = coded_width;
        frame.height = coded_height;
        frame.element_type = static_cast<uint32_t>(type);
        frame.shared_texture_handle = reinterpret_cast<void*>(info.shared_texture_handle);
        frame.format = static_cast<uint32_t>(info.format);
        frame.sequence = sequence_++;
        bool& previous = type == PET_POPUP ? popup_frame_valid_ : page_frame_valid_;
        damage_.clear();
        // Damage is expressed in content pixels. Fall back to the coded image
        // when a frame has a translated or scaled capture region.
        const auto& content = info.extra.content_rect;
        const auto& visible = info.extra.visible_rect;
        const bool same_coordinates = content.x == 0 && content.y == 0 && visible.x == 0 && visible.y == 0 &&
            (!info.extra.has_source_size || (info.extra.source_size.width == content.width &&
                                              info.extra.source_size.height == content.height));
        if (previous && same_coordinates) {
            damage_.reserve(dirty_rects.size());
            for (const auto& rect : dirty_rects)
                damage_.push_back({rect.x, rect.y, rect.width, rect.height});
        }
        frame.dirty_rects = damage_;
        previous = callback_(frame);
    }

    void OnPaint(CefRefPtr<CefBrowser>, PaintElementType type, const RectList&, const void*, int, int) override {
    }

    void resize(uint32_t width, uint32_t height) {
        if (width_ != width || height_ != height) page_frame_valid_ = false;
        width_ = width;
        height_ = height;
        if (browser_) {
            auto host = browser_->GetHost();
            host->WasResized();
            browser_->GetMainFrame()->ExecuteJavaScript(
                "window.overlay&&window.overlay.input&&window.overlay.input.__refresh&&window.overlay.input.__refresh();",
                CefString("overlay://resize-refresh.js"), 1);
        }
    }
    void set_visible(bool visible) {
        if (visible_ == visible) return;
        page_frame_valid_ = popup_frame_valid_ = false;
        visible_ = visible;
        if (browser_) {
            auto host = browser_->GetHost();
            host->WasHidden(!visible);
            // A shown OSR widget needs its visual properties synchronized even
            // when its bounds have not changed. Otherwise an early-hidden Page
            // can stay on its initial background with no compositor frames.
            if (visible) host->NotifyScreenInfoChanged();
        }
    }
    void request_close() {
        if (close_requested_) return;
        close_requested_ = true;
        if (browser_) CefPostTask(TID_UI, new CloseBrowserTask(browser_));
    }
    void set_zoom(double level) {
        requested_zoom_ = level;
        if (browser_) browser_->GetHost()->SetZoomLevel(level);
    }

    CefRefPtr<CefBrowser> browser() const { return browser_; }
    int64_t browser_id() const { return browser_id_; }
    int64_t page_id() const { return page_id_; }
    bool closed() const { return !browser_; }
    bool close_requested() const { return close_requested_; }
    void set_devtools_requested(bool value) { devtools_requested_->store(value, std::memory_order_release); }
    bool devtools_requested() const { return devtools_requested_->load(std::memory_order_acquire); }
    std::shared_ptr<std::atomic<bool>> devtools_state() const { return devtools_requested_; }
    void set_devtools_client(CefRefPtr<CefClient> client) { devtools_client_ = client; }
    bool renderer_crashed() const { return renderer_crashed_; }
    bool cancel_download(uint32_t id) {
        const auto found = download_callbacks_.find(id);
        if (found == download_callbacks_.end()) return false;
        found->second->Cancel();
        download_callbacks_.erase(found);
        return true;
    }

private:
    int64_t page_id_{};
    uint32_t width_;
    uint32_t height_;
    CefFrameCallback callback_;
    CefDomRegionsCallback dom_callback_;
    CefKeyboardFocusCallback focus_callback_;
    CefImeRangeCallback ime_range_callback_;
    CefPopupCallback popup_callback_;
    bool expose_host_api_{};
    CefHostCallCallback host_call_;
    bool visible_{true};
    bool close_requested_{};
    std::optional<double> requested_zoom_;
    CefHostApiPolicy host_api_policy_;
    CefNavigationCallback navigation_callback_;
    CefRuntime* runtime_{};
    std::string current_url_;
    std::string current_title_;
    CefRefPtr<CefBrowser> browser_;
    int64_t browser_id_{0};
    uint64_t sequence_{1};
    std::vector<SurfaceDamageRect> damage_;
    bool page_frame_valid_{}, popup_frame_valid_{};
    CefRect popup_rect_;
    bool popup_visible_{};
    bool renderer_crashed_{};
    bool loading_{};
    std::shared_ptr<std::atomic<bool>> devtools_requested_{std::make_shared<std::atomic<bool>>(false)};
    CefRefPtr<CefClient> devtools_client_;
    std::unordered_map<uint32_t, CefRefPtr<CefDownloadItemCallback>> download_callbacks_;
    IMPLEMENT_REFCOUNTING(Client);

    void notify_navigation(bool loading, const std::string& error) {
        if (navigation_callback_) navigation_callback_(page_id_, current_url_, current_title_, loading, error);
    }
};

int CefRuntime::execute_process(int argc, char** argv) {
#if defined(_WIN32)
    CefMainArgs args(GetModuleHandle(nullptr));
#else
    CefMainArgs args(argc, argv);
#endif
    // The renderer subprocess must receive the same App implementation so
    // OverlayRenderProcessHandler installs the DOM/input bridge there.
    CefRefPtr<App> app = new App();
    return CefExecuteProcess(args, app, nullptr);
}

CefRuntime::CefRuntime() = default;

CefRuntime::~CefRuntime() { shutdown(); }

void CefRuntime::set_windowless_frame_rate(uint32_t frame_rate) {
    windowless_frame_rate_ = std::max<uint32_t>(1, frame_rate);
    if (!initialized_) return;
    for (const auto& client : clients_) {
        if (client && client->browser()) {
            client->browser()->GetHost()->SetWindowlessFrameRate(static_cast<int>(windowless_frame_rate_));
        }
    }
}

void CefRuntime::set_navigation_callback(CefNavigationCallback callback) {
    navigation_callback_ = std::move(callback);
}

void CefRuntime::set_download_directory(std::filesystem::path path) {
    download_directory_override_ = !path.empty();
    downloads_root_ = download_directory_override_ ? std::move(path) : default_downloads_root_;
}

std::string CefRuntime::downloads_json() const {
    nlohmann::json result = nlohmann::json::array();
    SqliteStatement stmt(records_db_.get(), "SELECT record_id,cef_id,page,url,path,state,percent FROM downloads ORDER BY record_id DESC LIMIT 200");
    if (!stmt.valid()) return result.dump();
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        const auto text = [&](int column) { const auto* value = sqlite3_column_text(stmt.get(), column); return value ? std::string(reinterpret_cast<const char*>(value)) : std::string{}; };
        result.push_back({{"id", sqlite3_column_int64(stmt.get(), 0)}, {"cefId", sqlite3_column_int(stmt.get(), 1)},
            {"page", sqlite3_column_int64(stmt.get(), 2)}, {"url", text(3)}, {"path", text(4)},
            {"state", text(5)}, {"percent", sqlite3_column_int(stmt.get(), 6)}});
    }
    return result.dump();
}

std::vector<int64_t> CefRuntime::active_download_pages() const {
    std::vector<int64_t> result;
    SqliteStatement stmt(records_db_.get(), "SELECT DISTINCT page FROM downloads WHERE state='in-progress'");
    if (!stmt.valid()) return result;
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) result.push_back(sqlite3_column_int64(stmt.get(), 0));
    return result;
}

bool CefRuntime::start_download(DownloadRecord record) {
    SqliteStatement stmt(records_db_.get(), "INSERT INTO downloads(cef_id,page,url,path,state,percent) VALUES(?,?,?,?,?,?)");
    if (!stmt.valid()) return false;
    sqlite3_bind_int(stmt.get(), 1, static_cast<int>(record.id)); sqlite3_bind_int64(stmt.get(), 2, record.page);
    sqlite3_bind_text(stmt.get(), 3, record.url.c_str(), static_cast<int>(record.url.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt.get(), 4, record.path.c_str(), static_cast<int>(record.path.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt.get(), 5, record.state.c_str(), static_cast<int>(record.state.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt.get(), 6, record.percent);
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) { std::cerr << "download record insert failed: " << records_db_.error() << '\n'; return false; }
    download_rows_[record.id] = sqlite3_last_insert_rowid(records_db_.get());
    return true;
}

void CefRuntime::update_download(DownloadRecord record) {
    const auto found = download_rows_.find(record.id);
    if (found == download_rows_.end()) return;
    bool persist = true;
    SqliteStatement previous(records_db_.get(), "SELECT state,percent FROM downloads WHERE record_id=?");
    sqlite3_bind_int64(previous.get(), 1, found->second);
    if (previous.valid() && sqlite3_step(previous.get()) == SQLITE_ROW) {
        const auto* previous_state = sqlite3_column_text(previous.get(), 0);
        const std::string state = previous_state ? reinterpret_cast<const char*>(previous_state) : "";
        const int percent = sqlite3_column_int(previous.get(), 1);
        persist = state != record.state || (record.percent >= 0 && (percent < 0 || record.percent / 10 != percent / 10));
    }
    if (persist) {
        SqliteStatement stmt(records_db_.get(), "UPDATE downloads SET url=?,path=CASE WHEN ?='' THEN path ELSE ? END,state=?,percent=? WHERE record_id=?");
        if (!stmt.valid()) { std::cerr << "download record update failed: " << records_db_.error() << '\n'; return; }
        sqlite3_bind_text(stmt.get(), 1, record.url.c_str(), static_cast<int>(record.url.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt.get(), 2, record.path.c_str(), static_cast<int>(record.path.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt.get(), 3, record.path.c_str(), static_cast<int>(record.path.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt.get(), 4, record.state.c_str(), static_cast<int>(record.state.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt.get(), 5, record.percent); sqlite3_bind_int64(stmt.get(), 6, found->second);
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) std::cerr << "download record update failed: " << records_db_.error() << '\n';
    }
    if (record.state == "complete" || record.state == "canceled" || record.state == "failed")
        download_rows_.erase(found);
}

bool CefRuntime::cancel_download(int64_t record_id) {
    SqliteStatement stmt(records_db_.get(), "SELECT cef_id FROM downloads WHERE record_id=? AND state='in-progress'");
    if (!stmt.valid()) return false; sqlite3_bind_int64(stmt.get(), 1, record_id);
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) return false;
    const auto cef_id = static_cast<uint32_t>(sqlite3_column_int(stmt.get(), 0));
    for (const auto& client : clients_) if (client && client->cancel_download(cef_id)) return true;
    return false;
}

bool CefRuntime::open_download(int64_t record_id, std::string* error) const {
    SqliteStatement stmt(records_db_.get(), "SELECT path FROM downloads WHERE record_id=? AND state='complete'");
    if (!stmt.valid()) { if (error) *error = records_db_.error(); return false; }
    sqlite3_bind_int64(stmt.get(), 1, record_id);
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) { if (error) *error = "completed download file was not found"; return false; }
    const auto* stored_path = sqlite3_column_text(stmt.get(), 0);
    const std::string utf8_path = stored_path ? reinterpret_cast<const char*>(stored_path) : "";
    const std::filesystem::path path(CefString(utf8_path).ToWString());
    if (path.empty() || !std::filesystem::exists(path)) {
        if (error) *error = "completed download file was not found";
        return false;
    }
#if defined(_WIN32)
    if (reinterpret_cast<intptr_t>(ShellExecuteW(nullptr, L"open", path.c_str(),
                                                  nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
        if (error) *error = "Windows could not open the downloaded file";
        return false;
    }
    return true;
#else
    if (error) *error = "opening downloaded files is unsupported on this platform";
    return false;
#endif
}

bool CefRuntime::set_capture_protection(bool enabled, std::string* error) {
    if (capture_protected_ == enabled && devtools_windows_.empty()) {
        capture_protected_ = enabled;
        return true;
    }
    std::vector<void*> changed;
    for (void* window : devtools_windows_) {
        std::string local_error;
        if (!platform::set_window_capture_protection(window, enabled, &local_error)) {
            for (void* previous : changed) platform::set_window_capture_protection(previous, capture_protected_, nullptr);
            if (error) *error = local_error.empty() ? "failed to update DevTools capture protection" : local_error;
            return false;
        }
        changed.push_back(window);
    }
    capture_protected_ = enabled;
    return true;
}

bool CefRuntime::initialize(const BrowserStoragePaths& storage, std::string* error) {
    if (initialized_) return true;
    // Current Chromium profiles must be immediate children of one installation
    // root. The global profile is always root/Default, not an arbitrary child
    // passed as CefSettings.cache_path. Never move an existing Chromium store.
    if (!storage.root.is_absolute() || storage.browsing.parent_path() != storage.root ||
        storage.manager.parent_path() != storage.root || storage.browsing == storage.manager ||
        storage.manager.filename() == "Default") {
        if (error) *error = "invalid browser storage layout";
        return false;
    }
    std::error_code directory_error;
    std::filesystem::create_directories(storage.root, directory_error);
    if (directory_error) { if (error) *error = directory_error.message(); return false; }
    default_downloads_root_ = storage.browsing / "Downloads";
    if (!download_directory_override_) downloads_root_ = default_downloads_root_;
    if (!records_db_.open(storage.database, error)) return false;
    // CEF download handles and Page IDs belong to this process. Old active
    // rows cannot be resumed or canceled and must not protect reused Page IDs.
    if (!records_db_.exec("UPDATE downloads SET state='interrupted' WHERE state IN ('in-progress','pending')", error)) return false;
    download_rows_.clear();
#if defined(_WIN32)
    CefMainArgs args(GetModuleHandle(nullptr));
#else
    CefMainArgs args(0, nullptr);
#endif
    app_ = new App();
    CefSettings settings;
    settings.no_sandbox = true;
    settings.windowless_rendering_enabled = true;
    settings.log_severity = std::getenv("OVERLAY_CEF_VERBOSE") ? LOGSEVERITY_VERBOSE : LOGSEVERITY_WARNING;
    // Keep DevTools available through the standard Chrome DevTools Protocol.
    // Creating a native DevTools window is unsafe for this no-activate overlay.
    settings.remote_debugging_port = 9222;
    CefString(&settings.log_file) = (storage.root / "cef.log").wstring();
    CefString(&settings.cache_path) = storage.root.wstring();
    CefString(&settings.root_cache_path) = storage.root.wstring();
#if defined(_WIN32)
    std::vector<wchar_t> executable_path(32768);
    const DWORD executable_path_length = GetModuleFileNameW(
        nullptr, executable_path.data(), static_cast<DWORD>(executable_path.size()));
    if (executable_path_length == 0 || executable_path_length >= executable_path.size()) {
        if (error) {
            *error = "Cannot resolve the executable path for CEF locale resources (Win32 " +
                     std::to_string(GetLastError()) + ")";
        }
        app_ = nullptr;
        return false;
    }
    const auto locales_path = std::filesystem::path(
                                  std::wstring(executable_path.data(), executable_path_length))
                                  .parent_path() /
                              L"Resources" / L"locales";
    std::error_code filesystem_error;
    if (!std::filesystem::is_directory(locales_path, filesystem_error)) {
        if (error) {
            *error = "CEF locale resources directory is unavailable";
        }
        app_ = nullptr;
        return false;
    }
    CefString(&settings.locales_dir_path) = locales_path.wstring();
#endif
    if (!CefInitialize(args, settings, app_, nullptr)) {
        if (error) *error = "CefInitialize failed";
        app_ = nullptr;
        return false;
    }
    initialized_ = true;
    if (storage.browsing.filename() == "Default") {
        browser_context_ = CefRequestContext::GetGlobalContext();
    } else {
        CefRequestContextSettings context_settings;
        CefString(&context_settings.cache_path) = storage.browsing.wstring();
        browser_context_ = CefRequestContext::CreateContext(context_settings, nullptr);
    }
    CefRequestContextSettings manager_settings;
    CefString(&manager_settings.cache_path) = storage.manager.wstring();
    host_context_ = CefRequestContext::CreateContext(manager_settings, nullptr);
    if (!browser_context_ || !host_context_) {
        if (error) *error = "CEF profile context creation failed";
        shutdown();
        return false;
    }
    {
        std::lock_guard lock(host_calls_mutex_);
        host_calls_stopping_ = false;
    }
    host_call_worker_ = std::thread([this] {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock(host_calls_mutex_);
                host_calls_ready_.wait(lock, [this] { return host_calls_stopping_ || !host_calls_.empty(); });
                if (host_calls_stopping_) return;
                task = std::move(host_calls_.front());
                host_calls_.pop_front();
            }
            task();
        }
    });
    return true;
}

bool CefRuntime::enqueue_host_call(std::function<void()> task) {
    {
        std::lock_guard lock(host_calls_mutex_);
        if (host_calls_stopping_ || host_calls_.size() >= 256) return false;
        host_calls_.push_back(std::move(task));
    }
    host_calls_ready_.notify_one();
    return true;
}

void CefRuntime::remove_client(Client* client) {
    clients_.erase(std::remove_if(clients_.begin(), clients_.end(),
        [client](const CefRefPtr<Client>& item) { return item.get() == client; }), clients_.end());
}

void CefRuntime::send_host_response(int64_t page_id, const std::string& payload) {
    for (const auto& client : clients_) {
        if (!client || client->page_id() != page_id || !client->browser()) continue;
        auto frame = client->browser()->GetMainFrame();
        if (!frame) return;
        auto reply = CefProcessMessage::Create(kHostResponseMessage);
        reply->GetArgumentList()->SetString(0, payload);
        frame->SendProcessMessage(PID_RENDERER, reply);
        return;
    }
}

bool CefRuntime::send_host_event(int64_t page_id, const std::string& payload) {
    for (const auto& client : clients_) {
        if (!client || client->page_id() != page_id || !client->browser()) continue;
        auto frame = client->browser()->GetMainFrame();
        if (!frame) return false;
        auto event = CefProcessMessage::Create(kHostEventMessage);
        event->GetArgumentList()->SetString(0, payload);
        frame->SendProcessMessage(PID_RENDERER, event);
        return true;
    }
    return false;
}

bool CefRuntime::register_plugin_resources(const std::string& id, const std::filesystem::path& root) {
    return register_plugin_origin(host_context_, id, root);
}

bool CefRuntime::create_page(const std::string& url, uint32_t width, uint32_t height,
                             CefFrameCallback callback, CefDomRegionsCallback dom_callback,
                             CefKeyboardFocusCallback focus_callback, CefImeRangeCallback ime_range_callback,
                             CefPopupCallback popup_callback,
                              int64_t* page_id, std::string* error, bool expose_host_api, CefHostCallCallback host_call,
                              CefHostApiPolicy host_api_policy) {
    if (!initialized_) {
        if (error) *error = "CEF is not initialized";
        return false;
    }
    CefWindowInfo window_info;
    window_info.SetAsWindowless(nullptr);
    window_info.shared_texture_enabled = true;
    // Let CEF schedule both the page and its popup compositor. With external
    // begin frames, a newly created popup can remain without its first frame
    // even while SendExternalBeginFrame is called for the browser.
    window_info.external_begin_frame_enabled = false;
    CefBrowserSettings browser_settings;
    browser_settings.windowless_frame_rate = static_cast<int>(windowless_frame_rate_);
    const auto request_context = expose_host_api ? host_context_ : browser_context_;
    const int64_t assigned_page_id = next_page_id_++;
    CefRefPtr<Client> client = new Client(assigned_page_id, width, height, std::move(callback),
                                          std::move(dom_callback), std::move(focus_callback), std::move(ime_range_callback),
                                           std::move(popup_callback),
                                           expose_host_api, std::move(host_call), std::move(host_api_policy), navigation_callback_, this);
    CefRefPtr<CefClient> client_base(static_cast<CefClient*>(client.get()));
    // CreateBrowser posts browser construction to the CEF UI queue. Keep the
    // client alive for that entire pending interval, including failures before
    // OnAfterCreated establishes browser_.
    clients_.push_back(client);
    if (!CefBrowserHost::CreateBrowser(window_info, client_base, url, browser_settings, nullptr, request_context)) {
        remove_client(client.get());
        if (error) *error = "CefBrowserHost::CreateBrowser failed";
        return false;
    }
    if (page_id) *page_id = assigned_page_id;
    return true;
}

bool CefRuntime::send_mouse_move(int64_t page_id, int x, int y, bool leave, int button) {
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) {
        CefMouseEvent event{}; event.x = x; event.y = y;
        if (!leave) {
            event.modifiers = button == 0 ? EVENTFLAG_LEFT_MOUSE_BUTTON :
                (button == 1 ? EVENTFLAG_RIGHT_MOUSE_BUTTON :
                 (button == 2 ? EVENTFLAG_MIDDLE_MOUSE_BUTTON : EVENTFLAG_NONE));
        }
        client->browser()->GetHost()->SendMouseMoveEvent(event, leave); return true;
    }
    return false;
}

bool CefRuntime::send_mouse_click(int64_t page_id, int x, int y, int button, bool mouse_up, int click_count) {
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) {
        CefMouseEvent event{}; event.x = x; event.y = y;
        if (!mouse_up) {
            event.modifiers = button == 0 ? EVENTFLAG_LEFT_MOUSE_BUTTON :
                (button == 1 ? EVENTFLAG_RIGHT_MOUSE_BUTTON :
                 (button == 2 ? EVENTFLAG_MIDDLE_MOUSE_BUTTON : EVENTFLAG_NONE));
        }
        const auto type = button == 1 ? MBT_RIGHT : (button == 2 ? MBT_MIDDLE : MBT_LEFT);
        client->browser()->GetHost()->SendMouseClickEvent(event, type, mouse_up, click_count); return true;
    }
    return false;
}

bool CefRuntime::send_mouse_wheel(int64_t page_id, int x, int y, int delta_x, int delta_y) {
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) {
        CefMouseEvent event{}; event.x = x; event.y = y;
        client->browser()->GetHost()->SendMouseWheelEvent(event, delta_x, delta_y); return true;
    }
    return false;
}

bool CefRuntime::set_focus(int64_t page_id, bool focused) {
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) {
        client->browser()->GetHost()->SetFocus(focused);
        return true;
    }
    return false;
}

bool CefRuntime::send_key_event(int64_t page_id, uint32_t virtual_key, uint32_t scan_code,
                                bool key_up, uint32_t modifiers, uint32_t character, bool is_system_key) {
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) {
        CefKeyEvent event{};
        event.type = character ? KEYEVENT_CHAR : (key_up ? KEYEVENT_KEYUP : KEYEVENT_RAWKEYDOWN);
        event.modifiers = modifiers;
        event.windows_key_code = static_cast<int>(character ? character : virtual_key);
        event.native_key_code = static_cast<int>(scan_code);
        event.character = static_cast<char16_t>(character);
        event.unmodified_character = static_cast<char16_t>(character);
        event.is_system_key = is_system_key;
        client->browser()->GetHost()->SendKeyEvent(event);
        return true;
    }
    return false;
}

bool CefRuntime::send_ime_composition(int64_t page_id, const std::string& text,
                                      int selection_start, int selection_end, bool commit) {
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) {
        auto host = client->browser()->GetHost();
        // The Windows IME owns the document caret. These ranges are only
        // meaningful inside the composition text, not document offsets.
        if (commit) host->ImeCommitText(CefString(text), CefRange::InvalidRange(), 0);
        else host->ImeSetComposition(CefString(text), {}, CefRange::InvalidRange(),
                                     CefRange(selection_start, selection_end));
        return true;
    }
    return false;
}

bool CefRuntime::paste_page(int64_t page_id) {
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) {
        const auto frame = client->browser()->GetFocusedFrame();
        if (!frame) return false;
        frame->Paste();
        return true;
    }
    return false;
}

bool CefRuntime::cancel_ime_composition(int64_t page_id) {
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) {
        client->browser()->GetHost()->ImeCancelComposition();
        return true;
    }
    return false;
}

bool CefRuntime::set_page_zoom(int64_t page_id, double level) {
    if (!std::isfinite(level) || level < -10 || level > 10) return false;
    for (const auto& client : clients_) if (client && client->page_id() == page_id && !client->close_requested()) {
        client->set_zoom(level);
        return true;
    }
    return false;
}

bool CefRuntime::resize_page(int64_t page_id, uint32_t width, uint32_t height) {
    if (!width || !height) return false;
    for (const auto& client : clients_) if (client && client->page_id() == page_id) {
        client->resize(width, height);
        return true;
    }
    return false;
}

bool CefRuntime::set_page_visible(int64_t page_id, bool visible) {
    for (const auto& client : clients_) if (client && client->page_id() == page_id) { client->set_visible(visible); return true; }
    return false;
}

bool CefRuntime::navigate_page(int64_t page_id, const std::string& url) {
    if (url.empty()) return false;
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) {
        client->browser()->GetMainFrame()->LoadURL(url);
        return true;
    }
    return false;
}
bool CefRuntime::go_back(int64_t page_id) {
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) { client->browser()->GoBack(); return true; }
    return false;
}
bool CefRuntime::go_forward(int64_t page_id) {
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) { client->browser()->GoForward(); return true; }
    return false;
}
bool CefRuntime::reload_page(int64_t page_id, bool ignore_cache) {
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) { if (ignore_cache) client->browser()->ReloadIgnoreCache(); else client->browser()->Reload(); return true; }
    return false;
}

bool CefRuntime::show_devtools(int64_t page_id, std::string* error) {
    if (!initialized_) { if (error) *error = "CEF is not initialized"; return false; }
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) {
        if (client->devtools_requested()) {
            client->set_devtools_requested(true);
            return true;
        }
        CefWindowInfo window_info;
        window_info.SetAsPopup(nullptr, "Overlay DevTools");
        CefBrowserSettings browser_settings;
        auto devtools_window_callback = [this](void* window, bool created) {
            if (!window) return;
            if (created) {
                if (std::find(devtools_windows_.begin(), devtools_windows_.end(), window) == devtools_windows_.end())
                    devtools_windows_.push_back(window);
                platform::set_window_capture_protection(window, capture_protected_, nullptr);
            } else {
                devtools_windows_.erase(std::remove(devtools_windows_.begin(), devtools_windows_.end(), window),
                                        devtools_windows_.end());
            }
        };
        CefRefPtr<CefClient> devtools_client = new DevToolsClient(client->devtools_state(), std::move(devtools_window_callback));
        client->set_devtools_client(devtools_client);
        client->browser()->GetHost()->ShowDevTools(window_info, devtools_client, browser_settings, CefPoint());
        client->set_devtools_requested(true);
        return true;
    }
    if (error) *error = "CEF page not found";
    return false;
}

bool CefRuntime::close_devtools(int64_t page_id, std::string* error) {
    if (!initialized_) { if (error) *error = "CEF is not initialized"; return false; }
    for (const auto& client : clients_) if (client && client->page_id() == page_id && client->browser()) {
        client->browser()->GetHost()->CloseDevTools();
        client->set_devtools_requested(false);
        return true;
    }
    if (error) *error = "CEF page not found";
    return false;
}

bool CefRuntime::query_page(int64_t page_id, PageStatus* status, std::string* error) const {
    if (!status) { if (error) *error = "status output is null"; return false; }
    for (const auto& client : clients_) if (client && client->page_id() == page_id) {
        status->page_id = page_id;
        status->browser_id = client->browser_id();
        status->browser_created = static_cast<bool>(client->browser());
        status->closing = client->close_requested();
        if (client->browser()) {
            auto browser = client->browser();
            status->zoom_level = browser->GetHost()->GetZoomLevel();
            status->loading = browser->IsLoading();
            status->devtools = client->devtools_requested() || browser->GetHost()->HasDevTools();
            auto frame = browser->GetMainFrame();
            if (frame) status->url = frame->GetURL().ToString();
        }
        status->renderer_crashed = client->renderer_crashed();
        return true;
    }
    if (error) *error = "CEF page not found";
    return false;
}

std::vector<CefRuntime::PageStatus> CefRuntime::list_pages() const {
    std::vector<PageStatus> pages;
    pages.reserve(clients_.size());
    for (const auto& client : clients_) {
        if (!client) continue;
        PageStatus status;
        status.page_id = client->page_id();
        status.browser_id = client->browser_id();
        status.browser_created = static_cast<bool>(client->browser());
        status.closing = client->close_requested();
        status.renderer_crashed = client->renderer_crashed();
        if (const auto browser = client->browser()) {
            status.loading = browser->IsLoading();
            status.devtools = client->devtools_requested() || browser->GetHost()->HasDevTools();
            if (const auto frame = browser->GetMainFrame()) status.url = frame->GetURL().ToString();
        }
        pages.push_back(std::move(status));
    }
    return pages;
}

bool CefRuntime::close_page(int64_t page_id, std::string* error) {
    if (!initialized_) {
        if (error) *error = "CEF is not initialized";
        return false;
    }
    for (const auto& client : clients_) {
        if (client && client->page_id() == page_id) {
            client->request_close();
            return true;
        }
    }
    if (error) *error = "CEF page not found";
    return false;
}

void CefRuntime::close_all_pages() {
    for (const auto& client : clients_) {
        if (client) client->request_close();
    }
}

void CefRuntime::pump() {
    if (initialized_) CefDoMessageLoopWork();
}

void CefRuntime::shutdown() {
    if (!initialized_) return;
    {
        std::lock_guard lock(host_calls_mutex_);
        host_calls_stopping_ = true;
        host_calls_.clear();
    }
    host_calls_ready_.notify_one();
    if (host_call_worker_.joinable()) host_call_worker_.join();
    close_all_pages();
    // Pending creates also need pumping: a null browser_ does not mean the
    // client has closed. Only OnBeforeClose removes a successfully queued one.
    for (int iteration = 0; iteration < 5000 && !clients_.empty(); ++iteration) {
        CefDoMessageLoopWork();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    clients_.clear();
    devtools_windows_.clear();
    host_context_ = nullptr;
    browser_context_ = nullptr;
    CefShutdown();
    initialized_ = false;
    app_ = nullptr;
}

}

#else

namespace overlay {
CefRuntime::CefRuntime() = default;
CefRuntime::~CefRuntime() = default;
int CefRuntime::execute_process(int, char**) { return -1; }
void CefRuntime::set_windowless_frame_rate(uint32_t frame_rate) { windowless_frame_rate_ = frame_rate ? frame_rate : 1; }
void CefRuntime::set_navigation_callback(CefNavigationCallback callback) { navigation_callback_ = std::move(callback); }
bool CefRuntime::set_capture_protection(bool enabled, std::string*) { capture_protected_ = enabled; return true; }
bool CefRuntime::initialize(const BrowserStoragePaths&, std::string* error) {
    if (error) *error = "CEF support is not compiled";
    return false;
}
bool CefRuntime::register_plugin_resources(const std::string&, const std::filesystem::path&) { return false; }
bool CefRuntime::create_page(const std::string&, uint32_t, uint32_t, CefFrameCallback, CefDomRegionsCallback,
                              CefKeyboardFocusCallback, CefImeRangeCallback, CefPopupCallback, int64_t*, std::string* error, bool, CefHostCallCallback, CefHostApiPolicy) {
    if (error) *error = "CEF support is not compiled";
    return false;
}
bool CefRuntime::close_page(int64_t, std::string* error) {
    if (error) *error = "CEF support is not compiled";
    return false;
}
void CefRuntime::close_all_pages() {}
void CefRuntime::pump() {}
bool CefRuntime::send_mouse_move(int64_t, int, int, bool, int) { return false; }
bool CefRuntime::send_mouse_click(int64_t, int, int, int, bool, int) { return false; }
bool CefRuntime::send_mouse_wheel(int64_t, int, int, int, int) { return false; }
bool CefRuntime::set_focus(int64_t, bool) { return false; }
bool CefRuntime::send_key_event(int64_t, uint32_t, uint32_t, bool, uint32_t, uint32_t, bool) { return false; }
bool CefRuntime::send_ime_composition(int64_t, const std::string&, int, int, bool) { return false; }
bool CefRuntime::paste_page(int64_t) { return false; }
bool CefRuntime::cancel_ime_composition(int64_t) { return false; }
bool CefRuntime::set_page_zoom(int64_t, double) { return false; }
bool CefRuntime::resize_page(int64_t, uint32_t, uint32_t) { return false; }
bool CefRuntime::set_page_visible(int64_t, bool) { return false; }
bool CefRuntime::navigate_page(int64_t, const std::string&) { return false; }
bool CefRuntime::go_back(int64_t) { return false; }
bool CefRuntime::go_forward(int64_t) { return false; }
bool CefRuntime::reload_page(int64_t, bool) { return false; }
bool CefRuntime::show_devtools(int64_t, std::string* error) { if (error) *error = "CEF support is not compiled"; return false; }
bool CefRuntime::close_devtools(int64_t, std::string* error) { if (error) *error = "CEF support is not compiled"; return false; }
bool CefRuntime::query_page(int64_t, PageStatus*, std::string* error) const { if (error) *error = "CEF support is not compiled"; return false; }
std::vector<CefRuntime::PageStatus> CefRuntime::list_pages() const { return {}; }
void CefRuntime::send_host_response(int64_t, const std::string&) {}
bool CefRuntime::send_host_event(int64_t, const std::string&) { return false; }
void CefRuntime::shutdown() {}
}

#endif
