#include <overlay/abi.h>
#include <windows.h>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>

namespace {
struct Loaded {
    HMODULE library{};
    void* state{};
    ovl_plugin_stop_fn stop{};
    ~Loaded() {
        if (stop) stop(state);
        if (library) FreeLibrary(library);
    }
};
void OVL_ABI_CALL stop(void* value) { delete static_cast<Loaded*>(value); }
}
extern "C" OVL_ABI_EXPORT ovl_result OVL_ABI_CALL overlay_plugin_entry(
    const ovl_plugin_context* context, void** state, ovl_plugin_stop_fn* stop_callback) {
    thread_local std::string error;
    if (!context || context->size < sizeof(*context) || !state || !stop_callback)
        return {OVL_INVALID_ARGUMENT, {"invalid plugin context",22}};
    try {
        auto loaded=std::make_unique<Loaded>();
        auto root=std::filesystem::u8path(std::string(context->package_root.data,context->package_root.size));
        // The upstream ggml-base DLL installs a process-wide /MD terminate
        // handler at load time but does not restore it on unload. Preserve the
        // host's handler before loading dependencies, so no pointer to an
        // unloaded backend remains in the shared CRT.
        auto previous=std::get_terminate();
        const auto directory=AddDllDirectory((root/"native").c_str());
        if(!directory)throw std::runtime_error("cannot register caption dependency directory");
        loaded->library=LoadLibraryExW((root/"native/captions_impl.dll").c_str(),nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        const auto load_error=GetLastError();
        RemoveDllDirectory(directory);
        std::set_terminate(previous);
        if(!loaded->library)throw std::runtime_error("caption implementation load failed: "+std::to_string(load_error));
        // Vulkan/driver dispatch can outlive a plugin's DLL references in this
        // shared process. A reload reproduced execution in vulkan-1.dll_unloaded.
        // Retain only the system loader until process exit; model, device and
        // backend objects still release normally when the plugin stops.
        HMODULE vulkan{};
        if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN,L"vulkan-1.dll",&vulkan))
            throw std::runtime_error("cannot retain Vulkan loader: "+std::to_string(GetLastError()));
        auto entry=reinterpret_cast<ovl_plugin_entry_fn>(GetProcAddress(loaded->library,"overlay_plugin_entry"));
        if(!entry)throw std::runtime_error("caption implementation entry is missing");
        const auto result=entry(context,&loaded->state,&loaded->stop);
        if(result.code!=OVL_OK){error=result.message.data?std::string(result.message.data,result.message.size):"plugin initialization failed";return {result.code,{error.data(),uint32_t(error.size())}};}
        *state=loaded.release();*stop_callback=stop;
        return {OVL_OK,{}};
    } catch(const std::exception& e){error=e.what();return {OVL_INTERNAL_ERROR,{error.data(),uint32_t(error.size())}};}
}
