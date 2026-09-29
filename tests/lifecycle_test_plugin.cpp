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
    ovl_plugin_registration registration{};
    const ovl_result registered = context->host->register_command(context->host, &description,
        &blocking_command, nullptr, &registration);
    if (registered.code != OVL_OK) return registered;
    *state = nullptr;
    *stop_callback = [](void*) {};
    return ok();
}
