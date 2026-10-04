#include <overlay/cef_runtime.h>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>

int main(int argc, char** argv) {
    const int subprocess = overlay::CefRuntime::execute_process(argc, argv);
    if (subprocess >= 0) return subprocess;
    const auto root = std::filesystem::temp_directory_path() / ("overlay-cef-lifecycle-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    overlay::CefRuntime cef;
    std::string error;
    try {
        overlay::BrowserProfiles profiles;
        if (!profiles.open(root, "", &error) || !cef.initialize(profiles.storage_paths(), &error))
            throw std::runtime_error(error);
        const auto create = [&] {
            int64_t page = 0;
            if (!cef.create_page("about:blank", 320, 240, {}, {}, {}, {}, {}, &page, &error, true))
                throw std::runtime_error(error);
            return page;
        };
        // Exactly the native plugin startup rollback: create and destroy before
        // the first CEF pump (before OnAfterCreated), including duplicate close.
        for (int n = 0; n < 8; ++n) {
            const auto page = create();
            if (!cef.close_page(page, &error) || !cef.close_page(page, &error))
                throw std::runtime_error(error);
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (!cef.list_pages().empty() && std::chrono::steady_clock::now() < deadline) {
            cef.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!cef.list_pages().empty()) throw std::runtime_error("pending browsers did not finish closing");
        // Shutdown must also drain creates that have no browser_ yet.
        create();
        create();
        cef.shutdown();
        std::cout << "PASS: startup rollback, repeated close, and shutdown with pending CEF browsers\n";
        std::cout << "Synthetic data: " << root << '\n';
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << "\nSynthetic data: " << root << '\n';
        return 1;
    }
}
