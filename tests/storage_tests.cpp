#include <overlay/browser_profiles.h>
#include <overlay/browser_history.h>
#include <overlay/control_plane.h>
#include <overlay/json_file.h>
#include <overlay/runtime_settings.h>
#include <overlay/workspace_store.h>

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <thread>
#include <nlohmann/json.hpp>

using nlohmann::json;
namespace {
struct TestDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("overlay-storage-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    TestDirectory() { std::filesystem::create_directory(path); }
    ~TestDirectory() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};
json read(const std::filesystem::path& path) {
    json value;
    std::string error;
    assert(overlay::read_json_file(path, value, &error));
    return value;
}
void write(const std::filesystem::path& path, const json& value) {
    std::string error;
    assert(overlay::write_json_file(path, value, &error));
}
}

int main() {
    TestDirectory directory;
    const auto& root = directory.path;
    std::string error;
    {
        const auto path = root / "atomic.json";
        write(path, {{"value", 1}});
        write(path, {{"value", 2}});
        assert(read(path).at("value") == 2);
        assert(read(root / "atomic.json.bak").at("value") == 1);
        std::filesystem::create_directory(root / "atomic.json.tmp");
        assert(!overlay::write_json_file(path, json{{"value", 3}}, &error));
        assert(read(path).at("value") == 2);
        assert(std::filesystem::is_directory(root / "atomic.json.tmp"));
    }
    {
        overlay::BrowserProfiles profiles;
        assert(profiles.open(root / "fresh", {}, &error));
        assert(profiles.active() == "default");
        assert(profiles.storage_paths().root == root / "fresh/chromium");
        assert(profiles.storage_paths().browsing == root / "fresh/chromium/Default");
        assert(profiles.storage_paths().manager.parent_path() == profiles.storage_paths().root);
        assert(read(root / "fresh/profiles.json").at("version") == 2);
        assert(!profiles.create("../bad", "Bad", &error));
        assert(!profiles.create("ABC", "Bad", &error));
        assert(!profiles.create("default", "Duplicate", &error));
        assert(profiles.create("work", "Work", &error));
        assert(profiles.select("work", &error));
        assert(profiles.active() == "default" && profiles.selected() == "work");
        const auto default_database = profiles.database_path();
        overlay::WorkspaceStore original;
        original.set_path(default_database);
        assert(original.load(&error));
        assert(original.create_workspace("Personal", &error));

        overlay::BrowserProfiles restarted;
        assert(restarted.open(root / "fresh", {}, &error));
        assert(restarted.active() == "work");
        assert(restarted.storage_paths().browsing == root / "fresh/chromium/Profile-work");
        assert(restarted.storage_paths().manager == profiles.storage_paths().manager);
        assert(restarted.database_path() != default_database);
        overlay::WorkspaceStore work;
        work.set_path(restarted.database_path());
        assert(work.load(&error) && work.workspaces().empty());
        assert(work.create_workspace("Work", &error));
        assert(original.load(&error) && original.workspaces().front().name == "Personal");
        overlay::BrowserProfiles override;
        assert(override.open(root / "fresh", "default", &error));
        assert(override.active() == "default" && override.selected() == "work");
        overlay::BrowserProfiles unknown;
        assert(!unknown.open(root / "fresh", "not-found", &error));

        std::filesystem::create_directory(root / "fresh/profiles.json.tmp");
        assert(!restarted.create("failed", "Failed", &error));
        assert(restarted.list().size() == 2);
        assert(!restarted.select("default", &error));
        assert(restarted.selected() == "work");
        auto future = read(root / "fresh/profiles.json");
        std::filesystem::remove(root / "fresh/profiles.json.tmp");
        future["version"] = 99;
        write(root / "fresh/profiles.json", future);
        overlay::BrowserProfiles newer;
        assert(!newer.open(root / "fresh", {}, &error));
        assert(!newer.create("overwrite", "Must not write", &error));
        assert(read(root / "fresh/profiles.json") == future);
        future["version"] = 1;
        write(root / "fresh/profiles.json", future);
        overlay::BrowserProfiles older;
        assert(!older.open(root / "fresh", {}, &error));
        assert(read(root / "fresh/profiles.json") == future);
    }
    {
        std::filesystem::create_directories(root / "obsolete/Default");
        overlay::BrowserProfiles obsolete;
        assert(!obsolete.open(root / "obsolete", {}, &error));
        assert(!std::filesystem::exists(root / "obsolete/profiles.json"));
    }
    {
        const auto path = root / "browser.db";
        write(root / "workspaces.json", {{"tabs", json::array({{{"url", "https://discarded.test"}}})}});
        overlay::WorkspaceStore store;
        store.set_path(path);
        assert(store.load(&error));
        assert(store.workspaces().empty());
        const auto first = store.create_workspace("First", &error);
        assert(first && first->id == 1);
        assert(store.select_workspace(first->id, &error));
        const auto second = store.create_workspace("Second", &error);
        assert(second && second->id == 2);
        const auto tab = store.create_tab(second->id, "about:blank", "Blank", &error);
        assert(tab && tab->id == 1);
        assert(store.select_workspace(first->id, &error));
        overlay::WorkspaceStore restarted;
        restarted.set_path(path);
        assert(restarted.load(&error));
        assert(restarted.active_workspace() == first->id);
        assert(store.update_tab(tab->id, "https://example.test/final", "Final", true));
        assert(store.flush(&error));
        auto placement = store.tab(tab->id)->transform;
        placement[12] = 42.0f;
        assert(store.update_tab_placement(tab->id, true, placement, &error));
        overlay::WorkspaceStore placed;
        placed.set_path(path);
        assert(placed.load(&error));
        assert(placed.tab(tab->id)->pinned && placed.tab(tab->id)->transform[12] == 42.0f);
        assert(store.update_tab(tab->id, "https://example.test/final", "Final", true));
        assert(restarted.tab(tab->id)->url == "https://example.test/final");
        assert(store.archive_tab(tab->id, true, &error));
        assert(store.tabs(second->id).empty());
        assert(store.archived_tabs().size() == 1 && store.archived_tabs(1, 1).empty());
        assert(store.archive_tab(tab->id, false, &error));
        assert(store.tabs(second->id).size() == 1);
        assert(!store.update_tab_placement(UINT64_MAX, true, placement, &error));

        std::filesystem::create_directory(root / "invalid.db");
        assert(store.select_workspace(second->id, &error));
        assert(store.select_workspace(first->id, &error));
        assert(store.active_workspace() == first->id);
        overlay::WorkspaceStore invalid;
        invalid.set_path(root / "invalid.db");
        assert(!invalid.load(&error));
    }
    {
        const auto path = root / "transactions.db";
        overlay::WorkspaceStore store;
        store.set_path(path);
        assert(store.load(&error));
        const auto first = store.create_workspace("First", &error);
        const auto second = store.create_workspace("Second", &error);
        assert(first && second);
        const auto active = store.create_tab(first->id, "about:blank", "Active", &error);
        const auto fallback = store.create_tab(first->id, "about:blank", "Fallback", &error);
        assert(active && fallback && store.select_tab(first->id, active->id));

        overlay::SqliteStore writer;
        assert(writer.open(path, &error));
        assert(writer.exec("PRAGMA busy_timeout=50", &error));
        const auto assert_unlocked = [&] {
            assert(writer.exec("INSERT INTO app_state(key,value) VALUES('probe',1) ON CONFLICT(key) DO UPDATE SET value=value+1", &error));
        };
        assert(!store.move_tab(active->id, UINT64_MAX, 0));
        assert_unlocked();
        assert(store.create_workspace("After invalid move", &error));
        assert(store.move_tab(active->id, second->id, 0));
        assert(store.workspace(first->id)->active_tab == fallback->id);
        assert(store.move_tab(fallback->id, second->id, 1));
        assert(store.workspace(first->id)->active_tab == 0);
        assert(store.select_tab(second->id, active->id));

        // Fail the second write after the operation has already changed a row.
        assert(writer.exec("CREATE TRIGGER fail_selection BEFORE UPDATE ON app_state WHEN NEW.key='active_workspace' BEGIN SELECT RAISE(ABORT,'injected selection failure'); END", &error));
        assert(!store.select_workspace(first->id, &error));
        assert(store.active_workspace() == second->id);
        assert_unlocked();
        const auto count = store.workspaces().size();
        assert(!store.create_workspace("Must roll back", &error));
        assert(store.workspaces().size() == count);
        assert_unlocked();
        assert(!store.select_tab(second->id, fallback->id));
        assert(store.workspace(second->id)->active_tab == active->id);
        assert_unlocked();
        std::vector<overlay::TabRecord> removed;
        assert(!store.remove_workspace(second->id, &removed, &error));
        assert(removed.empty() && store.workspace(second->id) && store.tab(active->id));
        assert_unlocked();
        assert(writer.exec("DROP TRIGGER fail_selection", &error));

        assert(writer.exec("CREATE TRIGGER fail_active_tab BEFORE UPDATE OF active_tab ON workspaces BEGIN SELECT RAISE(ABORT,'injected tab selection failure'); END", &error));
        assert(!store.create_tab(second->id, "about:blank", "Must roll back", &error));
        assert(store.tabs(second->id).size() == 2);
        assert_unlocked();
        assert(!store.archive_tab(active->id, true, &error));
        assert(!store.tab(active->id)->archived);
        assert_unlocked();
        assert(!store.remove_tab(active->id));
        assert(store.tab(active->id));
        assert_unlocked();
        assert(!store.move_tab(active->id, first->id, 0));
        assert(store.tab(active->id)->workspace == second->id);
        assert_unlocked();
        assert(writer.exec("DROP TRIGGER fail_active_tab", &error));

        assert(store.update_tab_last_used(active->id, 1, &error));
        assert(store.archive_tab(active->id, true, &error));
        assert(store.tab(active->id)->last_used == 1);
        const auto restored_at = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        assert(store.archive_tab(active->id, false, &error));
        assert(store.tab(active->id)->last_used >= restored_at);
        overlay::WorkspaceStore reopened;
        reopened.set_path(path);
        assert(reopened.load(&error));
        assert(!reopened.tab(active->id)->archived && reopened.tab(active->id)->last_used >= restored_at);
    }
    {
        const auto path = root / "history.db";
        overlay::BrowserHistory history;
        history.set_path(path);
        assert(history.load(&error));
        assert(history.record("https://example.test", "Example", 100, &error));
        assert(history.record("https://example.test/next", "Next", 200, &error));
        overlay::BrowserHistory restored;
        restored.set_path(path);
        assert(restored.load(&error));
        assert(restored.recent().size() == 2);
        assert(restored.recent().front().url == "https://example.test/next");
        assert(restored.clear(&error) && restored.recent().empty());
    }
    {
        const auto path = root / "settings.json";
        write(path, {{"version", 1}, {"maxFrameRate", 120}, {"excludeFromCapture", true}});
        overlay::RuntimeSettings settings;
        settings.set_path(path);
        assert(settings.load(&error) && settings.snapshot().max_frame_rate == 120);
        assert(settings.snapshot().global_opacity == 1.0f);
        assert(!settings.snapshot().shared_input && !settings.snapshot().shared_mouse_input);
        auto configured = settings.snapshot();
        configured.clipboard_retention_days = 14;
        configured.global_opacity = .45f;
        configured.shared_input = true;
        configured.shared_mouse_input = true;
        assert(configured.desktop_view_bounds == overlay::OutputClip{});
        configured.desktop_view_bounds.bounds = {.1f, .2f, .9f, .8f};
        assert(settings.update(configured, &error));
        overlay::RuntimeSettings restored;
        restored.set_path(path);
        assert(restored.load(&error) && restored.snapshot().clipboard_retention_days == 14);
        assert(restored.snapshot().desktop_view_bounds == configured.desktop_view_bounds);
        assert(restored.snapshot().global_opacity == .45f);
        assert(restored.snapshot().shared_input && restored.snapshot().shared_mouse_input);
        const auto persisted = read(path);
        for (const bool keyboard : {false, true}) for (const bool mouse : {false, true}) {
            auto changed = configured;
            changed.shared_input = keyboard;
            changed.shared_mouse_input = mouse;
            assert(restored.update(changed, &error));
            overlay::RuntimeSettings restarted;
            restarted.set_path(path);
            assert(restarted.load(&error));
            assert(restarted.snapshot().shared_input == keyboard && restarted.snapshot().shared_mouse_input == mouse);
        }
        for (float invalid : {-0.1f, 1.1f, std::numeric_limits<float>::infinity(),
                              std::numeric_limits<float>::quiet_NaN()}) {
            auto rejected = configured;
            rejected.global_opacity = invalid;
            assert(!restored.update(rejected, &error));
            assert(restored.snapshot().global_opacity == .45f && read(path) == persisted);
        }
        for (float opacity : {0.0f, 1.0f}) {
            auto boundary = configured;
            boundary.global_opacity = opacity;
            assert(restored.update(boundary, &error));
            assert(restored.load(&error) && restored.snapshot().global_opacity == opacity);
        }
        assert(restored.update(configured, &error));
        std::filesystem::create_directory(root / "settings.json.tmp");
        auto unsaved = configured;
        unsaved.global_opacity = .2f;
        unsaved.shared_input = false;
        unsaved.shared_mouse_input = false;
        assert(!restored.update(unsaved, &error));
        assert(restored.snapshot().global_opacity == .45f && read(path) == persisted);
        assert(restored.snapshot().shared_input && restored.snapshot().shared_mouse_input);
        std::filesystem::remove(root / "settings.json.tmp");
        for (const json invalid : {json(-.1), json(1.1), json("0.5"), json(nullptr), json(true)}) {
            auto corrupted = persisted;
            corrupted["globalOpacity"] = invalid;
            write(path, corrupted);
            assert(!restored.load(&error));
            assert(restored.snapshot().global_opacity == .45f);
        }
        write(path, {{"version", 2}, {"maxFrameRate", 120}});
        assert(restored.load(&error) && restored.snapshot().global_opacity == 1.0f);
        assert(!restored.snapshot().shared_input && !restored.snapshot().shared_mouse_input);
        write(path, persisted);
        assert(restored.load(&error));
        auto combined = persisted;
        combined.erase("sharedMouseInput");
        write(path, combined);
        assert(restored.load(&error) && restored.snapshot().shared_input && restored.snapshot().shared_mouse_input);
        for (const char* field : {"sharedInput", "sharedMouseInput"})
            for (const json invalid : {json(1), json("true"), json(nullptr)}) {
                auto corrupted = persisted;
                corrupted[field] = invalid;
                write(path, corrupted);
                assert(!restored.load(&error) && restored.snapshot().shared_input && restored.snapshot().shared_mouse_input);
            }
        write(path, persisted);
        assert(restored.load(&error));
        auto invalid_bounds = configured;
        invalid_bounds.desktop_view_bounds.bounds[0] = 1;
        assert(!restored.update(invalid_bounds, &error));
        assert(restored.snapshot().desktop_view_bounds == configured.desktop_view_bounds);
        write(path, {{"maxFrameRate", 120}, {"excludeFromCapture", true}});
        assert(!settings.load(&error));
        assert(!settings.update_max_frame_rate(60, &error));
        const json future{{"version", 99}, {"maxFrameRate", 30}};
        write(path, future);
        assert(!settings.load(&error));
        assert(!settings.update_max_frame_rate(60, &error));
        assert(settings.snapshot().max_frame_rate == 120 && read(path) == future);
        std::ofstream(path, std::ios::trunc) << "{broken";
        assert(!settings.load(&error));
        assert(!settings.update_exclude_from_capture(false, &error));
        assert(std::filesystem::file_size(path) == 7);
    }
    {
        overlay::ControlPlane control;
        control.bind_main_thread();
        control.commands().register_command({"test.caller", "caller", 0}, [&](const std::string&) {
            return overlay::CommandResult{OVL_OK, control.current_caller(), {}};
        }, 0);
        control.commands().register_command({"test.nested", "nested", 0}, [&](const std::string&) {
            assert(control.current_caller() == "outer");
            assert(control.execute_on_main("test.caller", "{}", {}, "inner").json == "inner");
            assert(control.current_caller() == "outer");
            return control.execute("test.caller", "{}");
        }, 0);
        assert(control.execute_on_main("test.nested", "{}", {}, "outer").json == "outer");
        assert(control.current_caller().empty());
        control.commands().register_command({"test.throw", "throw", 0}, [](const std::string&) -> overlay::CommandResult {
            throw std::runtime_error("expected failure");
        }, 0);
        assert(control.execute_on_main("test.throw", "{}", {}, "thrower").code == OVL_INTERNAL_ERROR);
        assert(control.current_caller().empty());
        std::atomic<bool> finished{false};
        std::thread worker([&] {
            assert(control.execute_on_main("test.nested", "{}", {}, "outer").json == "outer");
            finished = true;
        });
        while (!finished) { control.drain_main_thread_tasks(); std::this_thread::yield(); }
        worker.join();
        std::stop_source cancel;
        auto canceled = std::async(std::launch::async, [&] {
            return control.execute_on_main("test.caller", "{}", cancel.get_token(), "worker");
        });
        cancel.request_stop();
        assert(canceled.wait_for(std::chrono::seconds(1)) == std::future_status::ready);
        assert(canceled.get().code == OVL_BUSY);
        control.drain_main_thread_tasks();
        assert(control.current_caller().empty());
    }
}
