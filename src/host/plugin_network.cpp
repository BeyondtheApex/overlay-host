#include <overlay/plugin_resources.h>
#include <include/cef_urlrequest.h>
#include <include/base/cef_callback.h>
#include <include/base/cef_bind.h>
#include <include/wrapper/cef_closure_task.h>
#include <algorithm>
#include <cstring>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

namespace overlay {
namespace {
// Same-origin streaming endpoint for the HTTPS hosts registered by a plugin.
// Requests have no ambient credentials and never follow a redirect to an
// unregistered host. Data stays in the browser process until the page reads it.
class NetworkResource final : public CefResourceHandler, public CefURLRequestClient {
public:
    NetworkResource(std::string url, CefRefPtr<CefRequestContext> context)
        : url_(std::move(url)), context_(context) {}
    bool Open(CefRefPtr<CefRequest> request, bool& handle, CefRefPtr<CefCallback> callback) override {
        handle = false;
        if (request->GetMethod() != "GET" && request->GetMethod() != "POST") return false;
        auto outgoing = CefRequest::Create();
        outgoing->SetURL(url_);
        outgoing->SetMethod(request->GetMethod());
        if (auto post = request->GetPostData()) outgoing->SetPostData(post);
        outgoing->SetFlags(UR_FLAG_STOP_ON_REDIRECT);
        for (const auto name : {"Content-Type", "Accept", "Cache-Control"}) {
            const auto value = request->GetHeaderByName(name);
            if (!value.empty()) outgoing->SetHeaderByName(name, value, true);
        }
        { std::lock_guard lock(mutex_); opened_ = callback; }
        CefPostTask(TID_IO, base::BindOnce([](CefRefPtr<NetworkResource> self, CefRefPtr<CefRequest> req) {
            if (self->canceled_) return;
            self->request_ = CefURLRequest::Create(req, self, self->context_);
            if (!self->request_) self->finish(ERR_FAILED);
        }, CefRefPtr<NetworkResource>(this), outgoing));
        return true;
    }
    void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t& length, CefString&) override {
        std::lock_guard lock(mutex_);
        response->SetStatus(status_);
        response->SetMimeType(mime_);
        response->SetHeaderMap(headers_);
        response->SetError(error_);
        length = -1;
    }
    bool Read(void* out, int count, int& read, CefRefPtr<CefResourceReadCallback> callback) override {
        std::lock_guard lock(mutex_);
        read = consume(out, count);
        if (read) return true;
        if (complete_) { read = error_ == ERR_NONE ? 0 : static_cast<int>(error_); return false; }
        destination_ = out; capacity_ = count; readable_ = callback;
        return true;
    }
    void Cancel() override {
        // CefResourceHandler::Cancel and all CefURLRequest callbacks use IO.
        canceled_ = true;
        { std::lock_guard lock(mutex_); opened_ = nullptr; readable_ = nullptr; chunks_.clear(); }
        if (request_) { auto request = std::exchange(request_, nullptr); request->Cancel(); }
    }
    void OnDownloadProgress(CefRefPtr<CefURLRequest> request, int64_t, int64_t) override { headers(request); }
    void OnUploadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
    void OnDownloadData(CefRefPtr<CefURLRequest> request, const void* data, size_t size) override {
        headers(request);
        CefRefPtr<CefResourceReadCallback> callback;
        int read = 0;
        {
            std::lock_guard lock(mutex_);
            const auto first = static_cast<const char*>(data);
            chunks_.emplace_back(first, first + size);
            if (readable_) { read = consume(destination_, capacity_); callback = std::exchange(readable_, nullptr); }
        }
        if (callback) callback->Continue(read);
    }
    void OnRequestComplete(CefRefPtr<CefURLRequest> request) override {
        headers(request);
        finish(request->GetRequestError());
        request_ = nullptr;
    }
    bool GetAuthCredentials(bool, const CefString&, int, const CefString&, const CefString&,
                            CefRefPtr<CefAuthCallback>) override { return false; }
private:
    int consume(void* out, int count) {
        if (chunks_.empty()) return 0;
        auto& chunk = chunks_.front();
        const auto size = std::min(static_cast<size_t>(count), chunk.size() - offset_);
        std::memcpy(out, chunk.data() + offset_, size);
        offset_ += size;
        if (offset_ == chunk.size()) { chunks_.pop_front(); offset_ = 0; }
        return static_cast<int>(size);
    }
    void headers(CefRefPtr<CefURLRequest> request) {
        const auto response = request->GetResponse();
        if (!response) return;
        CefRefPtr<CefCallback> callback;
        {
            std::lock_guard lock(mutex_);
            if (!opened_) return;
            status_ = response->GetStatus();
            // Redirect responses are terminal here; don't turn a Location
            // header into a navigation outside the registered endpoint.
            if (status_ >= 300 && status_ < 400) status_ = 502;
            mime_ = response->GetMimeType();
            // Preserve download progress without forwarding cookies, location,
            // or content encoding (CefURLRequest already decompresses bytes).
            if (response->GetHeaderByName("Content-Encoding").empty()) {
                const auto length = response->GetHeaderByName("Content-Length");
                if (!length.empty()) headers_.emplace("Content-Length", length);
            }
            callback = std::exchange(opened_, nullptr);
        }
        callback->Continue();
    }
    void finish(cef_errorcode_t error) {
        CefRefPtr<CefCallback> opened;
        CefRefPtr<CefResourceReadCallback> readable;
        {
            std::lock_guard lock(mutex_);
            complete_ = true; error_ = error;
            opened = std::exchange(opened_, nullptr);
            readable = std::exchange(readable_, nullptr);
        }
        if (opened) opened->Continue();
        if (readable) readable->Continue(error == ERR_NONE ? 0 : static_cast<int>(error));
    }
    std::string url_, mime_;
    CefRefPtr<CefRequestContext> context_;
    CefRefPtr<CefURLRequest> request_;
    std::mutex mutex_;
    CefRefPtr<CefCallback> opened_;
    CefRefPtr<CefResourceReadCallback> readable_;
    CefResponse::HeaderMap headers_;
    std::deque<std::vector<char>> chunks_;
    size_t offset_{};
    void* destination_{};
    int capacity_{}, status_{502};
    cef_errorcode_t error_{ERR_NONE};
    bool complete_{}, canceled_{};
    IMPLEMENT_REFCOUNTING(NetworkResource);
};
}
CefRefPtr<CefResourceHandler> create_plugin_network_request(const std::string& url,
                                                          CefRefPtr<CefRequestContext> context) {
    return new NetworkResource(url, context);
}
}
