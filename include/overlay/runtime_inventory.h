#pragma once

#include <overlay/abi.h>
#include <string>
#include <unordered_map>

namespace overlay {
class ControlPlane;
class CefRuntime;
class PluginPages;

// Read-only projection of the host's existing Page, View and runtime owners.
void register_runtime_inventory(ControlPlane&, CefRuntime&, PluginPages&,
    const std::unordered_map<ovl_id, std::string>& page_owners,
    const std::unordered_map<uint64_t, ovl_id>& tab_pages,
    const std::unordered_map<ovl_id, ovl_id>& page_views,
    const std::unordered_map<ovl_id, ovl_id>& surface_pages,
    const std::unordered_map<ovl_id, ovl_id>& view_pages);
}
