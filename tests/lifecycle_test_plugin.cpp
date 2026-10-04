#include <overlay/abi.h>

#include <chrono>
#include <cstring>
#include <thread>

namespace {

ovl_result ok() { return {OVL_OK, {"", 0}}; }

ovl_result OVL_ABI_CALL blocking_command(void*, const ovl_command_request*, ovl_command_response* response) {
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    static constexpr char payload[] = R"({"finished":true})";
    response->code = OVL_OK;
    response->result_json = {payload, static_cast<uint32_t>(std::strlen(payload))};
    return ok();
}

} // namespace

extern "C" OVL_ABI_EXPORT ovl_result OVL_ABI_CALL overlay_plugin_entry(
    const ovl_plugin_context* context, void** state, ovl_plugin_stop_fn* stop_callback) {
    if (!context || !state || !stop_callback || !context->host) return {OVL_INVALID_ARGUMENT, {"invalid context", 15}};
    static constexpr char name[] = "lifecycle.block";
    static constexpr char summary[] = "Block briefly to exercise unload safety";
    ovl_command_description description{sizeof(description), OVL_ABI_VERSION,
        {name, static_cast<uint32_t>(std::strlen(name))}, {summary, static_cast<uint32_t>(std::strlen(summary))}, 0};
    static constexpr char input_schema[] = R"({"type":"object","additionalProperties":false})";
    static constexpr char output_schema[] = R"({"type":"object","required":["finished"],"properties":{"finished":{"type":"boolean"}},"additionalProperties":false})";
    description.input_schema_json = {input_schema, sizeof(input_schema)-1};
    description.output_schema_json = {output_schema, sizeof(output_schema)-1};
    ovl_plugin_registration registration{};
    const ovl_result registered = context->host->register_command(context->host, &description,
        &blocking_command, nullptr, &registration);
    if (registered.code != OVL_OK) return registered;
    static constexpr char node_name[] = "lifecycle-orphan";
    ovl_node_create_request node_request{sizeof(node_request), OVL_ABI_VERSION, 0,
        {node_name, static_cast<uint32_t>(std::strlen(node_name))}};
    ovl_node_create_response node_response{sizeof(node_response), OVL_ABI_VERSION, 0};
    const ovl_result created = context->host->create_node(context->host, &node_request, &node_response);
    if (created.code != OVL_OK) return created;
    *state = nullptr;
    *stop_callback = [](void*) {};
    return ok();
}
