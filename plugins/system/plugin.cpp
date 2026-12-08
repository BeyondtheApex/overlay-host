#include "screenshot.h"
#include <overlay/abi.h>
#include <overlay/base64.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
using json = nlohmann::json;
ovl_string str(const std::string& value) { return {value.data(), static_cast<uint32_t>(value.size())}; }
std::string string(ovl_string value) { return value.data ? std::string(value.data, value.size) : std::string{}; }
struct HostError : std::runtime_error {
    uint32_t code;
    HostError(uint32_t code, const std::string& message) : std::runtime_error(message), code(code) {}
};
struct Plugin {
    const ovl_host_api* host;
    ovl_plugin_registration registration{};
    ~Plugin() { if (registration) host->unregister(host, registration); }
    json query(const std::string& name, const json& args) const {
        const auto input = args.dump();
        ovl_string output{};
        const auto result = host->query_json(host, str(name), str(input), &output);
        const auto error = string(result.message);
        const auto text = string(output);
        if (output.data) host->free_string(host, output);
        if (result.code != OVL_OK) throw HostError(result.code, error);
        return json::parse(text);
    }
    json capture(const json& args) const {
        const auto target = args.value("target", std::string{"cursor"});
        const auto capture = system_plugin::screenshot(target, args.value("maxImageDimension", 2048u));
        uint64_t buffer_id{};
        try {
            // Reuse the existing bounded binary transport. No screenshot ABI,
            // clipboard history round-trip, temporary file or background worker.
            constexpr size_t chunk_size = 256 * 1024;
            for (size_t offset = 0; offset < capture.png.size(); offset += chunk_size) {
                const auto end = std::min(capture.png.size(), offset + chunk_size);
                const auto base64 = overlay::base64_encode({capture.png.begin() + offset, capture.png.begin() + end});
                if (!buffer_id) buffer_id = query("overlay.buffer.create", {{"owner", "system"}, {"mimeType", "image/png"}, {"base64", base64}}).at("id").get<uint64_t>();
                else query("overlay.buffer.append", {{"id", buffer_id}, {"expectedSize", offset}, {"base64", base64}});
            }
            return {{"bufferIds", json::array({buffer_id})}, {"attachments", json::array({{{"kind", "image"}, {"name", "screenshot.png"}, {"mimeType", "image/png"},
                        {"bufferId", buffer_id}, {"consumeBuffer", true}}})},
                {"metadata", {{"source", "screen"}, {"target", target}, {"capturedAt", capture.captured_at},
                    {"x", capture.x}, {"y", capture.y}, {"sourceWidth", capture.source_width}, {"sourceHeight", capture.source_height},
                    {"width", capture.width}, {"height", capture.height}, {"hasImage", true},
                    {"resized", capture.width != capture.source_width || capture.height != capture.source_height}, {"bytes", capture.png.size()}}}};
        } catch (...) {
            if (buffer_id) try { query("overlay.buffer.release", {{"id", buffer_id}}); } catch (...) {}
            throw;
        }
    }
};

ovl_result OVL_ABI_CALL command(void* state, const ovl_command_request* request, ovl_command_response* response) {
    thread_local std::string result, error;
    if (!state || !request || request->size < sizeof(*request) || request->version != OVL_ABI_VERSION ||
        !response || response->size < sizeof(*response) || response->version != OVL_ABI_VERSION)
        return {OVL_INVALID_ARGUMENT, {"Invalid screenshot request", 26}};
    response->result_json = {}; response->error_message = {};
    uint32_t code = OVL_INTERNAL_ERROR;
    try {
        result = static_cast<Plugin*>(state)->capture(json::parse(string(request->arguments_json))).dump();
        response->code = OVL_OK; response->result_json = str(result);
        return {OVL_OK, {}};
    } catch (const HostError& e) { code = e.code; error = e.what(); }
      catch (const json::exception& e) { code = OVL_INVALID_ARGUMENT; error = e.what(); }
      catch (const std::invalid_argument& e) { code = OVL_INVALID_ARGUMENT; error = e.what(); }
      catch (const std::exception& e) { error = e.what(); }
      catch (...) { error = "Native screenshot failed"; }
    response->code = code; response->error_message = str(error);
    return {code, str(error)};
}
void OVL_ABI_CALL stop(void* state) { delete static_cast<Plugin*>(state); }
}

extern "C" OVL_ABI_EXPORT ovl_result OVL_ABI_CALL overlay_plugin_entry(
    const ovl_plugin_context* context, void** state, ovl_plugin_stop_fn* stop_callback) {
    if (!context || context->size < sizeof(*context) || context->version != OVL_ABI_VERSION || !context->host ||
        context->host->size < offsetof(ovl_host_api, free_string) + sizeof(context->host->free_string) ||
        context->host->version != OVL_ABI_VERSION || !context->host->register_command || !context->host->unregister ||
        !context->host->query_json || !context->host->free_string || !state || !stop_callback)
        return {OVL_VERSION_MISMATCH, {"Invalid system plugin context", 29}};
    thread_local std::string error;
    try {
        auto plugin = std::make_unique<Plugin>(context->host);
        const std::string name = "system.screenshot", category = "系统能力";
        const std::string summary = "静默截屏并返回可交给 ACP 的 PNG 附件（不修改剪贴板）";
        const std::string input = R"({"type":"object","properties":{"target":{"type":"string","enum":["cursor","primary","desktop","foreground"],"default":"cursor","description":"cursor captures the monitor under the pointer; primary captures the primary monitor; desktop captures all monitors; foreground captures the visible bounds of the active window."},"maxImageDimension":{"type":"integer","minimum":256,"maximum":4096,"default":2048,"description":"Maximum PNG edge in pixels; larger captures are downscaled with their aspect ratio preserved."}},"additionalProperties":false})";
        const std::string output = R"({"type":"object","required":["attachments","metadata","bufferIds"],"properties":{"attachments":{"type":"array","minItems":1,"maxItems":1,"description":"Standard ACP image attachment. Pass to acp.prompt to transfer ownership, or release bufferId when abandoned.","items":{"type":"object","required":["kind","name","mimeType","bufferId","consumeBuffer"],"properties":{"kind":{"const":"image"},"name":{"const":"screenshot.png"},"mimeType":{"const":"image/png"},"bufferId":{"type":"integer","minimum":1},"consumeBuffer":{"const":true}},"additionalProperties":false}},"metadata":{"type":"object","required":["source","target","capturedAt","x","y","sourceWidth","sourceHeight","width","height","hasImage","resized","bytes"],"properties":{"source":{"const":"screen"},"target":{"enum":["cursor","primary","desktop","foreground"]},"capturedAt":{"type":"integer"},"x":{"type":"integer"},"y":{"type":"integer"},"sourceWidth":{"type":"integer","minimum":1},"sourceHeight":{"type":"integer","minimum":1},"width":{"type":"integer","minimum":1,"maximum":4096},"height":{"type":"integer","minimum":1,"maximum":4096},"hasImage":{"const":true},"resized":{"type":"boolean"},"bytes":{"type":"integer","minimum":1,"maximum":8388608}},"additionalProperties":false},"bufferIds":{"type":"array","description":"Owned shared-buffer IDs for explicit cleanup if a later command rejects the transfer.","items":{"type":"integer","minimum":1}}},"additionalProperties":false})";
        ovl_command_description description{sizeof(description), OVL_ABI_VERSION, str(name), str(summary), 0,
            str(input), str(output), OVL_COMMAND_NO_TOOL, str(category)};
        const auto registered = context->host->register_command(context->host, &description, &command, plugin.get(), &plugin->registration);
        if (registered.code != OVL_OK) { error = string(registered.message); return {registered.code, str(error)}; }
        *stop_callback = &stop; *state = plugin.release();
        return {OVL_OK, {}};
    } catch (const std::exception& e) { error = e.what(); return {OVL_INTERNAL_ERROR, str(error)}; }
      catch (...) { return {OVL_INTERNAL_ERROR, {"System plugin initialization failed", 35}}; }
}
