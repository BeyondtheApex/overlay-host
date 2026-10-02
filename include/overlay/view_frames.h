#pragma once
#include <overlay/control_plane.h>
#include <overlay/render_core.h>
#include <chrono>
#include <unordered_map>
namespace overlay {
// Main-thread command adapter. Owns request expiry and caller identity.
class ViewFrames final {
public:
    ViewFrames(ControlPlane& control, RenderCore& renderer);
    ~ViewFrames();
    void expire();
private:
    struct Request { ovl_id view; std::string owner; std::chrono::steady_clock::time_point created; };
    ControlPlane& control_;
    RenderCore& renderer_;
    std::unordered_map<uint64_t, Request> requests_;
    std::vector<CommandRegistry::RegistrationId> registrations_;
};
}
