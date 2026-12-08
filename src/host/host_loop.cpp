#include <overlay/host_loop.h>
#include <algorithm>
#include <iostream>
#include <chrono>
namespace overlay {
void HostLoop::refresh_scene() {
    if (frame_snapshot.generation != control_plane.scene().generation() ||
        frame_snapshot.surface_generation != control_plane.scene().surface_generation())
        frame_snapshot = control_plane.scene().snapshot();
}
void HostLoop::validate_focus() {
    const auto target = input_coordinator.active_target();
    if (!target || target->domain != InputDomain::DesktopOverlay) return;
    refresh_scene();
    const auto& scene = frame_snapshot;
    const auto view = std::find_if(scene.views.begin(), scene.views.end(),
        [id=target->view](const auto& item) { return item.id == id; });
    bool valid = view != scene.views.end() && view->visible && view->interactive && view->opacity > 0 &&
        view->output == target->output && !view->overlay_parent && surface_pages.contains(view->surface) &&
        surface_pages.at(view->surface) == target->page;
    for (auto parent = valid ? view->node : 0; parent;) {
        const auto node = std::find_if(scene.nodes.begin(), scene.nodes.end(),
            [parent](const auto& item) { return item.id == parent; });
        if (node == scene.nodes.end() || !node->visible) { valid=false; break; }
        parent = node->parent;
    }
    if (!valid) input_coordinator.clear_overlay();
}
void HostLoop::dispatch_input() {
    const auto input_events = window.drain_input_events();
    for (const auto& raw : input_events) {
        if (!desktop_enabled && raw.kind != overlay::platform::InputEventKind::Keyboard) continue;
        if (raw.kind != overlay::platform::InputEventKind::Keyboard)
            desktop_input.raw_mouse(raw);
        overlay::RoutedInputKind kind = overlay::RoutedInputKind::MouseMove;
        switch (raw.kind) {
        case overlay::platform::InputEventKind::MouseButton: kind = overlay::RoutedInputKind::MouseButton; break;
        case overlay::platform::InputEventKind::MouseWheel: kind = overlay::RoutedInputKind::MouseWheel; break;
        case overlay::platform::InputEventKind::Keyboard: kind = overlay::RoutedInputKind::Keyboard; break;
        default: break;
        }
        const bool pressed = kind != overlay::RoutedInputKind::Keyboard || (raw.flags & RI_KEY_BREAK) == 0;
        input_coordinator.dispatch_raw({kind, raw.flags, raw.code, raw.value_x, raw.value_y,
            raw.timestamp, 0, pressed});
    }
}
void HostLoop::service_pages() {
    // Browser chrome opts into fixed-height edge layout. Reflow the viewport
    // instead of stretching an old texture; the backend skips unchanged sizes.
    for (const auto& view : frame_snapshot.views) {
        if (!view.edge_layout || !view.layout_width || !view.layout_height) continue;
        const auto page = surface_pages.find(view.surface);
        if (page == surface_pages.end()) continue;
        const auto surface = std::find_if(frame_snapshot.surfaces.begin(), frame_snapshot.surfaces.end(),
            [&view](const auto& item) { return item.id == view.surface; });
        if (surface != frame_snapshot.surfaces.end() && surface->width == view.layout_width && surface->height == view.layout_height) continue;
        control_plane.execute("overlay.page.resize", "{\"page\":" + std::to_string(page->second) +
            ",\"width\":" + std::to_string(view.layout_width) + ",\"height\":" + std::to_string(view.layout_height) + "}");
    }
    std::vector<ovl_id> outputs;
    for (const auto& item : frame_snapshot.outputs)
        if (item.id == desktop_output_id ? desktop_enabled : native_output_manager.output_visible(item.id))
            outputs.push_back(item.id);
    // Pixel updates do not change page consumption. Recompute only when scene
    // structure, desktop enablement or native-window visibility changes.
    if (visibility_generation != frame_snapshot.generation || outputs != visible_outputs ||
        visibility_desktop_enabled != desktop_enabled) {
        visible_outputs = std::move(outputs);
        visibility_generation = frame_snapshot.generation;
        visibility_desktop_enabled = desktop_enabled;
        consuming_pages.clear();
        std::unordered_map<ovl_id, const Node*> nodes;
        for (const auto& node : frame_snapshot.nodes) nodes.emplace(node.id, &node);
        for (const auto& view : frame_snapshot.views) {
            if (!view.visible || view.opacity <= 0 ||
                std::find(visible_outputs.begin(), visible_outputs.end(), view.output) == visible_outputs.end()) continue;
            bool visible = true;
            for (auto parent = view.node; parent;) {
                const auto node = nodes.find(parent);
                if (node == nodes.end() || !node->second->visible) { visible = false; break; }
                parent = node->second->parent;
            }
            if (visible) {
                const auto page = surface_pages.find(view.surface);
                if (page != surface_pages.end()) consuming_pages.insert(page->second);
            }
        }
        for (const auto& [page, surface] : page_surfaces) {
            (void)surface;
            cef.set_page_visible(page, consuming_pages.contains(page) || (desktop_enabled && plugin_pages.background(page)));
        }
    }
    browser_workspaces.tick(consuming_pages, std::chrono::system_clock::now());
}
void HostLoop::run() {
    using Clock = std::chrono::steady_clock;
    auto next_frame_deadline = Clock::now();
    std::string error;
    auto next_session_flush = next_frame_deadline;
    auto last_visual_work = next_frame_deadline;
    uint32_t last_frame_rate{};
    std::string last_session_error;
    uint64_t desktop_layout_revision{}, desktop_surface_revision{};
    ovl_id presented_focus{};
    bool last_desktop_enabled = false;
    bool desktop_has_content = false;
    float last_global_opacity = 1.0f;
    bool browser_pages_restored = false;
    // Host defaults are registered after the hook thread starts. Install the
    // current catalog before taking the notification baseline or routing input.
    keyboard_capture.set_global_bindings(control_plane.hotkeys().global_bindings());
    while (!window.should_close() && !control_plane.shutdown_requested()) {
        window.pump_messages();
        validate_focus();
        dispatch_input();
        view_frames.expire();
        if (clipboard_history.tick(runtime_settings.snapshot().clipboard_retention_days))
            plugin_pages.clipboard_changed();
        native_output_manager.collect_closed();
        control_plane.begin_frame();
        control_plane.drain_main_thread_tasks();
        plugin_pages.tick();
        catalog.tick();
        refresh_scene();
        validate_focus();
        const auto max_frame_rate = runtime_settings.snapshot().max_frame_rate;
        const auto frame_interval = std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(1.0 / static_cast<double>(max_frame_rate)));
        const auto now = Clock::now();
        if (max_frame_rate != last_frame_rate) {
            last_frame_rate = max_frame_rate;
            next_frame_deadline = now;
        }
        if (now >= next_session_flush) {
            std::string storage_error;
            if (!control_plane.workspaces().flush(&storage_error)) {
                if (storage_error != last_session_error) std::cerr << "workspace save failed: " << storage_error << '\n';
            }
            last_session_error = std::move(storage_error);
            next_session_flush = now + std::chrono::milliseconds(500);
        }
        service_pages();
#if defined(OVERLAY_WITH_CEF)
        cef.pump();
        // CEF must process its initial browser-context work before restoring
        // persisted tabs. Creating a browser while CefInitialize is still
        // draining startup tasks can leave Chromium's ZIP/component loader
        // with a null service and crash inside CefDoMessageLoopWork.
        if (!browser_pages_restored) {
            browser_workspaces.restore_pages();
            browser_pages_restored = true;
        }
#endif
        // CEF callbacks can import surfaces or show/hide popups during this pump.
        refresh_scene();
        validate_focus();
        control_plane.frame_applied(frame_snapshot.generation);
        const auto focus_snapshot = input_coordinator.input_focus();
        const float global_opacity = renderer.global_opacity();
        const ovl_id focus = focus_snapshot.active && focus_snapshot.active->domain == InputDomain::DesktopOverlay
            ? focus_snapshot.active->view : 0;
        const auto desktop = std::ranges::find(frame_snapshot.outputs, desktop_output_id, &Output::id);
        const bool desktop_dirty = desktop_enabled && desktop != frame_snapshot.outputs.end() &&
            (output.needs_present() || !last_desktop_enabled || desktop_layout_revision != desktop->layout_revision ||
             desktop_surface_revision != desktop->surface_revision || focus != presented_focus ||
             global_opacity != last_global_opacity ||
             (desktop_has_content && !IsWindowVisible(static_cast<HWND>(window.native_handle()))));
        const bool readback = renderer.has_pending_surface_frames();
        if (!desktop_enabled) last_desktop_enabled = false;
        if (now >= next_frame_deadline) {
            if (readback) renderer.service_surface_frames();
            if (desktop_dirty) {
                if (!output.begin_frame(renderer, &error) ||
                    !renderer.render(frame_snapshot, desktop->camera, desktop_output_id, &error, focus)) {
                    control_plane.frame_failed(error);
                } else {
                    control_plane.frame_ready(frame_snapshot.generation);
                    desktop_has_content = renderer.last_frame_has_content();
                    if (output.present(&error)) {
                        desktop_surface_revision = desktop->surface_revision;
                        desktop_layout_revision = desktop->layout_revision;
                        presented_focus = focus;
                        last_desktop_enabled = true;
                        last_global_opacity = global_opacity;
                        if (desktop_has_content) window.show();
                        else window.hide();
                        control_plane.frame_presented(frame_snapshot.generation);
                    } else control_plane.frame_failed(error);
                }
            }
            const bool native_presented = native_output_manager.render(frame_snapshot);
            if (native_presented && !desktop_dirty) control_plane.frame_presented(frame_snapshot.generation);
            if (native_presented || desktop_dirty || readback) {
                last_visual_work = now;
                next_frame_deadline = now + frame_interval;
            }
        }
        // CEF is externally pumped; its service cadence is independent of the
        // user's render cap. Captured input and queued commands wake immediately.
        uint32_t delay = Clock::now() - last_visual_work < std::chrono::milliseconds(250) ? 8u : 32u;
        if (now < next_frame_deadline || desktop_dirty || readback) {
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(next_frame_deadline - Clock::now()).count();
            delay = std::min(delay, static_cast<uint32_t>(std::clamp<int64_t>(remaining, 0, 50)));
        }
        window.wait_for_work(delay);
    }
}
}
