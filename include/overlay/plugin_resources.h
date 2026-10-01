#pragma once
#include <filesystem>
#include <string>
#if defined(OVERLAY_WITH_CEF)
#include <include/cef_request_context.h>
#include <include/cef_resource_handler.h>
namespace overlay {
bool register_plugin_origin(CefRefPtr<CefRequestContext> context, const std::string& id,
                            const std::filesystem::path& root);
bool set_plugin_network_access(const std::string& id, const std::string& domain, bool enabled);
CefRefPtr<CefResourceHandler> create_plugin_network_request(const std::string& url,
                                                          CefRefPtr<CefRequestContext> context);
}
#endif
