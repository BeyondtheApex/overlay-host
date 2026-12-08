#include <overlay/control_plane.h>
#include <overlay/focus_controller.h>
#include <overlay/input_router.h>
#include <overlay/runtime_settings.h>
#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <overlay/render_core.h>
#include <overlay/direct_composition_output.h>
#include <overlay/surface_window.h>
#endif

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <atomic>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <thread>
#include <vector>

int main() try {
#if defined(_WIN32)
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    {
        overlay::Scene scene;
        const auto surface = scene.create_surface("shared", 32, 32);
        const auto desktop = scene.create_output("desktop.overlay", 64, 64, true);
        const auto native = scene.create_output("native.window", 64, 64, false);
        const auto parent = scene.create_node(0);
        const auto first = scene.create_view(scene.create_node(parent), surface);
        const auto second = scene.create_view(scene.create_node(0), surface);
        auto revision = [&](ovl_id output) {
            const auto snapshot = scene.snapshot();
            return std::ranges::find(snapshot.outputs, output, &overlay::Output::id)->surface_revision;
        };
        assert(scene.bind_view_output(first, native));
        assert(scene.update_surface(surface, 32, 32, 1));
        assert(revision(native) && !revision(desktop));
        assert(scene.bind_view_output(second, desktop));
        assert(scene.update_surface(surface, 32, 32, 2));
        const auto shared = revision(desktop);
        assert(shared == revision(native));
        assert(scene.update_view(second, 1.0f, true, false));
        assert(scene.update_surface(surface, 32, 32, 3));
        assert(revision(desktop) == shared && revision(native) > shared);
        auto layout = [&](ovl_id output) {
            const auto snapshot = scene.snapshot();
            return std::ranges::find(snapshot.outputs, output, &overlay::Output::id)->layout_revision;
        };
        const auto idle_desktop = layout(desktop), previous_native = layout(native);
        assert(scene.update_node(parent, overlay::Transform::identity(), 0, false));
        assert(layout(desktop) == idle_desktop && layout(native) > previous_native);
        auto hidden = revision(native);
        assert(scene.update_surface(surface, 32, 32, 4));
        assert(revision(native) == hidden && revision(desktop) == shared);
        assert(scene.update_node(parent, overlay::Transform::identity(), 0, true));
        const auto before_move = layout(native);
        assert(scene.bind_view_output(first, desktop));
        assert(layout(native) > before_move && layout(desktop) > idle_desktop);
        const auto after_move = layout(native);
        assert(scene.destroy(first));
        assert(layout(native) == after_move && layout(desktop) > after_move);
    }
    {
        overlay::Scene scene;
        const auto owner_node = scene.create_node(0);
        const auto surface = scene.create_surface("edge-layout-test", 640, 480);
        const auto owner = scene.create_view(owner_node, surface);
        const auto child_node = scene.create_node(owner_node);
        const auto child = scene.create_view(child_node, surface);
        auto transform = overlay::Transform::identity();
        transform.matrix[0] = 640; transform.matrix[5] = 480;
        assert(scene.update_node(owner_node, transform, 0, true));
        assert(!scene.set_view_overlay_parent(child, owner, overlay::ViewEdgeLayout{0, 0, false}));
        assert(!scene.set_view_overlay_parent(child, 0, overlay::ViewEdgeLayout{52, 0, false}));
        assert(scene.set_view_overlay_parent(child, owner, overlay::ViewEdgeLayout{52, 4, false}));
        for (const auto size : {std::pair{640.f, 480.f}, std::pair{320.f, 900.f}, std::pair{1200.f, 200.f}}) {
            // A rotated owner still keeps an undistorted 52-unit toolbar.
            transform.matrix[0] = 0; transform.matrix[1] = size.first;
            transform.matrix[4] = -size.second; transform.matrix[5] = 0;
            assert(scene.update_node(owner_node, transform, 0, true));
            const auto snap = scene.snapshot();
            const auto node = std::find_if(snap.nodes.begin(), snap.nodes.end(), [child_node](const auto& n) { return n.id == child_node; });
            const auto view = std::find_if(snap.views.begin(), snap.views.end(), [child](const auto& v) { return v.id == child; });
            assert(std::abs(node->local_transform.matrix[0] - 1.f) < 1e-5f);
            assert(std::abs(node->local_transform.matrix[5] * size.second - 52.f) < 1e-4f);
            assert(std::abs(node->local_transform.matrix[13] * size.second - size.second / 2 - 30.f) < 1e-4f);
            assert(view->layout_width == static_cast<uint32_t>(size.first) && view->layout_height == 52);
        }
        assert(scene.set_view_overlay_parent(child, owner, overlay::ViewEdgeLayout{44, 0, true}));
        const auto data = nlohmann::json::parse(scene.to_json());
        const auto node = std::find_if(data["nodes"].begin(), data["nodes"].end(), [child_node](const auto& n) { return n["id"] == child_node; });
        assert(node->at("matrix")[13].get<float>() < -.5f);
        assert(scene.set_view_overlay_parent(child, 0));
        for (const auto& v : scene.snapshot().views) if (v.id == child) assert(!v.edge_layout);
        assert(scene.destroy(owner_node));
        assert(scene.snapshot().views.empty());
    }
    {
        overlay::Scene scene;
        const auto camera_node = scene.create_node(0, "clip-camera");
        const auto camera = scene.create_camera(camera_node, overlay::ProjectionKind::Orthographic, 1);
        assert(scene.update_camera(camera, overlay::ProjectionKind::Orthographic, 1, 100, 1, .01f, 1000));
        const auto surface = scene.create_surface("clip-test", 100, 100);
        const auto node = scene.create_node(camera_node, "full-output-view");
        auto transform = overlay::Transform::identity();
        transform.matrix[0] = transform.matrix[5] = 100;
        transform.matrix[14] = 100;
        assert(scene.update_node(node, transform, 0, true));
        const auto view = scene.create_view(node, surface);
        const auto output = scene.create_output("desktop.overlay", 100, 100, true, camera);
        assert(scene.bind_view_output(view, output));
        assert(scene.update_view(view, 1, true, true, true));
        assert(scene.set_output_clip(output, {{.205f, .105f, .895f, .805f}}));
        assert(scene.pick(camera, 21, 11, 100, 100, output)->view == view);
        for (auto p : {std::pair{20, 50}, {89, 50}, {50, 10}, {50, 80}, {-1, 50}, {100, 50}}) {
            assert(!scene.pick(camera, p.first, p.second, 100, 100, output));
            assert(!scene.output_contains(output, p.first, p.second));
        }
        const auto auxiliary = scene.create_view(node, surface);
        assert(scene.bind_view_output(auxiliary, output));
        assert(scene.set_view_overlay_parent(auxiliary, view));
        assert(!scene.pick(camera, 20, 50, 100, 100, output));
        assert(!scene.set_output_clip(output, {{.9f, 0, .1f, 1}}));
        assert(scene.resize_output(output, 200, 200));
        assert(!scene.output_contains(output, 40, 100));
        assert(scene.output_contains(output, 41, 100));
        assert(scene.set_output_clip(output, {}));
        assert(scene.output_contains(output, 0, 0));
    }
    overlay::ControlPlane control;
    {
        // Replay call-site arguments against schemas from the real command
        // owners. A fresh generic registry must not know built-in contracts.
        overlay::CommandRegistry contracts;
        const auto registered = control.commands().list();
        const std::vector<std::pair<std::string, std::string>> calls{
            {"overlay.hotkey.default.register", R"({"id":"fixture","name":"Toggle mode","key":32,"modifiers":2,"mode":"press","steps":[{"command":"overlay.status"}]})"},
            {"overlay.page.attach", R"({"page":1,"output":3,"width":950.5,"height":160,"order":2147483647})"},
            {"overlay.page.consumer.create", R"({"page":1,"output":3})"},
            {"overlay.scene.node.update", R"({"id":1,"position":[0,1,2],"scale":[1,2,3]})"},
            {"overlay.scene.node.batch", R"({"updates":[{"id":1,"rotation":[0,0,1]}]})"},
            {"overlay.scene.node.children", R"({"parent":0})"},
            {"overlay.scene.view.bind", R"({"view":1,"node":2,"surface":3})"},
            {"overlay.scene.camera.create", R"({"node":1})"},
            {"overlay.scene.pick", R"({"camera":1,"x":20,"y":40,"width":800,"height":600})"},
            {"overlay.hotkey.import", R"({"version":1,"revision":2,"expectedRevision":2,"overrides":{}})"},
            {"overlay.package.enable", R"({"id":"fixture","version":"1.0","scope":"profile"})"}
        };
        for (const auto& [name, arguments] : calls) {
            const auto owner = std::find_if(registered.begin(), registered.end(),
                [&](const auto& command) { return command.name == name; });
            assert(owner != registered.end());
            assert(owner->input_schema_json != "{}");
            assert(contracts.register_command(*owner,
                [](const std::string&) { return overlay::CommandResult{OVL_OK, "{}", {}}; }, 0));
            const auto result = contracts.execute(name, arguments);
            if (result.code != OVL_OK) std::cerr << name << ": " << result.error << '\n';
            assert(result.code == OVL_OK);
        }
        assert(contracts.execute("overlay.page.attach", R"({"page":1})").code == OVL_INVALID_ARGUMENT);
        assert(contracts.execute("overlay.scene.node.batch", R"({"updates":[{"id":1,"scale":[1,2]}]})").code == OVL_INVALID_ARGUMENT);
        assert(contracts.execute("overlay.hotkey.default.register", R"({"id":"missing-key"})").code == OVL_INVALID_ARGUMENT);
    }
    {
        overlay::CommandRegistry independent;
        // Even familiar names carry no host-invented schema. The plugin can
        // change its contract on reload without changing host code.
        const auto echo = [](const std::string& args) { return overlay::CommandResult{OVL_OK, args, {}}; };
        const auto legacy = independent.register_command({"markdown-container.show", "Legacy plugin", 0}, echo, 1);
        assert(legacy);
        assert(independent.execute("markdown-container.show", R"({"pluginSpecific":42})").code == OVL_OK);
        assert(independent.list().front().input_schema_json == "{}");
        assert(independent.unregister(legacy));
        const std::string supplied = R"({"type":"object","required":["pluginSpecific"],"properties":{"pluginSpecific":{"type":"integer"}},"additionalProperties":false})";
        assert(independent.register_command({"markdown-container.show", "Updated plugin", 0, {}, {}, {}, {}, supplied}, echo, 1));
        assert(independent.list().front().input_schema_json == supplied);
        assert(independent.execute("markdown-container.show", R"({"pluginSpecific":42})").code == OVL_OK);
        assert(independent.execute("markdown-container.show", R"({"markdown":"old contract"})").code == OVL_INVALID_ARGUMENT);
    }
    const auto status = control.execute("overlay.status", "{}");
    assert(status.code == OVL_OK);
    for (const auto& command : control.commands().list()) {
        assert(!command.input_schema_json.empty());
        assert(nlohmann::json::parse(command.input_schema_json).is_object());
        if (!command.name.starts_with("overlay.ime."))
            assert(command.input_schema_json != "{}");
    }
    {
        const auto registration = control.commands().register_command(
            {"test.schema", "Schema validation regression", 0, {}, {}, {}, {},
             R"({"type":"object","required":["value"],"properties":{"value":{"type":"integer","minimum":1,"maximum":3}},"additionalProperties":false})"},
            [](const std::string&) { return overlay::CommandResult{OVL_OK, R"({"accepted":true})", {}}; }, 0);
        assert(registration != 0);
        assert(control.execute("test.schema", R"({"value":2})").code == OVL_OK);
        assert(control.execute("test.schema", R"({})").code == OVL_INVALID_ARGUMENT);
        assert(control.execute("test.schema", R"({"value":9})").code == OVL_INVALID_ARGUMENT);
        assert(control.execute("test.schema", R"({"value":2,"extra":true})").code == OVL_INVALID_ARGUMENT);
        assert(control.commands().unregister(registration));

        const auto legacy = control.commands().register_command(
            {"test.legacy", "Legacy command without a declared schema", 0},
            [](const std::string& arguments) { return overlay::CommandResult{OVL_OK, arguments, {}}; }, 0);
        assert(legacy != 0);
        // The generated compatibility schema is permissive, but valid and
        // visible to command discovery/MCP.
        const auto listed = control.commands().list();
        const auto found_legacy = std::find_if(listed.begin(), listed.end(),
            [](const auto& command) { return command.name == "test.legacy"; });
        assert(found_legacy != listed.end() && found_legacy->input_schema_json == "{}");
        assert(control.execute("test.legacy", R"({"anything":[1,true]})").code == OVL_OK);
        assert(control.commands().unregister(legacy));
        const auto complex = control.commands().register_command(
            {"test.complex", "Draft 7", 0, {}, {}, {}, {},
             R"({"type":"object","required":["value"],"properties":{"value":{"type":["string","null"],"minLength":2},"numbers":{"type":"array","maxItems":2}},"additionalProperties":{"type":"integer"}})",
             R"({"type":"object","required":["accepted"]})"},
            [](const std::string&) { return overlay::CommandResult{OVL_OK, R"({"accepted":true})", {}}; }, 0);
        assert(complex);
        assert(control.execute("test.complex", R"({"value":null,"extra":2})").code == OVL_OK);
        assert(control.execute("test.complex", R"({"value":"a"})").code == OVL_INVALID_ARGUMENT);
        assert(control.execute("test.complex", R"({"value":null,"extra":"wrong"})").code == OVL_INVALID_ARGUMENT);
        assert(control.execute("test.complex", R"({"value":null,"numbers":[1,2,3]})").code == OVL_INVALID_ARGUMENT);
        assert(!control.commands().register_command({"test.invalid", "", 0, {}, {}, {}, {}, "{"},
            [](const std::string&) { return overlay::CommandResult{}; }, 0));
        const auto output = control.commands().register_command({"test.output", "", 0, {}, {}, {}, {}, "", R"({"type":"object"})"},
            [](const std::string&) { return overlay::CommandResult{OVL_OK, "42", {}}; }, 0);
        assert(output && control.execute("test.output", "{}").code == OVL_INTERNAL_ERROR);

    }
    {
        overlay::EventBus events;
        std::atomic<int> delivered{0};
        const auto subscription = events.subscribe([&](const overlay::Event&) {
            ++delivered;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }, 2);
        const auto started = std::chrono::steady_clock::now();
        for (int index = 0; index < 100; ++index) events.publish("test", "{}");
        const auto elapsed = std::chrono::steady_clock::now() - started;
        assert(elapsed < std::chrono::milliseconds(100));
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        assert(events.dropped(subscription) > 0);
        events.unsubscribe(subscription);
    }
    {
        const auto created_buffer = control.execute("overlay.buffer.create", R"({"owner":"test","mimeType":"text/plain","base64":"aGVsbG8="})");
        assert(created_buffer.code == OVL_OK);
        const uint64_t buffer_id = nlohmann::json::parse(created_buffer.json).at("id").get<uint64_t>();
        const auto read_buffer = control.execute("overlay.buffer.read", nlohmann::json{{"id", buffer_id}, {"offset", 1}, {"length", 3}}.dump());
        assert(read_buffer.code == OVL_OK);
        assert(nlohmann::json::parse(read_buffer.json).at("base64") == "ZWxs");
        const auto appended=control.execute("overlay.buffer.append",nlohmann::json{{"id",buffer_id},{"expectedSize",5},{"base64","IQ=="}}.dump());
        assert(appended.code==OVL_OK && nlohmann::json::parse(appended.json).at("size")==6);
        assert(nlohmann::json::parse(appended.json).at("generation")==2);
        assert(control.execute("overlay.buffer.append",nlohmann::json{{"id",buffer_id},{"expectedSize",5},{"base64","IQ=="}}.dump()).code!=OVL_OK);
        assert(control.execute("overlay.buffer.release", nlohmann::json{{"id", buffer_id}}.dump()).code == OVL_OK);
        assert(control.execute("overlay.buffer.query", nlohmann::json{{"id", buffer_id}}.dump()).code == OVL_INVALID_ARGUMENT);
        assert(control.execute("overlay.buffer.release", nlohmann::json{{"ids",{buffer_id}},{"ignoreMissing",true}}.dump()).code == OVL_OK);
        assert(control.execute("overlay.buffer.release", R"({"ids":[]})").code == OVL_OK);
        assert(control.execute("overlay.buffer.release", R"({"id":1,"ids":[]})").code == OVL_INVALID_ARGUMENT);
        const auto next=nlohmann::json::parse(control.execute("overlay.buffer.create",R"({"owner":"test","base64":"QQ=="})").json).at("id");
        assert(control.execute("overlay.buffer.release",nlohmann::json{{"ids",{buffer_id,next}},{"ignoreMissing",true}}.dump()).code==OVL_OK);
        assert(!control.shared_buffers().query(next.get<uint64_t>()));
    }
    control.begin_frame();
    const uint64_t initial_generation = control.scene().generation();
    control.frame_applied(initial_generation);
    control.frame_ready(initial_generation);
    control.frame_presented(initial_generation);
    const auto frame_status = nlohmann::json::parse(control.execute("overlay.frame.status", "{}").json);
    assert(frame_status.at("phase") == "presented");
    assert(frame_status.at("presentedGeneration") == initial_generation);
    const auto node = control.scene().create_node(0);
    const auto surface = control.scene().create_surface("test", 640, 480);
    const auto view = control.scene().create_view(node, surface);
    assert(node != 0 && surface != 0 && view != 0);
    const uint64_t structural_generation = control.scene().generation();
    assert(control.scene().update_surface(surface, 640, 480, 1));
    assert(control.scene().generation() == structural_generation);
    const auto camera_node = control.scene().create_node(0, "camera");
    const auto camera = control.scene().create_camera(
        camera_node, overlay::ProjectionKind::Orthographic, 16.0f / 9.0f);
    assert(camera != 0);
    const auto orthographic = control.scene().snapshot().cameras.front().projection_matrix();
    assert(orthographic[0] > 0.0f && orthographic[5] > 0.0f && orthographic[15] == 1.0f);
    assert(control.scene().update_camera(camera, overlay::ProjectionKind::Perspective,
        1.0f, 10.0f, 16.0f / 9.0f, 0.1f, 100.0f));
    const auto perspective = control.scene().snapshot().cameras.front().projection_matrix();
    assert(perspective[11] == 1.0f && perspective[15] == 0.0f);
    assert(!control.scene().update_camera(camera, overlay::ProjectionKind::Perspective,
        4.0f, 10.0f, 16.0f / 9.0f, 0.1f, 100.0f));
#if defined(_WIN32)
    {
        overlay::RenderCore renderer;
        std::string render_error;
        if (!renderer.initialize(64, 64, &render_error)) {
            std::cerr << "RenderCore initialization failed: " << render_error << "\n";
            assert(false);
        }
        assert(renderer.render(control.scene().snapshot(), camera, &render_error));
        const auto window_output = control.scene().create_output("native.window", 64, 64, false, camera);
        const auto overlay_output = control.scene().create_output("desktop.overlay", 64, 64, true, camera);
        assert(window_output != 0 && overlay_output != 0);
        assert(renderer.render(control.scene().snapshot(), camera, window_output, &render_error));
        assert(renderer.render(control.scene().snapshot(), camera, overlay_output, &render_error));
        overlay::platform::SurfaceWindow window;
        overlay::platform::DirectCompositionOutput composition;
        if (!window.create(L"Resize regression", 0, 0, 64, 64) ||
            !composition.initialize(window.native_handle(), renderer, 64, 64, &render_error)) {
            std::cerr << "resize regression setup failed: " << render_error << '\n';
            return 1;
        }
        for (const auto size : {96u, 64u, 128u}) {
            if (!composition.begin_frame(renderer, &render_error) ||
                !renderer.render(control.scene().snapshot(), camera, window_output, &render_error) ||
                !composition.present(&render_error)) {
                std::cerr << "resize regression render failed: " << render_error << '\n';
                return 1;
            }
            if (!composition.resize(renderer, size, size, &render_error)) {
                std::cerr << "rendered swapchain could not be resized: " << render_error << '\n';
                return 1;
            }
        }
    }
#endif
    auto pick_transform = overlay::Transform::identity();
    pick_transform.matrix[14] = 100.0f;
    assert(control.scene().update_node(node, pick_transform, 0, true));
    const auto hit = control.scene().pick(camera, 320.0f, 240.0f, 640, 480);
    assert(hit && hit->view == view);
    // A later view at the same order and depth is drawn on top of the earlier
    // one and must receive the corresponding pointer hit.
    const auto upper_node = control.scene().create_node(0);
    const auto upper_surface = control.scene().create_surface("test-upper", 640, 480);
    const auto upper_view = control.scene().create_view(upper_node, upper_surface);
    assert(upper_node && upper_surface && upper_view);
    assert(control.scene().update_node(upper_node, pick_transform, 0, true));
    const auto upper_hit = control.scene().pick(camera, 320.0f, 240.0f, 640, 480);
    assert(upper_hit && upper_hit->view == upper_view);
    assert(control.scene().update_node(node, pick_transform, 0, false));
    assert(control.scene().update_node(upper_node, pick_transform, 0, false));
    assert(!control.scene().pick(camera, 320.0f, 240.0f, 640, 480));
    assert(control.scene().update_node(node, pick_transform, 0, true));
    const auto scene = nlohmann::json::parse(control.scene().to_json());
    assert(scene.at("nodes").size() == 3);
    assert(scene.at("surfaces").size() == 2);
    assert(scene.at("views").size() == 2);
    assert(scene.at("cameras").size() == 1);
    const auto commands = control.execute("overlay.commands.list", "{}");
    assert(commands.code == OVL_OK);
    {
        control.bind_main_thread();
        overlay::CommandResult dispatched;
        std::atomic<bool> completed{false};
        std::thread worker([&] {
            dispatched = control.execute_on_main("overlay.status", "{}");
            completed.store(true, std::memory_order_release);
        });
        for (int attempt = 0; attempt < 20 && !completed.load(std::memory_order_acquire); ++attempt) {
            control.drain_main_thread_tasks();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        worker.join();
        assert(dispatched.code == OVL_OK);
    }
    const auto created_surface = control.execute(
        "overlay.scene.surface.create", R"({"source":"test-command","width":32,"height":16})");
    assert(created_surface.code == OVL_OK);
    const auto created_output = control.execute(
        "overlay.scene.output.create", R"({"kind":"test-output","width":100,"height":80})");
    assert(created_output.code == OVL_OK);
    const auto invalid_destroy = control.execute("overlay.scene.destroy", R"({"id":999999})");
    assert(invalid_destroy.code == OVL_INVALID_ARGUMENT);
    {
        overlay::ControlPlane typed;
        int calls = 0;
        const auto registered = typed.commands().register_command(
            {"test.boolean", "Accept a JSON boolean", OVL_COMMAND_ARGUMENT_BOOL},
            [&calls](const std::string& arguments) {
                ++calls;
                return overlay::CommandResult{OVL_OK, arguments, {}};
            }, 0);
        assert(registered);
        assert(typed.execute("test.boolean", "true").json == "true");
        assert(typed.execute("test.boolean", "false").json == "false");
        assert(typed.execute("test.boolean", R"({"enabled":true})").code == OVL_INVALID_ARGUMENT);
        assert(typed.execute("test.boolean", "1").code == OVL_INVALID_ARGUMENT);
        assert(calls == 2);
        const auto commands = nlohmann::json::parse(typed.execute("overlay.commands.list", "{}").json);
        assert(std::any_of(commands.begin(), commands.end(), [](const auto& item) {
            return item.at("name") == "test.boolean" && item.at("argumentType") == "boolean";
        }));
    }
    {
        overlay::ControlPlane layers;
        auto& scene = layers.scene();
        const auto camera_node = scene.create_node(0);
        const auto camera = scene.create_camera(camera_node, overlay::ProjectionKind::Orthographic, 1.0f);
        const auto surface = scene.create_surface("layer-test", 100, 100);
        const auto a_node = scene.create_node(0), b_node = scene.create_node(0), c_node = scene.create_node(0);
        const auto a = scene.create_view(a_node, surface), b = scene.create_view(b_node, surface), c = scene.create_view(c_node, surface);
        auto transform = overlay::Transform::identity(); transform.matrix[14] = 10;
        assert(scene.update_node(a_node, transform, 100, true));
        transform.matrix[14] = 20;
        assert(scene.update_node(b_node, transform, -100, true));
        assert(scene.update_node(c_node, transform, -100, true));
        assert(scene.update_view(c, 1, true, false));
        auto pick = [&](ovl_id focus) { return scene.pick(camera, 50, 50, 100, 100, 0, 0, focus)->view; };
        assert(pick(0) == a);
        assert(pick(b) == b);
        assert(scene.update_view(b, 1, true, true, true));
        assert(pick(a) == b); // explicit topmost outranks focused view and node order/depth
        assert(scene.update_view(b, .5f, true));
        assert(pick(a) == b); // ordinary updates preserve the topmost declaration
        assert(scene.update_view(c, 1, true, true, true));
        assert(pick(b) == c); // same topmost layer uses order/id, not focus
        assert(scene.update_view(c, 0, true));
        assert(pick(a) == b);
        assert(scene.update_view(b, 1, false));
        assert(pick(a) == a); // noninteractive topmost does not take pointer input
        assert(scene.update_view(b, 1, true));
        assert(scene.update_camera(camera, overlay::ProjectionKind::Perspective, 1, 10, 1, .01f, 1000));
        assert(pick(b) == a); // topmost/focus promotion is orthographic only
        assert(scene.update_camera(camera, overlay::ProjectionKind::Orthographic, 1, 10, 1, .01f, 1000));
        assert(layers.execute("overlay.scene.view.update", nlohmann::json{{"id", b}, {"topmost", false}}.dump()).code == OVL_OK);
        assert(pick(a) == a);
        const auto state = nlohmann::json::parse(scene.to_json());
        assert(std::any_of(state["views"].begin(), state["views"].end(), [b](const auto& v) {
            return v.at("id") == b && !v.at("topmost").template get<bool>();
        }));
    }
    {
        overlay::Scene scene;
        const auto camera_node = scene.create_node(0);
        const auto camera = scene.create_camera(camera_node, overlay::ProjectionKind::Orthographic, 1);
        const auto page_node = scene.create_node(0);
        const auto surface = scene.create_surface("popup-owner-test", 100, 100);
        const auto page = scene.create_view(page_node, surface);
        auto transform = overlay::Transform::identity(); transform.matrix[14] = 10;
        assert(scene.update_node(page_node, transform, 20000, true));
        assert(scene.update_view(page, 1, true, true, true));
        const auto popup_node = scene.create_node(page_node);
        const auto popup = scene.create_view(popup_node, surface);
        assert(scene.update_view(popup, 1, true, true, true));
        assert(scene.set_view_overlay_parent(popup, page));
        assert(!scene.set_view_overlay_parent(page, popup));
        const auto other = scene.create_view(camera_node, surface);
        assert(scene.update_view(other, 1, false, false));
        assert(!scene.set_view_overlay_parent(page, other));
        assert(!scene.set_view_overlay_parent(other, popup));
        assert(scene.set_view_overlay_parent(popup, 0));
        assert(scene.set_view_overlay_parent(popup, page));
        assert(scene.pick(camera, 50, 50, 100, 100, 0, 0, page)->view == popup);
        const std::array<ovl_id, 1> ignored{popup};
        assert(scene.pick(camera, 50, 50, 100, 100, 0, 0, page, ignored)->view == page);
        const std::array<ovl_id, 2> ignored_group{popup, page};
        assert(!scene.pick(camera, 50, 50, 100, 100, 0, 0, page, ignored_group));
        assert(scene.update_view(page, 0, true, true));
        assert(scene.pick(camera, 50, 50, 100, 100, 0, 0, page)->view == popup);
        assert(scene.update_view(page, 1, true, false));
        assert(!scene.pick(camera, 50, 50, 100, 100));
        assert(scene.update_view(page, 1, true, true));
        const auto output = scene.create_output("popup-test", 100, 100, true, camera);
        assert(scene.bind_view_output(page, output));
        assert(!scene.pick(camera, 50, 50, 100, 100, 0, page)); // stale popup on another output
        assert(scene.bind_view_output(page, 0));
        const overlay::View owner{page,page_node,surface,1,true,true,0,true};
        const overlay::View child{popup,popup_node,surface,1,true,true,0,true,page};
        assert(overlay::view_stack(child,&owner,0,20000,overlay::ProjectionKind::Orthographic,page) >
               overlay::view_stack(owner,nullptr,20000,0,overlay::ProjectionKind::Orthographic,page));
        assert(scene.update_view(popup, 1, true, false));
        assert(scene.pick(camera, 50, 50, 100, 100, 0, 0, page)->view == page);
    }
    {
        overlay::ControlPlane control;
        control.bind_main_thread();
        std::vector<std::string> calls;
        control.commands().register_command({"switch.active", "", OVL_COMMAND_ARGUMENT_BOOL},
            [&](const std::string& args) { calls.push_back(args); return overlay::CommandResult{OVL_OK,args,{}}; }, 0);
        control.commands().register_command({"switch.next", "", 0},
            [&](const std::string&) { calls.push_back("next"); return overlay::CommandResult{OVL_OK,"true",{}}; }, 0);
        std::string error;
        assert(control.hotkeys().register_default(nlohmann::json{{"id","switch.alt"},{"key",18},
            {"mode","hold"},{"command","switch.active"},{"down",true},{"up",false}}, &error));
        assert(control.hotkeys().register_default(nlohmann::json{{"id","switch.next"},{"key",9},{"modifiers",4},
            {"mode","press"},{"steps",nlohmann::json::array({{{"command","switch.next"}}})}}, &error));
        const auto global = control.hotkeys().global_bindings();
        assert(std::find(global.begin(),global.end(),std::pair<uint32_t,uint32_t>{0xa4,0}) != global.end());
        assert(std::find(global.begin(),global.end(),std::pair<uint32_t,uint32_t>{0xa5,0}) != global.end());
        auto key = [&](uint32_t code, int scan, bool down) {
            return control.input().dispatch({overlay::RoutedInputKind::Keyboard,0,code,scan,0,0,0,down}).consumed;
        };
        for (int scan : {0x38,0xe038}) {
            assert(!key(18,scan,true));
            assert(key(9,0xf,true)); assert(key(9,0xf,false));
            assert(key(9,0xf,true)); assert(key(9,0xf,false));
            assert(!key(18,scan,false));
        }
        assert((calls == std::vector<std::string>{"true","next","next","false","true","next","next","false"}));
        assert(control.operations().list().empty());
        calls.clear();
        assert(!key(18,0x38,true)); assert(!key(18,0xe038,true));
        assert(!key(18,0x38,false));
        assert((calls == std::vector<std::string>{"true"}));
        assert(!key(18,0xe038,false));
        assert((calls == std::vector<std::string>{"true","false"}));
        control.hotkeys().remove_defaults("switch");
        assert(control.hotkeys().global_bindings().empty());
        calls.clear();
        assert(control.hotkeys().register_default(nlohmann::json{{"id","switch.chord"},{"key",83},{"modifiers",4},
            {"holdModifiers",4},{"mode","hold"},{"command","switch.active"},{"down",true},{"up",false}}, &error));
        assert(!control.hotkeys().register_default(nlohmann::json{{"id","switch.bad"},{"key",83},{"modifiers",4},
            {"holdModifiers",2},{"mode","hold"},{"command","switch.active"},{"down",true},{"up",false}}, &error));
        assert(!key(18,0x38,true));
        assert(key(83,0x1f,true)); assert(key(83,0x1f,false));
        assert((calls == std::vector<std::string>{"true"}));
        assert(key(83,0x1f,true)); assert(key(83,0x1f,false));
        assert(!key(18,0xe038,true)); assert(!key(18,0x38,false));
        assert((calls == std::vector<std::string>{"true","true"}));
        assert(!key(18,0xe038,false));
        assert((calls == std::vector<std::string>{"true","true","false"}));
        calls.clear();
        assert(!key(18,0x38,true)); assert(key(83,0x1f,true));
        assert(!key(18,0x38,false)); assert(key(83,0x1f,false));
        assert((calls == std::vector<std::string>{"true","false"}));
        // No stale cancellation may swallow the next invocation.
        assert(!key(18,0x38,true)); assert(key(83,0x1f,true)); assert(key(83,0x1f,false));
        assert(!key(18,0x38,false));
        assert((calls == std::vector<std::string>{"true","false","true","false"}));
        calls.clear();
        // WM_KEY releases can precede the captured queue. Only its ordered
        // observation may close a captured hold; raw-started holds use raw up.
        const auto source_key = [&](uint32_t code, int scan, bool down, uint32_t flags, int modifiers) {
            return control.input().dispatch({overlay::RoutedInputKind::Keyboard,flags,code,scan,modifiers,0,0,down}).consumed;
        };
        source_key(18,0x38,true,overlay::InputFlagUnorderedModifiers,0);
        source_key(83,0x1f,true,overlay::InputFlagCaptured,4);
        source_key(83,0x1f,false,overlay::InputFlagCaptured,4);
        source_key(18,0x38,false,overlay::InputFlagUnorderedModifiers,0);
        assert((calls == std::vector<std::string>{"true"}));
        source_key(18,0x38,false,overlay::InputFlagObserved,0);
        assert((calls == std::vector<std::string>{"true","false"}));
        source_key(18,0x38,true,overlay::InputFlagUnorderedModifiers,0);
        source_key(83,0x1f,true,overlay::InputFlagUnorderedModifiers,0);
        source_key(83,0x1f,false,overlay::InputFlagUnorderedModifiers,0);
        source_key(18,0x38,false,overlay::InputFlagUnorderedModifiers,0);
        assert((calls == std::vector<std::string>{"true","false","true","false"}));
    }
    {
        overlay::ControlPlane tree;
        const auto root = tree.scene().create_node(0, "root");
        const auto child = tree.scene().create_node(root, "child");
        const auto grandchild = tree.scene().create_node(child, "grandchild");
        assert(root && child && grandchild);
        assert(tree.scene().reparent_node(grandchild, root));
        assert(!tree.scene().reparent_node(root, grandchild));
        assert(tree.scene().update_node(root, overlay::Transform::identity(), 0, false));
        assert(!tree.scene().snapshot().nodes.empty());
        assert(tree.scene().destroy(root));
        assert(tree.scene().snapshot().nodes.empty());
    }
    {
        overlay::InputRouter input;
        std::vector<int> order;
        const auto low = input.subscribe(overlay::input_kind_mask(overlay::RoutedInputKind::Keyboard), 1, true,
            [&order](const overlay::RoutedInputEvent&) { order.push_back(1); return true; });
        const auto high = input.subscribe(overlay::input_kind_mask(overlay::RoutedInputKind::Keyboard), 10, true,
            [&order](const overlay::RoutedInputEvent&) { order.push_back(2); return true; });
        assert(low && high);
        const auto consumed = input.dispatch({overlay::RoutedInputKind::Keyboard, 0, 'A', 0, 0, 1, 0, true});
        assert(consumed.consumed && order == std::vector<int>{2});
        assert(input.unregister(high));
        order.clear();
        const auto focused = input.dispatch({overlay::RoutedInputKind::Keyboard, 0, 'A', 0, 0, 2, 0, true});
        assert(focused.consumed && order == std::vector<int>{1});
    }
    {
        overlay::FocusController focus;
        std::vector<std::pair<std::optional<overlay::InputTarget>, std::optional<overlay::InputTarget>>> transitions;
        focus.set_transition_handler([&](auto previous, auto next) { transitions.emplace_back(previous, next); });
        const overlay::InputTarget native{10, 11, 12, overlay::InputDomain::NativeWindow};
        const overlay::InputTarget desktop{20, 21, 12, overlay::InputDomain::DesktopOverlay};
        focus.activate_native(native);
        assert(focus.is_native_active(10, 12));
        focus.set_page_text_focus(12, true);
        assert(focus.page_text_focused(12));
        focus.activate_overlay(desktop);
        assert(!focus.is_native_active(10, 12));
        assert(focus.snapshot().active == desktop);
        focus.clear_overlay();
        assert(focus.snapshot().active == native);
        assert(!focus.page_text_focused(12));
        focus.activate_overlay(desktop);
        focus.native_window_lost_focus(10);
        assert(focus.snapshot().active == desktop);
        focus.remove_page(12);
        assert(!focus.snapshot().active);
        assert(!focus.page_text_focused(12));
        assert(transitions.size() == 5);
    }
    {
        overlay::ControlPlane operations;
        const auto scheduled = operations.execute("overlay.task.schedule", R"({"command":"overlay.status","delayMs":0})");
        assert(scheduled.code == OVL_OK);
        const auto id = nlohmann::json::parse(scheduled.json).at("operation").get<uint64_t>();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        const auto completed = operations.execute("overlay.operation.query", nlohmann::json{{"id", id}}.dump());
        assert(completed.code == OVL_OK);
        assert(nlohmann::json::parse(completed.json).at("state") == "succeeded");
        const auto delayed = operations.execute("overlay.task.schedule", R"({"command":"overlay.status","delayMs":1000})");
        const auto delayed_id = nlohmann::json::parse(delayed.json).at("operation").get<uint64_t>();
        assert(operations.execute("overlay.operation.cancel", nlohmann::json{{"id", delayed_id}}.dump()).code == OVL_OK);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        const auto canceled = operations.execute("overlay.operation.query", nlohmann::json{{"id", delayed_id}}.dump());
        assert(nlohmann::json::parse(canceled.json).at("state") == "canceled");
    }
    {
        overlay::ControlPlane sequenced;
        sequenced.bind_main_thread();
        std::vector<int> calls;
        sequenced.commands().register_command({"test.step", "Record a sequence step", 0},
            [&calls](const std::string& arguments) {
                const int value = nlohmann::json::parse(arguments).at("value").get<int>();
                calls.push_back(value);
                return overlay::CommandResult{OVL_OK, nlohmann::json{{"value", value}}.dump(), {}};
            }, 0);
        sequenced.commands().register_command({"test.nested", "Run a nested operation", 0},
            [&sequenced](const std::string& arguments) {
                const int delay = nlohmann::json::parse(arguments).value("delay", 20);
                const auto id = sequenced.operations().schedule("nested", std::chrono::milliseconds(delay),
                    [&sequenced](std::stop_token stop) {
                        return sequenced.execute_on_main("test.step", R"({"value":2})", stop);
                    });
                return overlay::CommandResult{OVL_OK, nlohmann::json{{"operation", id}}.dump(), {}};
            }, 0);
        sequenced.commands().register_command({"test.fail","Fail a sequence",0},
            [](const std::string&){return overlay::CommandResult{OVL_BUSY,{},"fixture failure"};},0);
        const auto await_operation = [&sequenced](uint64_t id) {
            for (int attempt = 0; attempt < 400; ++attempt) {
                sequenced.drain_main_thread_tasks();
                const auto result = nlohmann::json::parse(sequenced.execute("overlay.operation.query",
                    nlohmann::json{{"id", id}}.dump()).json);
                if (result.at("state") != "pending" && result.at("state") != "running") return result;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            throw std::runtime_error("sequence operation did not finish");
        };
        const auto started = sequenced.execute("overlay.command.sequence.run", R"({"steps":[
            {"command":"test.step","args":{"value":1},"saveAs":"first"},
            {"command":"test.nested"},
            {"command":"test.step","args":{"value":{"$result":"first.value"}}}]})");
        assert(started.code == OVL_OK);
        const auto finished = await_operation(nlohmann::json::parse(started.json).at("operation").get<uint64_t>());
        assert(finished.at("state") == "succeeded");
        assert(finished.at("progress").at("step") == 3);
        assert(nlohmann::json::parse(finished.at("result").get<std::string>()).at("completed").size() == 3);
        assert((calls == std::vector<int>{1, 2, 1}));
        const auto cancelable = sequenced.execute("overlay.command.sequence.run", R"({"steps":[
            {"command":"test.step","args":{"value":3},"saveAs":"source","onError":[{"command":"test.step","args":{"value":{"$result":"source.value"}}}]},
            {"command":"test.nested","args":{"delay":1000}},
            {"command":"test.step","args":{"value":4}}]})");
        const auto id = nlohmann::json::parse(cancelable.json).at("operation").get<uint64_t>();
        for (int attempt = 0; attempt < 100; ++attempt) {
            sequenced.drain_main_thread_tasks();
            const auto result = nlohmann::json::parse(sequenced.execute("overlay.operation.query",
                nlohmann::json{{"id", id}}.dump()).json);
            if (result.at("progress").is_object() && result.at("progress").value("step", 0) == 1) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        assert(sequenced.execute("overlay.operation.cancel", nlohmann::json{{"id", id}}.dump()).code == OVL_OK);
        const auto canceled = await_operation(id);
        assert(canceled.at("state") == "canceled");
        assert((calls == std::vector<int>{1, 2, 1, 3, 3}));
        const auto run = [&](const char* args) {
            const auto response=sequenced.execute("overlay.command.sequence.run",args);
            assert(response.code==OVL_OK);
            return await_operation(nlohmann::json::parse(response.json).at("operation").get<uint64_t>());
        };
        calls.clear();
        const auto rolled_back=run(R"({"steps":[
            {"command":"test.step","args":{"value":10},"saveAs":"resource","onError":[{"command":"test.step","args":{"value":{"$result":"resource.value"}}}]},
            {"command":"test.step","args":{"value":20},"saveAs":"resource","onError":[{"command":"test.step","args":{"value":{"$result":"resource.value"}}}]},
            {"command":"test.fail"}]})");
        assert(rolled_back.at("state")=="failed"&&rolled_back.at("error")=="fixture failure");
        assert((calls==std::vector<int>{10,20,20,10}));
        calls.clear();
        assert(run(R"({"steps":[{"command":"test.step","args":{"value":5},"onError":[{"command":"test.step","args":{"value":6}}]}]})").at("state")=="succeeded");
        assert((calls==std::vector<int>{5}));
        const auto denied=run(R"({"allowedCommands":["test.step","test.fail"],"steps":[
            {"command":"test.step","args":{"value":7},"onError":[{"command":"overlay.status"}]},{"command":"test.fail"}]})");
        assert(denied.at("error")=="fixture failure");
        const auto failure_detail=nlohmann::json::parse(denied.at("result").get<std::string>());
        assert(failure_detail.at("cleanupErrors").size()==1);
        assert(failure_detail.at("cleanupErrors")[0].at("command")=="overlay.status");
        const auto before=calls.size();
        assert(sequenced.execute("overlay.command.sequence.run",R"({"steps":[{"command":"test.step","args":{"value":9}},{"command":"missing.provider"}]})").code!=OVL_OK);
        assert(calls.size()==before);
        assert(sequenced.execute("overlay.command.sequence.run",R"({"steps":[{"command":"test.step","args":{"value":9},"onError":[{"command":"missing.cleanup"}]}]})").code!=OVL_OK);
        // Cancellation during a synchronous acquisition must still collect
        // its result and arm cleanup before stopping the next step.
        std::atomic<bool> acquiring=false;
        sequenced.commands().register_command({"test.acquire","Slow synchronous acquisition",0},[&](const std::string&){
            acquiring=true;std::this_thread::sleep_for(std::chrono::milliseconds(60));
            return overlay::CommandResult{OVL_OK,R"({"value":11})",{}};
        },0);
        calls.clear();
        const auto acquisition=sequenced.execute("overlay.command.sequence.run",R"({"steps":[
            {"command":"test.acquire","saveAs":"source","onError":[{"command":"test.step","args":{"value":{"$result":"source.value"}}}]},
            {"command":"test.step","args":{"value":12}}]})");
        assert(acquisition.code==OVL_OK);
        const auto acquisition_id=nlohmann::json::parse(acquisition.json).at("operation").get<uint64_t>();
        std::jthread cancel_acquisition([&]{while(!acquiring)std::this_thread::sleep_for(std::chrono::milliseconds(1));sequenced.operations().cancel(acquisition_id);});
        assert(await_operation(acquisition_id).at("state")=="canceled");
        assert((calls==std::vector<int>{11}));
    }
    {
        const auto root = std::filesystem::temp_directory_path() /
            ("overlay-workspace-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(root);
        {
            const auto path = root / "browser.db";
            overlay::WorkspaceStore store;
            store.set_path(path);
            std::string store_error;
            if (!store.load(&store_error)) throw std::runtime_error("browser database could not be opened: " + store_error);
            const auto workspace = store.create_workspace("One", &store_error);
            if (!workspace) throw std::runtime_error("initial workspace insert failed: " + store_error);
            const auto tab = store.create_tab(workspace->id, "https://example.test", "Example", &store_error);
            if (!tab) throw std::runtime_error("tab insert failed: " + store_error);
            if (!store.update_tab(tab->id, "https://example.test/second", "Second"))
                throw std::runtime_error("tab update failed");
            overlay::WorkspaceStore restored;
            restored.set_path(path);
            if (!restored.load(&store_error) || restored.workspaces().size() != 1 ||
                restored.tabs(workspace->id).size() != 1 ||
                restored.tabs(workspace->id).front().url != "https://example.test/second" ||
                restored.tabs(workspace->id).front().home_url != "https://example.test")
                throw std::runtime_error("workspace data did not survive database reopen: " + store_error);

            const auto directory_target = root / "not-a-file";
            std::filesystem::create_directories(directory_target);
            overlay::WorkspaceStore failing;
            failing.set_path(directory_target);
            assert(!failing.load(&store_error));
            assert(failing.workspaces().empty());
        }
        {
            const auto path = root / "legacy-browser.db";
            overlay::SqliteStore legacy;
            assert(legacy.open(path));
            assert(legacy.exec("INSERT INTO workspaces(id,name,sort_order) VALUES(1,'Legacy',0);"
                "INSERT INTO tabs(id,workspace,url,title,sort_order,transform) VALUES(1,1,'https://legacy.test','Legacy',0,X'');"
                "ALTER TABLE tabs DROP COLUMN home_url; PRAGMA user_version=1;"));
            legacy.close();
            overlay::WorkspaceStore migrated;
            migrated.set_path(path);
            assert(migrated.load());
            assert(migrated.tab(1)->home_url == "https://legacy.test");
            assert(migrated.update_tab(1, "https://legacy.test/next"));
            assert(migrated.tab(1)->home_url == "https://legacy.test");
        }
        std::filesystem::remove_all(root);
    }
    {
        const auto root = std::filesystem::temp_directory_path() /
            ("overlay-settings-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        const auto path = root / "settings.json";
        overlay::RuntimeSettings settings;
        settings.set_path(path);
        std::string settings_error;
        if (!settings.update_max_frame_rate(120, &settings_error))
            throw std::runtime_error("initial settings save failed: " + settings_error);
        if (!settings.update_exclude_from_capture(true, &settings_error))
            throw std::runtime_error("existing settings file could not be replaced: " + settings_error);
        overlay::RuntimeSettings restored;
        restored.set_path(path);
        if (!restored.load(&settings_error) || restored.snapshot().max_frame_rate != 120 ||
            !restored.snapshot().exclude_from_capture)
            throw std::runtime_error("settings did not survive replacement: " + settings_error);
        std::error_code cleanup_error;
        std::filesystem::remove_all(root, cleanup_error);
    }
    {
        std::atomic<bool> running{false};
        const auto started = std::chrono::steady_clock::now();
        {
            overlay::OperationManager manager;
            assert(manager.schedule("destructor-stop", std::chrono::milliseconds(0), [&](std::stop_token stop) {
                running.store(true, std::memory_order_release);
                while (!stop.stop_requested()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return overlay::CommandResult{OVL_OK, "{}", {}};
            }));
            while (!running.load(std::memory_order_acquire)) std::this_thread::yield();
        }
        assert(std::chrono::steady_clock::now() - started < std::chrono::seconds(1));
    }
#if defined(_WIN32) && defined(OVERLAY_TEST_PLUGIN_PATH)
    {
        overlay::ControlPlane lifecycle;
        const std::filesystem::path plugin_path = OVERLAY_TEST_PLUGIN_PATH;
        std::string lifecycle_error;
        assert(lifecycle.plugins().load(plugin_path.parent_path(), "overlay_lifecycle_test_plugin", "1.0.0", &lifecycle_error));
        const auto native_description = nlohmann::json::parse(lifecycle.execute("overlay.commands.describe", R"({"name":"lifecycle.block"})").json);
        assert(native_description.at("inputSchema").at("type") == "object");
        assert(native_description.at("outputSchema").at("required").at(0) == "finished");
        assert(lifecycle.execute("lifecycle.block", R"({"unexpected":true})").code == OVL_INVALID_ARGUMENT);
        assert(lifecycle.hotkeys().register_default(nlohmann::json{{"id","overlay_lifecycle_test_plugin.press"},
            {"key",135},{"steps",nlohmann::json::array({{{"command","lifecycle.block"}}})}}, &lifecycle_error));
        const auto orphan_present = [&] {
            const auto snapshot = lifecycle.scene().snapshot();
            return std::any_of(snapshot.nodes.begin(), snapshot.nodes.end(), [](const auto& node) {
                return node.name == "lifecycle-orphan";
            });
        };
        assert(orphan_present());
        const auto native_runtimes = lifecycle.plugins().runtime_info();
        assert(native_runtimes.size() == 1 && native_runtimes[0].pages.empty() &&
            native_runtimes[0].entities.size() == 1);
        overlay::CommandResult command_result;
        std::thread command_thread([&] { command_result = lifecycle.execute("lifecycle.block", "{}"); });
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        auto stopping = std::async(std::launch::async, [&] {
            return lifecycle.plugins().stop("overlay_lifecycle_test_plugin", &lifecycle_error);
        });
        assert(stopping.wait_for(std::chrono::milliseconds(25)) == std::future_status::timeout);
        command_thread.join();
        assert(command_result.code == OVL_OK);
        assert(stopping.get());
        assert(lifecycle.execute("lifecycle.block", "{}").code == OVL_NOT_FOUND);
        assert(!orphan_present());
        assert(nlohmann::json::parse(lifecycle.execute("overlay.hotkey.list", "{}").json).at("bindings").empty());
    }
#endif
#if defined(_WIN32)
    {
        overlay::ControlPlane services;
        std::string service_error;
        const auto id = services.services().start("test-service", "cmd.exe /d /s /c \"echo service-ready & ping -n 20 127.0.0.1 >nul\"", "", "service-ready", 2000, &service_error);
        assert(id != 0);
        std::optional<overlay::ServiceManager::Status> running;
        for (int attempt = 0; attempt < 50; ++attempt) {
            running = services.services().query(id);
            if (running && running->running && running->ready && running->log.find("service-ready") != std::string::npos) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        assert(running && running->running && running->ready && running->log.find("service-ready") != std::string::npos);
        assert(services.services().stop(id, &service_error));
        const auto stopped = services.services().query(id);
        assert(stopped && !stopped->running && stopped->restartable);
        const auto restarted = services.services().restart(id, &service_error);
        assert(restarted != 0 && restarted != id);
        assert(!services.services().query(id)->restartable);
        assert(services.services().query(restarted)->running);
        assert(services.services().stop(restarted, &service_error));
        const auto sentinel = services.services().start("exit-259", "cmd.exe /d /s /c \"exit /b 259\"", "", "", 0, &service_error);
        assert(sentinel != 0);
        std::optional<overlay::ServiceManager::Status> exited;
        for (int attempt = 0; attempt < 100; ++attempt) {
            exited = services.services().query(sentinel);
            if (exited && !exited->running) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        assert(exited && !exited->running && exited->exit_code == 259);
        assert(services.services().list().size() == 3);
    }
#endif
    {
        overlay::InputRouter input;
        int hotkey_calls = 0;
        const auto hotkey = input.register_hotkey('K', overlay::InputModifierControl, 0, true,
            [&hotkey_calls](const overlay::RoutedInputEvent& event) {
                ++hotkey_calls;
                return event.modifiers == overlay::InputModifierControl;
            });
        assert(hotkey);
        assert(input.register_hotkey('K', overlay::InputModifierControl, 0, true,
            [](const overlay::RoutedInputEvent&) { return true; }) == 0);
        assert(input.has_hotkey_conflict('K', overlay::InputModifierControl, 0));
        const auto fallback = input.register_hotkey('K', overlay::InputModifierControl, 1, true,
            [](const overlay::RoutedInputEvent&) { return false; });
        assert(fallback != 0);
        input.dispatch({overlay::RoutedInputKind::Keyboard, 0, 0x11, 0, 0, 1, 0, true});
        const auto matched = input.dispatch({overlay::RoutedInputKind::Keyboard, 0, 'K', 0, 0, 2, 0, true});
        assert(matched.consumed && hotkey_calls == 1);
        input.dispatch({overlay::RoutedInputKind::Keyboard, 0, 'K', 0, 0, 3, 0, false});
        input.dispatch({overlay::RoutedInputKind::Keyboard, 0, 0x11, 0, 0, 4, 0, false});
        assert(input.unregister(hotkey));
        assert(input.unregister(fallback));
        assert(input.registration_count() == 0);
    }
    {
        // Raw Input reports the left/right modifier virtual keys rather than
        // the aggregate VK_SHIFT/VK_CONTROL/VK_MENU values.
        overlay::InputRouter input;
        int calls = 0;
        const auto hotkey = input.register_hotkey('K', overlay::InputModifierShift | overlay::InputModifierControl,
            0, true, [&calls](const overlay::RoutedInputEvent& event) {
                ++calls;
                return event.modifiers == (overlay::InputModifierShift | overlay::InputModifierControl);
            });
        assert(hotkey);
        input.dispatch({overlay::RoutedInputKind::Keyboard, 0, 0xa0, 0, 0, 1, 0, true});
        input.dispatch({overlay::RoutedInputKind::Keyboard, 0, 0xa2, 0, 0, 2, 0, true});
        assert(input.dispatch({overlay::RoutedInputKind::Keyboard, 0, 'K', 0, 0, 3, 0, true}).consumed);
        assert(calls == 1);
        input.dispatch({overlay::RoutedInputKind::Keyboard, 0, 'K', 0, 0, 4, 0, false});
        input.dispatch({overlay::RoutedInputKind::Keyboard, 0, 0xa2, 0, 0, 5, 0, false});
        input.dispatch({overlay::RoutedInputKind::Keyboard, 0, 0xa0, 0, 0, 6, 0, false});
    }
    {
        overlay::ControlPlane hotkeys;
        bool state = false;
        int calls = 0;
        hotkeys.commands().register_command({"test.bool.set", "Set test state", OVL_COMMAND_ARGUMENT_BOOL},
            [&state, &calls](const std::string& args) {
                state = nlohmann::json::parse(args).get<bool>();
                ++calls;
                return overlay::CommandResult{OVL_OK, nlohmann::json(state).dump(), {}};
            }, 0);
        hotkeys.commands().register_command({"test.bool.get", "Get test state", 0},
            [&state](const std::string&) { return overlay::CommandResult{OVL_OK, nlohmann::json(state).dump(), {}}; }, 0);
        hotkeys.commands().register_command({"test.increment", "Increment test count", 0},
            [&calls](const std::string&) { return overlay::CommandResult{OVL_OK, nlohmann::json(++calls).dump(), {}}; }, 0);
        std::string reason;
        assert(hotkeys.hotkeys().register_default(nlohmann::json{{"id", "toggle"}, {"key", 'T'},
            {"mode", "toggle"}, {"command", "test.bool.set"}, {"stateCommand", "test.bool.get"}}, &reason));
        assert(hotkeys.hotkeys().register_default(nlohmann::json{{"id", "hold"}, {"key", 'H'},
            {"mode", "hold"}, {"command", "test.bool.set"}, {"down", false}, {"up", true}}, &reason));
        assert(nlohmann::json::parse(hotkeys.execute("overlay.hotkey.list", "{}").json).at("revision") == 1);
        auto key = [&hotkeys](uint32_t code, bool down, uint64_t time) {
            return hotkeys.input().dispatch({overlay::RoutedInputKind::Keyboard, 0, code, 0, 0, time, 0, down}).consumed;
        };
        assert(key('T', true, 1) && state);
        assert(key('T', true, 2) && state && calls == 1);
        assert(key('T', false, 3) && state && calls == 1);
        assert(key('T', true, 4) && !state);
        assert(key('T', false, 5));
        assert(key('H', true, 6) && !state);
        assert(key('H', false, 7) && state);
        assert(calls == 4);
        const auto sequence = hotkeys.execute("overlay.command.sequence.run",
            R"({"steps":[{"command":"test.increment","saveAs":"first"},{"command":"test.increment","repeat":2}]})");
        assert(sequence.code == OVL_OK);
        assert(nlohmann::json::parse(sequence.json).at("completed").size() == 3);
        assert(nlohmann::json::parse(sequence.json).at("results").at("first") == 5);
        hotkeys.commands().register_command({"test.echo", "Echo typed JSON", 0},
            [](const std::string& args) { return overlay::CommandResult{OVL_OK,args,{}}; },0);
        const auto typed=hotkeys.execute("overlay.command.sequence.run",R"({"inputs":{"items":[{"value":false},{"value":17}],"untrusted":{"$result":"unknown"}},"steps":[{"command":"test.echo","args":{"$input":"items"},"saveAs":"items"},{"command":"test.echo","args":{"number":{"$result":"items.1.value"},"boolean":{"$input":"items.0.value"},"nested":{"$literal":{"$input":"future"}},"data":{"$input":"untrusted"}},"saveAs":"out"}]})");
        assert(typed.code==OVL_OK);
        const auto bound=nlohmann::json::parse(typed.json).at("results").at("out");
        assert(bound.at("number")==17 && bound.at("boolean")==false && bound.at("nested").at("$input")=="future" && bound.at("data").at("$result")=="unknown");
        assert(hotkeys.execute("overlay.command.sequence.run",R"({"inputs":{},"steps":[{"command":"test.echo","args":{"$input":"missing"}}]})").code!=OVL_OK);
        assert(hotkeys.execute("overlay.command.sequence.run",R"({"steps":[{"command":"test.echo","args":{"$input":"a..b"}}]})").code!=OVL_OK);
        assert(hotkeys.execute("overlay.command.sequence.run",R"({"steps":[{"command":"test.echo"}],"allowedCommands":[]})").code!=OVL_OK);
        assert(hotkeys.execute("overlay.command.sequence.run",R"({"steps":[{"command":"test.echo"}],"allowedCommands":["test.echo"]})").code==OVL_OK);
        assert(hotkeys.execute("overlay.hotkey.validate",
            R"({"id":"bad-ref","key":66,"mode":"press","steps":[{"command":"test.bool.set","args":{"$result":"missing"}}]})").code == OVL_INVALID_ARGUMENT);
        assert(hotkeys.execute("overlay.hotkey.validate",
            R"({"id":"good-ref","key":66,"mode":"press","steps":[{"command":"test.bool.get","saveAs":"actual"},{"command":"test.bool.set","args":{"$result":"actual"}}]})").code == OVL_OK);
        assert(hotkeys.execute("overlay.command.sequence.run",
            R"({"steps":[{"command":"test.bool.set","args":{}}]})").code == OVL_INVALID_ARGUMENT);
        const auto failed_reference = hotkeys.execute("overlay.command.sequence.run",
            R"({"steps":[{"command":"test.bool.get","saveAs":"actual"},{"command":"test.bool.get","args":{"$result":"actual.missing"}}]})");
        assert(failed_reference.code == OVL_INVALID_ARGUMENT);
        assert(nlohmann::json::parse(failed_reference.json).at("failedStep") == 1);
        const auto conflict = hotkeys.execute("overlay.hotkey.validate",
            R"({"id":"other","key":84,"mode":"press","steps":[{"command":"test.increment"}]})");
        assert(conflict.code == OVL_ALREADY_EXISTS);
        const auto snapshot = nlohmann::json::parse(hotkeys.execute("overlay.hotkey.list", "{}").json);
        assert(snapshot.at("bindings").size() == 2);
        const auto revision_before_capture_failure = snapshot.at("revision");
        hotkeys.hotkeys().set_capture_error(5);
        const auto unavailable = nlohmann::json::parse(hotkeys.execute("overlay.hotkey.list", "{}").json);
        assert(unavailable.at("revision") == revision_before_capture_failure);
        assert(!unavailable.at("bindings").at(0).at("effective").get<bool>());
        assert(unavailable.at("bindings").at(0).at("captureAvailable") == false);
        assert(hotkeys.execute("overlay.hotkey.capture.begin", "{}").code == OVL_BUSY);
        hotkeys.hotkeys().set_capture_error(0);
        assert(hotkeys.execute("overlay.hotkey.validate",
            R"({"id":"reserved","key":46,"modifiers":6,"steps":[{"command":"test.increment"}]})").code == OVL_INVALID_ARGUMENT);
        const auto configured = hotkeys.execute("overlay.hotkey.put", nlohmann::json{{"id", "user-increment"},
            {"expectedRevision", snapshot.at("revision")}, {"binding", {{"key", 'J'}, {"mode", "press"},
            {"steps", {{{"command", "test.increment"}}}}}}}.dump());
        assert(configured.code == OVL_OK);
        const auto saved = nlohmann::json::parse(configured.json);
        assert(saved.at("revision") == snapshot.at("revision").get<uint64_t>() + 1);
        const auto stale = hotkeys.execute("overlay.hotkey.put", nlohmann::json{{"id", "user-increment"},
            {"expectedRevision", snapshot.at("revision")}, {"binding", {{"key", 'L'}, {"mode", "press"},
            {"steps", {{{"command", "test.increment"}}}}}}}.dump());
        assert(stale.code == OVL_BUSY);
        const auto conflicting = hotkeys.execute("overlay.hotkey.put", nlohmann::json{{"id", "user-increment"},
            {"binding", {{"key", 'T'}, {"mode", "press"}, {"steps", {{{"command", "test.increment"}}}}}}}.dump());
        assert(conflicting.code == OVL_ALREADY_EXISTS);
        const auto applied = hotkeys.execute("overlay.hotkey.apply", nlohmann::json{{"expectedRevision", saved.at("revision")},
            {"changes", {{{"action", "enable"}, {"id", "toggle"}, {"enabled", false}},
                {{"action", "put"}, {"id", "user-increment"}, {"binding", {{"key", 'T'},
                    {"mode", "press"}, {"steps", {{{"command", "test.increment"}}}}}}}}}}.dump());
        assert(applied.code == OVL_OK);
        assert(key('T', true, 20));
        key('T', false, 21);
        assert(calls == 8);
        const auto reset = hotkeys.execute("overlay.hotkey.reset", R"({"all":true})");
        assert(reset.code == OVL_OK);
        assert(nlohmann::json::parse(reset.json).at("bindings").size() == 2);
        const auto invalid_import = hotkeys.execute("overlay.hotkey.import",
            R"({"version":1,"overrides":{"bad":{"id":"bad","key":0}}})");
        assert(invalid_import.code == OVL_INVALID_ARGUMENT);
        assert(nlohmann::json::parse(hotkeys.execute("overlay.hotkey.list", "{}").json).at("revision") ==
            nlohmann::json::parse(reset.json).at("revision"));
        assert(hotkeys.hotkeys().register_default(nlohmann::json{{"id", "shift-alone"}, {"key", 0x10},
            {"mode", "press"}, {"steps", {{{"command", "test.increment"}}}}}, &reason));
        assert(!key(0x10, true, 22));
        key('A', true, 23); key('A', false, 24);
        assert(!key(0x10, false, 25));
        assert(calls == 8);
        assert(!key(0x10, true, 26));
        assert(!key(0x10, false, 27));
        assert(calls == 9);
    }
    {
        // Raw/native/hook paths keep the generic key for IME text processing,
        // but shortcuts distinguish the physical modifier side by scan code.
        assert(overlay::physical_keyboard_key(0x10, 0x2a) == 0xa0);
        assert(overlay::physical_keyboard_key(0x10, 0x36) == 0xa1);
        assert(overlay::physical_keyboard_key(0x11, 0x1d) == 0xa2);
        assert(overlay::physical_keyboard_key(0x11, 0xe01d) == 0xa3);
        assert(overlay::physical_keyboard_key(0x12, 0x38) == 0xa4);
        assert(overlay::physical_keyboard_key(0x12, 0xe038) == 0xa5);
        overlay::ControlPlane hotkeys;
        int left = 0, right = 0;
        hotkeys.commands().register_command({"test.left", "Left Shift", 0},
            [&left](const std::string&) { return overlay::CommandResult{OVL_OK, nlohmann::json(++left).dump(), {}}; }, 0);
        hotkeys.commands().register_command({"test.right", "Right Shift", 0},
            [&right](const std::string&) { return overlay::CommandResult{OVL_OK, nlohmann::json(++right).dump(), {}}; }, 0);
        std::string reason;
        assert(hotkeys.hotkeys().register_default(nlohmann::json{{"id", "left"}, {"key", 0xa0},
            {"steps", {{{"command", "test.left"}}}}}, &reason));
        assert(hotkeys.hotkeys().register_default(nlohmann::json{{"id", "right"}, {"key", 0xa1},
            {"steps", {{{"command", "test.right"}}}}}, &reason));
        auto key = [&hotkeys](uint32_t scan, bool down) {
            return hotkeys.input().dispatch({overlay::RoutedInputKind::Keyboard, 0, 0x10,
                static_cast<int32_t>(scan), 0, 0, 0, down}).consumed;
        };
        assert(!key(0x2a, true));
        assert(!key(0x36, true));
        assert(hotkeys.input().current_modifiers() == overlay::InputModifierShift);
        assert(!key(0x2a, false));
        assert(hotkeys.input().current_modifiers() == overlay::InputModifierShift);
        assert(!key(0x36, false));
        assert(left == 0 && right == 0);
        assert(!key(0x36, true));
        assert(!key(0x36, false));
        assert(left == 0 && right == 1);
        const auto begun = hotkeys.execute("overlay.hotkey.capture.begin", "{}");
        assert(begun.code == OVL_OK);
        const auto capture = nlohmann::json::parse(begun.json).at("capture").get<uint64_t>();
        assert(key(0x2a, true));
        assert(key(0x2a, false));
        const auto captured = hotkeys.execute("overlay.hotkey.capture.get",
            nlohmann::json{{"capture", capture}}.dump());
        assert(captured.code == OVL_OK && nlohmann::json::parse(captured.json).at("key").at("key") == 0xa0);
        assert(left == 0);
        assert(hotkeys.execute("overlay.hotkey.capture.end", nlohmann::json{{"capture", capture}}.dump()).code == OVL_OK);
        const auto begun_again = hotkeys.execute("overlay.hotkey.capture.begin", "{}");
        const auto capture_again = nlohmann::json::parse(begun_again.json).at("capture").get<uint64_t>();
        assert(hotkeys.input().dispatch({overlay::RoutedInputKind::Keyboard, 0, 'J', 0, 0, 0, 0, true}).consumed);
        assert(hotkeys.execute("overlay.hotkey.capture.end",
            nlohmann::json{{"capture", capture_again}}.dump()).code == OVL_OK);
        assert(hotkeys.input().dispatch({overlay::RoutedInputKind::Keyboard, 0, 'J', 0, 0, 0, 0, false}).consumed);
    }
    {
        overlay::ControlPlane held;
        bool state = false;
        int calls = 0;
        held.commands().register_command({"test.hold.set", "Set held state", OVL_COMMAND_ARGUMENT_BOOL},
            [&state, &calls](const std::string& args) {
                state = nlohmann::json::parse(args).get<bool>();
                ++calls;
                return overlay::CommandResult{OVL_OK, nlohmann::json(state).dump(), {}};
            }, 0);
        std::string error;
        assert(held.hotkeys().register_default({{"id", "focused-hold"}, {"key", 'Q'},
            {"context", "focus"}, {"mode", "hold"}, {"command", "test.hold.set"},
            {"down", true}, {"up", false}}, &error));
        overlay::RoutedInputEvent event{overlay::RoutedInputKind::Keyboard, 0, 'Q', 0, 0, 0, 0,
            true, 1, 42, 43, 1, {}};
        assert(held.input().dispatch(event).consumed && state);
        held.hotkeys().cancel_non_global();
        assert(!state && calls == 2);
        event.pressed = false;
        assert(held.input().dispatch(event).consumed && calls == 2);
    }
    {
        const auto root = std::filesystem::temp_directory_path() / "overlay_distribution_test";
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
        for (const std::string id : {"kept", "retired", "custom"}) {
            std::filesystem::create_directories(root / id);
            std::ofstream(root / id / "plugin.json") << nlohmann::json{
                {"id", id}, {"version", "1"}, {"kind", "script"}, {"entry", "plugin.mjs"}};
            std::ofstream(root / id / "plugin.mjs") << "export function activate() {}";
        }
        {
            overlay::ControlPlane catalog;
            catalog.plugin_catalog().set_root(root / "registry");
            const auto manifest = root / "bundled-plugins.json";
            std::ofstream(manifest) << R"({"packages":[{"path":"kept","enabled":false},{"path":"retired","enabled":false}]})";
            std::string error;
            assert(catalog.plugin_catalog().sync_distribution(manifest, &error));
            assert(catalog.plugin_catalog().link(root / "custom", "custom", "1", "script", false, &error));
            const auto before = nlohmann::json::parse(catalog.plugin_catalog().to_json());
            assert(before.size() == 3);
            std::ofstream(manifest) << R"({"packages":[{"path":"kept"},{"path":"missing"}]})";
            assert(!catalog.plugin_catalog().sync_distribution(manifest, &error));
            assert(nlohmann::json::parse(catalog.plugin_catalog().to_json()) == before);
            std::ofstream(manifest) << R"({"packages":[{"path":"kept"}]})";
            assert(catalog.plugin_catalog().sync_distribution(manifest, &error));
            const auto after = nlohmann::json::parse(catalog.plugin_catalog().to_json());
            assert(after.size() == 2);
            for (const auto& package : after) {
                assert(package.at("id") != "retired");
                assert(!package.at("enabled").get<bool>());
            }
            assert(std::filesystem::exists(root / "custom" / "plugin.json"));
        }
        {
            overlay::ControlPlane restored;
            restored.plugin_catalog().set_root(root / "registry");
            const auto packages = nlohmann::json::parse(restored.plugin_catalog().to_json());
            assert(packages.size() == 2);
            for (const auto& package : packages) assert(package.at("id") != "retired");
        }
        std::filesystem::remove_all(root, ignored);
    }
#if defined(_WIN32) && defined(OVERLAY_SOURCE_DIR)
    {
        const auto root = std::filesystem::temp_directory_path() / "overlay_script_plugin_test";
        std::error_code cleanup_error;
        std::filesystem::remove_all(root, cleanup_error);
        std::filesystem::create_directories(root);
        {
            std::ofstream manifest(root / "plugin.json");
            manifest << R"({"entry":"plugin.mts","backgroundService":true})";
            std::ofstream script(root / "plugin.mts");
            script << R"JS(import {spawn} from 'node:child_process';
            export async function activate(overlay: any) {
                let hits = 0;
                overlay.commands.register('script.test.child', 'spawn a descendant for unload test', () => {
                    const child=spawn(process.execPath,['-e','setInterval(()=>{},1000)'],{stdio:'ignore',windowsHide:true});
                    return {pid:child.pid};
                });
                overlay.commands.register('script.test.increment', 'increment through host binding', () => ({hits: ++hits}));
                overlay.commands.register('script.test.status', 'test script status', () => ({hits}), {inputSchema:{type:'object',additionalProperties:false},outputSchema:{type:'object',required:['hits'],properties:{hits:{type:'integer'}}}});
                await overlay.host.call('overlay.hotkey.default.register', {
                    id: `${overlay.plugin.id}.increment`, key: 75, modifiers: 2, context: 'global', mode: 'press',
                    steps: [{command: 'script.test.increment'}]
                });
            })JS";
        }
        overlay::ControlPlane scripted;
        scripted.script_plugins().set_runner_path(std::filesystem::path(OVERLAY_SOURCE_DIR) / "src/script/plugin_runner.mjs");
        std::string script_error;
        assert(scripted.script_plugins().load(root, "script-test", "1.0.0", &script_error));
        const auto script_description = nlohmann::json::parse(scripted.execute("overlay.commands.describe", R"({"name":"script.test.status"})").json);
        assert(script_description.at("inputSchema").at("additionalProperties") == false);
        assert(script_description.at("outputSchema").at("required").at(0) == "hits");
        assert(scripted.execute("script.test.status", R"({"unexpected":true})").code == OVL_INVALID_ARGUMENT);
        const auto owned_node = scripted.execute_on_main("overlay.scene.node.create",
            R"({"name":"script-owned-node"})", {}, "script-test");
        assert(owned_node.code == OVL_OK);
        const auto owned_id = nlohmann::json::parse(owned_node.json).at("id").get<ovl_id>();
        assert(scripted.scene_entity_owners().at(owned_id) == "script-test");
        scripted.input().dispatch({overlay::RoutedInputKind::Keyboard, 0, 0x11, 0, 0, 1, 0, true});
        const auto hotkey = scripted.input().dispatch({overlay::RoutedInputKind::Keyboard, 0, 'K', 0, 0, 2, 0, true});
        assert(hotkey.consumed);
        const auto script_status = scripted.execute("script.test.status", "{}");
        assert(script_status.code == OVL_OK);
        assert(nlohmann::json::parse(script_status.json).at("hits") == 1);
        const auto child_result = scripted.execute("script.test.child", "{}");
        assert(child_result.code == OVL_OK);
        const auto child_pid = nlohmann::json::parse(child_result.json).at("pid").get<DWORD>();
        HANDLE descendant = OpenProcess(SYNCHRONIZE, FALSE, child_pid);
        assert(descendant);
        assert(scripted.script_plugins().stop("script-test", &script_error));
        assert(WaitForSingleObject(descendant, 2000) == WAIT_OBJECT_0);
        CloseHandle(descendant);
        const auto after_script_stop = scripted.scene().snapshot();
        assert(std::none_of(after_script_stop.nodes.begin(), after_script_stop.nodes.end(),
            [owned_id](const auto& node) { return node.id == owned_id; }));
        assert(!scripted.scene_entity_owners().contains(owned_id));
        assert(scripted.execute("script.test.status", "{}").code == OVL_NOT_FOUND);
        const auto catalog_root = std::filesystem::temp_directory_path() / "overlay_plugin_catalog_test";
        std::filesystem::remove_all(catalog_root, cleanup_error);
        scripted.plugin_catalog().set_root(catalog_root);
        assert(scripted.plugin_catalog().install(root, "catalog-test", "1.0.0", "script", true, &script_error));
        assert(scripted.execute("script.test.status", "{}").code == OVL_OK);
        assert(scripted.plugin_catalog().disable("catalog-test", &script_error));
        assert(scripted.execute("script.test.status", "{}").code == OVL_NOT_FOUND);
        assert(scripted.plugin_catalog().enable("catalog-test", "1.0.0", &script_error));
        assert(scripted.execute("script.test.status", "{}").code == OVL_OK);
        assert(scripted.plugin_catalog().install(root, "catalog-test", "2.0.0", "script", true, &script_error));
        const auto broken = root / "broken";
        std::filesystem::create_directories(broken);
        { std::ofstream manifest(broken / "plugin.json"); manifest << R"({"entry":"missing.mts"})"; }
        assert(!scripted.plugin_catalog().install(broken, "catalog-test", "3.0.0", "script", true, &script_error));
        const auto catalog = nlohmann::json::parse(scripted.plugin_catalog().to_json());
        assert(std::any_of(catalog.begin(), catalog.end(), [](const nlohmann::json& package) {
            return package.value("id", "") == "catalog-test" && package.value("backgroundService", false);
        }));
        assert(std::count_if(catalog.begin(), catalog.end(), [](const nlohmann::json& package) {
            return package.value("enabled", false);
        }) == 1);
        assert(std::any_of(catalog.begin(), catalog.end(), [](const nlohmann::json& package) {
            return package.value("version", "") == "2.0.0" && package.value("enabled", false);
        }));
        assert(std::any_of(catalog.begin(), catalog.end(), [](const nlohmann::json& package) {
            return package.value("version", "") == "3.0.0" && !package.value("enabled", true);
        }));
        assert(scripted.execute("script.test.status", "{}").code == OVL_OK);
        assert(!scripted.plugin_catalog().enable("catalog-test", "3.0.0", &script_error));
        assert(scripted.execute("script.test.status", "{}").code == OVL_OK);
        const auto registry_before_failure = [&] {
            std::ifstream input(catalog_root / "registry.json");
            return nlohmann::json::parse(input);
        }();
        const auto inject_save_failure = [&] {
            std::filesystem::create_directory(catalog_root / "registry.json.tmp");
            std::ofstream(catalog_root / "registry.json.tmp/block") << "keep directory nonempty";
        };
        const auto clear_save_failure = [&] {
            std::filesystem::remove_all(catalog_root / "registry.json.tmp");
            std::ifstream input(catalog_root / "registry.json");
            assert(nlohmann::json::parse(input) == registry_before_failure);
        };
        inject_save_failure();
        assert(!scripted.plugin_catalog().install(root, "catalog-test", "4.0.0", "script", true, &script_error));
        assert(scripted.execute("script.test.status", "{}").code == OVL_OK);
        assert(!std::filesystem::exists(catalog_root / "packages/catalog-test/4.0.0"));
        clear_save_failure();
        inject_save_failure();
        assert(!scripted.plugin_catalog().enable("catalog-test", "1.0.0", &script_error));
        assert(scripted.execute("script.test.status", "{}").code == OVL_OK);
        const auto after_failed_enable = nlohmann::json::parse(scripted.plugin_catalog().to_json());
        assert(std::any_of(after_failed_enable.begin(), after_failed_enable.end(), [](const nlohmann::json& package) {
                return package.value("version", "") == "2.0.0" && package.value("enabled", false);
            }));
        clear_save_failure();
        inject_save_failure();
        assert(!scripted.plugin_catalog().disable("catalog-test", &script_error));
        assert(scripted.execute("script.test.status", "{}").code == OVL_OK);
        clear_save_failure();
        inject_save_failure();
        assert(!scripted.plugin_catalog().remove("catalog-test", "2.0.0", &script_error));
        assert(scripted.execute("script.test.status", "{}").code == OVL_OK);
        assert(std::filesystem::exists(catalog_root / "packages/catalog-test/2.0.0/plugin.json"));
        clear_save_failure();
        // Simulate process shutdown: stop the child without changing the persisted enabled selection.
        assert(scripted.script_plugins().stop("catalog-test", &script_error));
        // The catalog survives this control plane; its enabled package must be restored by a new host.
        {
            overlay::ControlPlane recovered;
            recovered.script_plugins().set_runner_path(std::filesystem::path(OVERLAY_SOURCE_DIR) / "src/script/plugin_runner.mjs");
            recovered.plugin_catalog().set_root(catalog_root);
            assert(recovered.plugin_catalog().restore(&script_error));
            assert(recovered.execute("script.test.status", "{}").code == OVL_OK);
        assert(recovered.plugin_catalog().remove("catalog-test", "2.0.0", &script_error));
        assert(recovered.execute("script.test.status", "{}").code == OVL_NOT_FOUND);
        }
        {
            overlay::ControlPlane linked;
            linked.script_plugins().set_runner_path(std::filesystem::path(OVERLAY_SOURCE_DIR) / "src/script/plugin_runner.mjs");
            linked.plugin_catalog().set_root(catalog_root / "links");
            assert(linked.plugin_catalog().link(root, "link-test", "1.0.0", "script", true, &script_error));
            const auto linked_json = nlohmann::json::parse(linked.plugin_catalog().to_json());
            assert(linked_json.at(0).value("linked", false));
            assert(linked.plugin_catalog().remove("link-test", "1.0.0", &script_error));
            assert(std::filesystem::exists(root / "plugin.json"));
        }
        {
            const auto archive = catalog_root / "archive-test.zip";
            const auto quote = [](const std::filesystem::path& path) {
                std::wstring value = path.wstring();
                std::wstring escaped;
                for (const wchar_t character : value) {
                    if (character == L'\'') escaped += L"''";
                    else escaped += character;
                }
                return escaped;
            };
            const std::wstring command = L"powershell.exe -NoLogo -NoProfile -NonInteractive -Command \"Compress-Archive -Path '" +
                quote(root / L"*") + L"' -DestinationPath '" + quote(archive) + L"' -Force\"";
            assert(_wsystem(command.c_str()) == 0);
            assert(scripted.plugin_catalog().install(archive, "archive-test", "1.0.0", "script", true, &script_error));
            assert(scripted.execute("script.test.status", "{}").code == OVL_OK);
            assert(scripted.plugin_catalog().remove("archive-test", "1.0.0", &script_error));
            assert(std::filesystem::exists(archive));
        }
        std::filesystem::remove_all(root, cleanup_error);
        std::filesystem::remove_all(catalog_root, cleanup_error);
    }
    {
        const auto root = std::filesystem::temp_directory_path() / "overlay_plugin_scopes_test";
        std::error_code cleanup_error;
        std::filesystem::remove_all(root, cleanup_error);
        std::filesystem::create_directories(root / "source");
        { std::ofstream manifest(root / "source/plugin.json"); manifest << R"({"entry":"plugin.mts"})"; }
        { std::ofstream script(root / "source/plugin.mts");
          script << R"JS(export function activate(overlay: any) {
              overlay.commands.register('scopes.test.status', 'scope status', () => ({active: true}));
          })JS"; }
        std::string error;
        const auto runner = std::filesystem::path(OVERLAY_SOURCE_DIR) / "src/script/plugin_runner.mjs";
        {
            overlay::ControlPlane first;
            first.script_plugins().set_runner_path(runner);
            first.plugin_catalog().set_root(root / "global");
            first.plugin_catalog().set_profile_root(root / "profile-a");
            assert(first.execute("overlay.package.install", nlohmann::json{{"source", (root / "source").string()},
                {"id", "scoped-test"}, {"version", "1"}, {"kind", "script"}, {"enable", true},
                {"scope", "profile"}}.dump()).code == OVL_OK);
            assert(first.execute("scopes.test.status", "{}").code == OVL_OK);
            assert(first.plugin_catalog().install(root / "source", "scoped-test", "1", "script", true, &error));
            const auto installed = nlohmann::json::parse(first.plugin_catalog().to_json());
            assert(installed.size() == 2);
            assert(std::any_of(installed.begin(), installed.end(), [](const auto& item) {
                return item.at("scope") == "global" && item.at("active") == true;
            }));
            assert(std::any_of(installed.begin(), installed.end(), [](const auto& item) {
                return item.at("scope") == "profile" && item.at("shadowed") == true;
            }));
            assert(first.plugin_catalog().disable("scoped-test", &error));
            assert(first.execute("scopes.test.status", "{}").code == OVL_OK);
            assert(first.plugin_catalog().enable("scoped-test", "1", &error));
            const auto profile_entry = root / "profile-a/packages/scoped-test/1/plugin.mts";
            std::filesystem::remove(profile_entry);
            assert(!first.plugin_catalog().disable("scoped-test", &error));
            assert(first.execute("scopes.test.status", "{}").code == OVL_OK);
            assert(!first.plugin_catalog().remove("scoped-test", "1", &error));
            assert(first.execute("scopes.test.status", "{}").code == OVL_OK);
            assert(std::filesystem::exists(root / "global/packages/scoped-test/1/plugin.json"));
            std::filesystem::copy_file(root / "source/plugin.mts", profile_entry);
            assert(first.plugin_catalog().install(root / "source", "scoped-test", "2", "script", false, &error));
            assert(first.plugin_catalog().remove("scoped-test", "1", &error));
            assert(first.execute("scopes.test.status", "{}").code == OVL_OK);
            assert(first.plugin_catalog().remove("scoped-test", "2", &error));
            assert(first.plugin_catalog().install(root / "source", "shared-test", "1", "script", false, &error));
            assert(first.script_plugins().stop("scoped-test", &error));
        }
        {
            overlay::ControlPlane other;
            other.script_plugins().set_runner_path(runner);
            other.plugin_catalog().set_root(root / "global");
            other.plugin_catalog().set_profile_root(root / "profile-b");
            assert(other.plugin_catalog().restore(&error));
            const auto installed = nlohmann::json::parse(other.plugin_catalog().to_json());
            assert(installed.size() == 1 && installed[0].at("id") == "shared-test");
            assert(other.execute("scopes.test.status", "{}").code == OVL_NOT_FOUND);
        }
        {
            overlay::ControlPlane first;
            first.script_plugins().set_runner_path(runner);
            first.plugin_catalog().set_root(root / "global");
            first.plugin_catalog().set_profile_root(root / "profile-a");
            first.plugin_catalog().reserve_global_id("scoped-test");
            assert(!first.plugin_catalog().install(root / "source", "scoped-test", "2", "script", true, &error));
            assert(first.plugin_catalog().restore(&error));
            assert(first.execute("scopes.test.status", "{}").code == OVL_NOT_FOUND);
            const auto reserved = nlohmann::json::parse(first.plugin_catalog().to_json());
            assert(std::any_of(reserved.begin(), reserved.end(), [](const auto& item) {
                    return item.at("id") == "scoped-test" && item.at("shadowed") == true;
                }));
        }
        {
            overlay::ControlPlane first;
            first.script_plugins().set_runner_path(runner);
            first.plugin_catalog().set_root(root / "global");
            first.plugin_catalog().set_profile_root(root / "profile-a");
            assert(first.plugin_catalog().restore(&error));
            assert(first.execute("scopes.test.status", "{}").code == OVL_OK);
            assert(nlohmann::json::parse(first.plugin_catalog().to_json()).size() == 2);
        }
        std::filesystem::remove_all(root, cleanup_error);
    }
#endif
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
