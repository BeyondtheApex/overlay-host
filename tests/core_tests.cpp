#include <overlay/control_plane.h>
#include <overlay/focus_controller.h>
#include <overlay/input_router.h>
#include <overlay/runtime_settings.h>
#if defined(_WIN32)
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

int main() {
    overlay::ControlPlane control;
    const auto status = control.execute("overlay.status", "{}");
    assert(status.code == OVL_OK);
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
        assert(control.execute("overlay.buffer.release", nlohmann::json{{"id", buffer_id}}.dump()).code == OVL_OK);
        assert(control.execute("overlay.buffer.query", nlohmann::json{{"id", buffer_id}}.dump()).code == OVL_INVALID_ARGUMENT);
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
        if (!renderer.initialize(64, 64, &render_error, rhi::Format::BGRA8Unorm)) {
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
                restored.tabs(workspace->id).front().url != "https://example.test/second")
                throw std::runtime_error("workspace data did not survive database reopen: " + store_error);

            const auto directory_target = root / "not-a-file";
            std::filesystem::create_directories(directory_target);
            overlay::WorkspaceStore failing;
            failing.set_path(directory_target);
            assert(!failing.load(&store_error));
            assert(failing.workspaces().empty());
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
            script << R"JS(export function activate(overlay: any) {
                let hits = 0;
                overlay.input.hotkey({virtualKey: 75, modifiers: 2, priority: 10, consume: true}, () => { hits += 1; return true; });
                overlay.commands.register('script.test.status', 'test script status', () => ({hits}));
            })JS";
        }
        overlay::ControlPlane scripted;
        scripted.script_plugins().set_runner_path(std::filesystem::path(OVERLAY_SOURCE_DIR) / "src/script/plugin_runner.mjs");
        std::string script_error;
        assert(scripted.script_plugins().load(root, "script-test", "1.0.0", &script_error));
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
        assert(scripted.script_plugins().stop("script-test", &script_error));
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
}
