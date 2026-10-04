#include <overlay/view_frames.h>
#include <overlay/base64.h>
#include <algorithm>
#include <nlohmann/json.hpp>
namespace overlay {
using json = nlohmann::json;
ViewFrames::ViewFrames(ControlPlane& control, RenderCore& renderer) : control_(control), renderer_(renderer) {
    registrations_.push_back(control.commands().register_command(
        {"overlay.view.frame.request", "Request a bounded asynchronous View thumbnail", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"maxHeight":{"type":"integer","description":"Maximum height in pixels for the requested View preview."},"maxWidth":{"type":"integer","description":"Maximum width in pixels for the requested View preview."},"view":{"type":"integer","description":"Live View ID returned by creation or runtime inventory.","minimum":0}},"required":["view"],"type":"object"})"},
        [this](const std::string& arguments) {
            expire();
            const auto value = json::parse(arguments);
            const auto view = value.at("view").get<ovl_id>();
            const auto scene = control_.scene().snapshot();
            const auto found = std::find_if(scene.views.begin(), scene.views.end(),
                [view](const auto& item) { return item.id == view; });
            if (found == scene.views.end()) return CommandResult{OVL_NOT_FOUND, {}, "View not found"};
            std::string error;
            const auto id = renderer_.request_surface_frame(found->surface, value.value("maxWidth", 640u),
                value.value("maxHeight", 360u), &error);
            if (!id) return CommandResult{OVL_BUSY, {}, error};
            requests_.emplace(id, Request{view, control_.current_caller(), std::chrono::steady_clock::now()});
            return CommandResult{OVL_OK, json{{"request", id}, {"view", view}}.dump(), {}};
        }, 0));
    for (const bool cancel : {false, true}) registrations_.push_back(control.commands().register_command(
        {cancel ? "overlay.view.frame.cancel" : "overlay.view.frame.poll", "Consume or cancel an owned thumbnail request", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"request":{"type":"integer","minimum":1,"description":"Request ID returned by overlay.view.frame.request; belongs to the calling plugin or client."}},"required":["request"],"type":"object"})"},
        [this, cancel](const std::string& arguments) {
            const auto id = json::parse(arguments).at("request").get<uint64_t>();
            const auto found = requests_.find(id);
            if (found == requests_.end() || found->second.owner != control_.current_caller())
                return CommandResult{OVL_NOT_FOUND, {}, "frame request not found"};
            if (cancel) {
                renderer_.cancel_surface_frame(id); requests_.erase(found);
                return CommandResult{OVL_OK, "true", {}};
            }
            RenderCore::SurfaceFrame frame;
            bool ready{}; std::string error;
            if (!renderer_.poll_surface_frame(id, frame, ready, &error)) {
                requests_.erase(found);
                return CommandResult{OVL_INTERNAL_ERROR, {}, error};
            }
            if (!ready) return CommandResult{OVL_OK, "{\"ready\":false}", {}};
            const auto view = found->second.view; requests_.erase(found);
            return CommandResult{OVL_OK, json{{"ready", true}, {"view", view}, {"width", frame.width},
                {"height", frame.height}, {"format", "BGRA8"}, {"data", base64_encode(frame.bgra)}}.dump(), {}};
        }, 0));
}
void ViewFrames::expire() {
    const auto now = std::chrono::steady_clock::now();
    for (auto it = requests_.begin(); it != requests_.end();) {
        if (now - it->second.created >= std::chrono::seconds(5)) {
            renderer_.cancel_surface_frame(it->first); it = requests_.erase(it);
        } else ++it;
    }
    renderer_.collect_surface_frames();
}
ViewFrames::~ViewFrames() {
    for (auto registration : registrations_) control_.commands().unregister(registration);
    for (const auto& [id, request] : requests_) renderer_.cancel_surface_frame(id);
}
}
