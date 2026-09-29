#include <overlay/browser_profiles.h>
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
        const auto default_workspaces = profiles.workspace_path();
        overlay::WorkspaceStore original;
        original.set_path(default_workspaces);
        assert(original.create_workspace("Personal", &error));

        overlay::BrowserProfiles restarted;
        assert(restarted.open(root / "fresh", {}, &error));
        assert(restarted.active() == "work");
        assert(restarted.storage_paths().browsing == root / "fresh/chromium/Profile-work");
        assert(restarted.storage_paths().manager == profiles.storage_paths().manager);
        assert(restarted.workspace_path() != default_workspaces);
        overlay::WorkspaceStore work;
        work.set_path(restarted.workspace_path());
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
        const auto path = root / "workspaces.json";
        const json v2{{"version", 2}, {"nextWorkspace", 1}, {"nextTab", 1}, {"activeWorkspace", 3},
            {"workspaces", json::array({{{"id", 3}, {"name", "Legacy"}, {"order", 0}, {"activeTab", 5}}})},
            {"tabs", json::array({{{"id", 5}, {"workspace", 3}, {"url", "https://example.test"}, {"order", 0}}})}};
        write(path, v2);
        overlay::WorkspaceStore store;
        store.set_path(path);
        assert(store.load(&error));
        assert(read(path) == v2);
        assert(store.active_workspace() == 3);
        const auto second = store.create_workspace("Second", &error);
        assert(second && second->id == 4);
        assert(read(path).at("version") == 2);
        assert(read(root / "workspaces.json.bak") == v2);
        const auto tab = store.create_tab(second->id, "about:blank", "Blank", &error);
        assert(tab && tab->id == 6);
        assert(store.select_workspace(3, &error));
        overlay::WorkspaceStore restarted;
        restarted.set_path(path);
        assert(restarted.load(&error));
        assert(restarted.active_workspace() == 3);
        const auto before = read(path);
        assert(store.update_tab(5, "https://example.test/final", "Final", true));
        assert(read(path) == before); // Navigation notifications are batched.
        assert(store.flush(&error));
        assert(read(path).at("tabs")[0].at("url") == "https://example.test/final");
        const auto backup = read(root / "workspaces.json.bak");
        assert(store.update_tab(5, "https://example.test/final", "Final", true));
        assert(store.flush(&error));
        assert(read(root / "workspaces.json.bak") == backup); // no-op = no disk rewrite

        std::filesystem::create_directory(root / "workspaces.json.tmp");
        assert(!store.select_workspace(second->id, &error));
        assert(store.active_workspace() == 3);
        std::filesystem::remove(root / "workspaces.json.tmp");
        auto broken = read(path);
        broken["workspaces"].push_back(broken["workspaces"][0]);
        write(path, broken);
        assert(!store.load(&error));
        assert(store.workspaces().size() == 2); // no partial publication
        assert(!store.create_workspace("Do not overwrite", &error));
        assert(read(path) == broken);
        broken = v2;
        broken["version"] = 9;
        write(path, broken);
        assert(!restarted.load(&error) && !restarted.save(&error));
        broken = v2;
        broken["version"] = 1;
        write(path, broken);
        assert(!restarted.load(&error));
        broken = v2;
        broken["tabs"][0]["workspace"] = 99;
        write(path, broken);
        assert(!restarted.load(&error));
        broken = v2;
        broken["tabs"][0]["id"] = -1;
        write(path, broken);
        assert(!restarted.load(&error));
    }
    {
        const auto path = root / "settings.json";
        write(path, {{"version", 1}, {"maxFrameRate", 120}, {"excludeFromCapture", true}});
        overlay::RuntimeSettings settings;
        settings.set_path(path);
        assert(settings.load(&error) && settings.snapshot().max_frame_rate == 120);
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
