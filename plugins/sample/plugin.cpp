#include <overlay/abi.h>

#include <cstring>
#include <cstddef>
#include <string>

namespace {

ovl_result ok() {
    return ovl_result{OVL_OK, {"", 0}};
}

ovl_result command(void*, const ovl_command_request*, ovl_command_response* response) {
    static constexpr char json[] = R"({"plugin":"sample","status":"ready"})";
    if (!response || response->size < sizeof(ovl_command_response)) {
        return {OVL_INVALID_ARGUMENT, {"invalid response", 16}};
    }
    response->code = OVL_OK;
    response->result_json = {json, static_cast<uint32_t>(std::strlen(json))};
    return ok();
}

ovl_result create_page(const ovl_plugin_context* context) {
    const size_t create_page_end = offsetof(ovl_host_api, create_page) + sizeof(context->host->create_page);
    if (context->host->size < create_page_end || !context->host->create_page) {
        return {OVL_UNSUPPORTED, {"host does not provide page creation", 35}};
    }
    if (!context->package_root.data || context->package_root.size == 0) {
        return {OVL_INVALID_ARGUMENT, {"plugin package root is unavailable", 34}};
    }
    std::string url = "file:///" + std::string(context->package_root.data, context->package_root.size) + "/page.html";
    for (char& character : url) {
        if (character == '\\') character = '/';
    }
    ovl_page_create_request request{
        sizeof(ovl_page_create_request), OVL_ABI_VERSION,
        {url.data(), static_cast<uint32_t>(url.size())}, 1280, 720, 0,
        0.0f, 0.0f, 100.0f, 1280.0f, 720.0f, 1.0f};
    ovl_page_create_response response{sizeof(ovl_page_create_response), OVL_ABI_VERSION, 0, 0, 0, 0};
    const auto created = context->host->create_page(context->host, &request, &response);
    if (created.code != OVL_OK) return created;
    const std::string args = "{\"view\":" + std::to_string(response.view) + ",\"key\":\"main\"}";
    constexpr char bind[] = "overlay.view.state.bind";
    ovl_string result{};
    const auto restored = context->host->query_json(context->host, {bind, sizeof(bind) - 1},
        {args.data(), static_cast<uint32_t>(args.size())}, &result);
    if (result.data) context->host->free_string(context->host, result);
    return restored;
}

void stop(void*) {}

}

extern "C" OVL_ABI_EXPORT ovl_result OVL_ABI_CALL overlay_plugin_entry(
    const ovl_plugin_context* context, void** plugin_state, ovl_plugin_stop_fn* stop_callback) {
    if (!context || context->version != OVL_ABI_VERSION || !context->host ||
        context->size < sizeof(ovl_plugin_context) || !plugin_state || !stop_callback) {
        return {OVL_VERSION_MISMATCH, {"invalid plugin context", 23}};
    }

    static constexpr char name[] = "sample.status";
    static constexpr char summary[] = "Return sample plugin status";
    static constexpr char input_schema[] = R"({"type":"object","properties":{},"additionalProperties":false})";
    static constexpr char output_schema[] = R"({"type":"object","required":["plugin","status"],"properties":{"plugin":{"const":"sample","description":"Sample plugin identity."},"status":{"const":"ready","description":"Plugin initialized and command available."}},"additionalProperties":false})";
    ovl_command_description description{
        sizeof(ovl_command_description), OVL_ABI_VERSION,
        {name, static_cast<uint32_t>(std::strlen(name))},
        {summary, static_cast<uint32_t>(std::strlen(summary))}, 0,
        {input_schema, sizeof(input_schema) - 1}, {output_schema, sizeof(output_schema) - 1}};
    ovl_plugin_registration registration = nullptr;
    const ovl_result result = context->host->register_command(
        context->host, &description, &command, nullptr, &registration);
    if (result.code != OVL_OK) return result;
    const ovl_result page_result = create_page(context);
    if (page_result.code != OVL_OK) {
        context->host->unregister(context->host, registration);
        return page_result;
    }
    *plugin_state = nullptr;
    *stop_callback = &stop;
    return ok();
}
