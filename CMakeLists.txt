cmake_minimum_required(VERSION 3.25)

project(overlay_host VERSION 0.1.0 LANGUAGES C CXX)

include(FetchContent)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "MSVC runtime" FORCE)
endif()

option(OVERLAY_BUILD_TESTS "Build core tests" ON)
option(OVERLAY_BUILD_SAMPLE_PLUGIN "Build the native sample plugin" ON)
option(OVERLAY_BUILD_HOST "Build the native host executable" ON)
option(OVERLAY_BUILD_FYDE_RHYTHM_NATIVE "Build the separately supplied FydeRhythm native adapter" OFF)
option(OVERLAY_BUILD_LIVE_CAPTIONS "Build the native Vulkan live-caption plugin (prepared dependencies required)" OFF)
if(OVERLAY_BUILD_HOST AND NOT WIN32)
    message(FATAL_ERROR "The host currently implements Windows + CEF + D3D12 only; no second platform is implemented")
endif()

if(WIN32 AND OVERLAY_BUILD_HOST)
    set(CEF_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/cef_binary_154.0.26+ge72305f+chromium-154.0.8037.58_windows64_minimal" CACHE PATH "CEF binary distribution root")
    if(NOT IS_DIRECTORY "${CEF_ROOT}")
        message(FATAL_ERROR "CEF_ROOT must point to the CEF binary distribution")
    endif()
    # The host is a normal in-process CEF executable. Bootstrap/installer mode
    # requires a separate bootstrap.exe entry point and is not used here.
    set(USE_SANDBOX OFF CACHE BOOL "Enable CEF sandbox" FORCE)
    set(CMAKE_MODULE_PATH "${CEF_ROOT}/cmake" ${CMAKE_MODULE_PATH})
    find_package(CEF REQUIRED)
    add_subdirectory("${CEF_LIBCEF_DLL_WRAPPER_PATH}" "${CMAKE_BINARY_DIR}/libcef_dll_wrapper")
    # CEF's wrapper is exception-free, but our host/bridge use std::exception
    # across translation units. On MSVC _HAS_EXCEPTIONS=0 changes its base type;
    # mixing it with the host's =1 made bridge catches miss runtime_error and
    # terminate the process during normal rejected/shutdown requests.
    list(REMOVE_ITEM CEF_COMPILER_DEFINES _HAS_EXCEPTIONS=0)
    list(APPEND CEF_COMPILER_DEFINES _HAS_EXCEPTIONS=1)

    set(SLANG_RHI_BUILD_TESTS OFF CACHE BOOL "Build slang-rhi tests" FORCE)
    set(SLANG_RHI_BUILD_TESTS_WITH_GLFW OFF CACHE BOOL "Build slang-rhi GLFW tests" FORCE)
    set(SLANG_RHI_BUILD_EXAMPLES OFF CACHE BOOL "Build slang-rhi examples" FORCE)
    set(SLANG_RHI_INSTALL OFF CACHE BOOL "Install slang-rhi" FORCE)
    set(SLANG_RHI_ENABLE_D3D11 OFF CACHE BOOL "Enable slang-rhi D3D11 backend" FORCE)
    set(SLANG_RHI_ENABLE_D3D12 ON CACHE BOOL "Enable slang-rhi D3D12 backend" FORCE)
    set(SLANG_RHI_ENABLE_VULKAN OFF CACHE BOOL "Enable slang-rhi Vulkan backend" FORCE)
    set(SLANG_RHI_ENABLE_CUDA OFF CACHE BOOL "Enable slang-rhi CUDA backend" FORCE)
    set(SLANG_RHI_ENABLE_OPTIX OFF CACHE BOOL "Enable slang-rhi OptiX" FORCE)
    set(SLANG_RHI_ENABLE_WGPU OFF CACHE BOOL "Enable slang-rhi WebGPU backend" FORCE)
    set(SLANG_RHI_ENABLE_NVAPI OFF CACHE BOOL "Enable slang-rhi NVAPI" FORCE)
    set(SLANG_RHI_ENABLE_AGILITY_SDK OFF CACHE BOOL "Enable slang-rhi Agility SDK" FORCE)
    set(SLANG_RHI_FETCH_SLANG ON CACHE BOOL "Fetch Slang compiler/runtime" FORCE)
    set(SLANG_RHI_FETCH_DXC ON CACHE BOOL "Fetch DXC for D3D12" FORCE)
    FetchContent_Declare(slang_rhi
        GIT_REPOSITORY https://github.com/shader-slang/slang-rhi.git
        GIT_TAG 82c03494bed8e2d42d65555e33b30a18d3d8f071
        GIT_SHALLOW FALSE
    )
    FetchContent_MakeAvailable(slang_rhi)
endif()

FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
)
FetchContent_MakeAvailable(nlohmann_json)

# Compile command schemas once with a Draft 7 validator; no network schema resolution.
set(JSON_VALIDATOR_INSTALL OFF CACHE BOOL "" FORCE)
set(JSON_VALIDATOR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(JSON_VALIDATOR_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(JSON_VALIDATOR_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(json_schema_validator
    URL https://github.com/pboettch/json-schema-validator/archive/d0a18559ae6573e88d47febde77251f7282e8ce5.tar.gz)
FetchContent_MakeAvailable(json_schema_validator)
if(MSVC)
    target_compile_options(nlohmann_json_schema_validator PRIVATE /EHsc)
endif()

FetchContent_Declare(
    sqlite3
    URL https://www.sqlite.org/2024/sqlite-amalgamation-3450300.zip
)
FetchContent_MakeAvailable(sqlite3)
add_library(overlay_sqlite STATIC "${sqlite3_SOURCE_DIR}/sqlite3.c")
target_include_directories(overlay_sqlite PUBLIC "${sqlite3_SOURCE_DIR}")
target_compile_definitions(overlay_sqlite PRIVATE SQLITE_THREADSAFE=1 SQLITE_DEFAULT_MEMSTATUS=0)
if(MSVC)
    target_compile_options(overlay_sqlite PRIVATE /W0)
endif()

add_library(overlay_core STATIC
    src/core/sqlite_store.cpp
    src/core/browser_profiles.cpp
    src/core/browser_history.cpp
    src/platform/json_file.cpp
    src/core/command_registry.cpp
    src/core/event_bus.cpp
    src/core/focus_controller.cpp
    src/core/input_router.cpp
    src/core/hotkey_manager.cpp
    src/core/shared_buffer_manager.cpp
    src/core/workspace_store.cpp
    src/core/operation_manager.cpp
    src/core/service_manager.cpp
    src/core/plugin_catalog.cpp
    src/core/script_plugin_manager.cpp
    src/core/transform_json.cpp
    src/core/base64.cpp
    src/core/scene.cpp
    src/core/plugin_manager.cpp
    src/core/control_plane.cpp
)

target_include_directories(overlay_core PUBLIC include)
target_link_libraries(overlay_core PUBLIC nlohmann_json::nlohmann_json overlay_sqlite nlohmann_json_schema_validator)
target_compile_definitions(overlay_core PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(overlay_core PRIVATE /EHsc)
endif()

if(WIN32)
    target_sources(overlay_core PRIVATE
        src/platform/win32/single_instance.cpp
        src/platform/win32/host_paths.cpp
        src/platform/win32/overlay_window.cpp
        src/platform/win32/keyboard_capture_hook.cpp
        src/platform/win32/surface_window.cpp
        src/platform/win32/window_capture_protection.cpp
        src/platform/win32/direct_composition_output.cpp
    )
    target_sources(overlay_core PRIVATE src/render/render_core.cpp)
    target_link_libraries(overlay_core PUBLIC user32 advapi32 shell32 ole32 imm32 dcomp dxgi d3d11 d3d12 slang-rhi)
    target_include_directories(overlay_core PUBLIC "${slang_rhi_SOURCE_DIR}/include")
else()
    target_link_libraries(overlay_core PUBLIC ${CMAKE_DL_LIBS})
endif()

if(OVERLAY_BUILD_HOST)
    add_executable(overlay_host
        src/host/main.cpp
        src/host/plugin_pages.cpp
        src/host/runtime_inventory.cpp
        src/host/browser_workspace_controller.cpp
        src/host/builtin_plugins.cpp
        src/host/cef_scene_state.cpp
        src/host/cef_input_adapter.cpp
        src/host/desktop_input_bridge.cpp
        src/host/input_coordinator.cpp
        src/host/focus_commands.cpp
        src/host/view_commands.cpp
        src/host/view_state.cpp
        src/host/host_defaults.cpp
        src/host/view_frames.cpp
        src/host/host_loop.cpp
        src/host/host_catalog.cpp
        src/host/page_backend.cpp
        src/host/settings_commands.cpp
        src/host/input_commands.cpp
        src/host/native_output_manager.cpp
        src/host/runtime_settings.cpp
        src/host/clipboard_history.cpp
        src/host/clipboard_content.cpp
        src/host/control_server.cpp
    )
    target_include_directories(overlay_host PRIVATE include)
    target_link_libraries(overlay_host PRIVATE overlay_core)

    if(WIN32)
        add_dependencies(overlay_host overlay_sample_plugin)
        if(OVERLAY_BUILD_FYDE_RHYTHM_NATIVE)
            add_dependencies(overlay_host fyde_rhythm fyde_rhythm_web)
        endif()
        add_library(overlay_cef STATIC src/host/cef_runtime.cpp src/host/plugin_resources.cpp src/host/plugin_network.cpp)
        target_include_directories(overlay_cef PUBLIC include "${CEF_INCLUDE_PATH}")
        target_compile_definitions(overlay_cef PUBLIC OVERLAY_WITH_CEF=1 NOMINMAX WIN32_LEAN_AND_MEAN
            ${CEF_COMPILER_DEFINES})
        target_compile_options(overlay_cef PRIVATE /EHsc)
        target_link_libraries(overlay_cef PUBLIC overlay_core libcef_dll_wrapper)
        SET_EXECUTABLE_TARGET_PROPERTIES(overlay_host)
        # CEF's helper appends /std:c++20 after CMake's standard flag. Keep that
        # flag for its wrapper but never downgrade our own C++23 host sources.
        get_target_property(host_options overlay_host COMPILE_OPTIONS)
        string(REPLACE "/std:c++20" "" host_options "${host_options}")
        set_property(TARGET overlay_host PROPERTY COMPILE_OPTIONS "${host_options}")
        target_link_libraries(overlay_host PRIVATE overlay_cef)
        target_compile_definitions(overlay_host PRIVATE OVERLAY_WITH_CEF=1)
        target_include_directories(overlay_host PRIVATE "${CEF_INCLUDE_PATH}")
        target_compile_options(overlay_host PRIVATE /EHsc)
        target_compile_definitions(overlay_host PRIVATE _HAS_EXCEPTIONS=1 NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(overlay_host PRIVATE "${CEF_LIB_RELEASE}")
        target_link_libraries(overlay_host PRIVATE delayimp crypt32 wintrust gdi32 windowscodecs)
        set_target_properties(overlay_host PROPERTIES WIN32_EXECUTABLE TRUE)
        add_custom_command(TARGET overlay_host POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:overlay_host>/sample"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:overlay_sample_plugin>" "$<TARGET_FILE_DIR:overlay_host>/sample/overlay_sample_plugin.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/plugins/sample/plugin.json" "${CMAKE_CURRENT_SOURCE_DIR}/plugins/sample/page.html" "$<TARGET_FILE_DIR:overlay_host>/sample"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/plugins/bundled-plugins.json" "$<TARGET_FILE_DIR:overlay_host>/bundled-plugins.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:overlay_sample_plugin>" "$<TARGET_FILE_DIR:overlay_host>/overlay_sample_plugin.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/plugins/sample/page.html" "$<TARGET_FILE_DIR:overlay_host>/page.html"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/src/script/plugin_runner.mjs" "$<TARGET_FILE_DIR:overlay_host>/plugin_runner.mjs"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/plugins/script_sample" "$<TARGET_FILE_DIR:overlay_host>/script_sample"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/plugins/workspace_manager" "$<TARGET_FILE_DIR:overlay_host>/workspace_manager"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/plugins/view_switcher" "$<TARGET_FILE_DIR:overlay_host>/view_switcher"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/plugins/view_editor" "$<TARGET_FILE_DIR:overlay_host>/view_editor"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/plugins/mcp_gateway" "$<TARGET_FILE_DIR:overlay_host>/mcp_gateway"
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:overlay_host>/markdown_container"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/plugins/markdown_container/plugin.json"
                "${CMAKE_CURRENT_SOURCE_DIR}/plugins/markdown_container/plugin.mjs"
                "${CMAKE_CURRENT_SOURCE_DIR}/plugins/markdown_container/index.html"
                "${CMAKE_CURRENT_SOURCE_DIR}/plugins/markdown_container/app.js"
                "${CMAKE_CURRENT_SOURCE_DIR}/plugins/markdown_container/app.css"
                "${CMAKE_CURRENT_SOURCE_DIR}/plugins/markdown_container/toolbar.html"
                "${CMAKE_CURRENT_SOURCE_DIR}/plugins/markdown_container/toolbar.js"
                "${CMAKE_CURRENT_SOURCE_DIR}/plugins/markdown_container/toolbar.css"
                "${CMAKE_CURRENT_SOURCE_DIR}/plugins/markdown_container/THIRD_PARTY_NOTICES.txt"
                "$<TARGET_FILE_DIR:overlay_host>/markdown_container"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/plugins/markdown_container/assets" "$<TARGET_FILE_DIR:overlay_host>/markdown_container/assets"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_BINARY_DIR_RELEASE}/libcef.dll" "$<TARGET_FILE_DIR:overlay_host>/libcef.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_BINARY_DIR_RELEASE}/chrome_elf.dll" "$<TARGET_FILE_DIR:overlay_host>/chrome_elf.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_RESOURCE_DIR}/icudtl.dat" "$<TARGET_FILE_DIR:overlay_host>/icudtl.dat"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_BINARY_DIR_RELEASE}/v8_context_snapshot.bin" "$<TARGET_FILE_DIR:overlay_host>/v8_context_snapshot.bin"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CEF_RESOURCE_DIR}" "$<TARGET_FILE_DIR:overlay_host>/Resources"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_RESOURCE_DIR}/chrome_100_percent.pak" "$<TARGET_FILE_DIR:overlay_host>/chrome_100_percent.pak"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_RESOURCE_DIR}/chrome_200_percent.pak" "$<TARGET_FILE_DIR:overlay_host>/chrome_200_percent.pak"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_RESOURCE_DIR}/resources.pak" "$<TARGET_FILE_DIR:overlay_host>/resources.pak"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_BINARY_DIR_RELEASE}/d3dcompiler_47.dll" "$<TARGET_FILE_DIR:overlay_host>/d3dcompiler_47.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_BINARY_DIR_RELEASE}/dxcompiler.dll" "$<TARGET_FILE_DIR:overlay_host>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_BINARY_DIR_RELEASE}/dxil.dll" "$<TARGET_FILE_DIR:overlay_host>/dxil.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_BINARY_DIR_RELEASE}/vulkan-1.dll" "$<TARGET_FILE_DIR:overlay_host>/vulkan-1.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_BINARY_DIR_RELEASE}/vk_swiftshader.dll" "$<TARGET_FILE_DIR:overlay_host>/vk_swiftshader.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_BINARY_DIR_RELEASE}/vk_swiftshader_icd.json" "$<TARGET_FILE_DIR:overlay_host>/vk_swiftshader_icd.json"
            COMMAND mt.exe -nologo -manifest "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win32/overlay_host.exe.manifest" -outputresource:"$<TARGET_FILE:overlay_host>"\;\#1
        )
    endif()

    add_custom_target(overlay_agent_assets
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/src/script/plugin_runner.mjs" "$<TARGET_FILE_DIR:overlay_host>/plugin_runner.mjs"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:overlay_host>/acp"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/plugins/mcp_gateway" "$<TARGET_FILE_DIR:overlay_host>/mcp_gateway"
        VERBATIM)
    foreach(package command_templates clipboard_actions)
        add_custom_command(TARGET overlay_agent_assets POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/plugins/${package}" "$<TARGET_FILE_DIR:overlay_host>/${package}" VERBATIM)
    endforeach()
    add_custom_command(TARGET overlay_agent_assets POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/plugins/bundled-plugins.json" "$<TARGET_FILE_DIR:overlay_host>/bundled-plugins.json" VERBATIM)
    foreach(asset plugin.json plugin.mjs workflow.mjs connection.mjs store.mjs protocol.mjs provider.mjs output-schemas.mjs index.html app.js app.css settings.js choice.js turn-view.mjs blocks.mjs markdown-worker.js sanitize.js options.html options.js README.md THIRD_PARTY_NOTICES.txt)
        add_custom_command(TARGET overlay_agent_assets POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/plugins/acp/${asset}" "$<TARGET_FILE_DIR:overlay_host>/acp/${asset}" VERBATIM)
    endforeach()
    add_dependencies(overlay_host overlay_agent_assets)

    add_executable(overlay_cli src/host/cli_main.cpp)
    target_link_libraries(overlay_cli PRIVATE nlohmann_json::nlohmann_json)
    if(MSVC)
        target_compile_options(overlay_cli PRIVATE /EHsc)
    endif()
    if(WIN32)
        target_link_libraries(overlay_cli PRIVATE Ws2_32)
    endif()
endif()

if(OVERLAY_BUILD_SAMPLE_PLUGIN)
    add_library(overlay_sample_plugin SHARED plugins/sample/plugin.cpp)
    target_include_directories(overlay_sample_plugin PRIVATE include)
    set_target_properties(overlay_sample_plugin PROPERTIES PREFIX "")
endif()

if(OVERLAY_BUILD_FYDE_RHYTHM_NATIVE)
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/plugins/fyde_rhythm/native/CMakeLists.txt")
        message(FATAL_ERROR
            "FydeRhythm is an external repository. Clone the maintained fork into "
            "plugins/fyde_rhythm before configuring with OVERLAY_BUILD_FYDE_RHYTHM_NATIVE=ON.")
    endif()
    add_subdirectory(plugins/fyde_rhythm/native)
    find_program(OVERLAY_PNPM_EXECUTABLE NAMES pnpm pnpm.cmd)
    if(NOT OVERLAY_PNPM_EXECUTABLE)
        message(FATAL_ERROR "OVERLAY_BUILD_FYDE_RHYTHM_NATIVE requires pnpm to build the bundled input-view assets")
    endif()
    add_custom_target(fyde_rhythm_web
        COMMAND "${OVERLAY_PNPM_EXECUTABLE}" build:overlay
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/plugins/fyde_rhythm"
        BYPRODUCTS
            "${CMAKE_CURRENT_SOURCE_DIR}/plugins/fyde_rhythm/web/inputview/index.html"
            "${CMAKE_CURRENT_SOURCE_DIR}/plugins/fyde_rhythm/web/inputview/rime_emscripten.js"
            "${CMAKE_CURRENT_SOURCE_DIR}/plugins/fyde_rhythm/web/inputview/rime_emscripten.wasm"
        VERBATIM)
    add_dependencies(fyde_rhythm_web fyde_rhythm)
    if(TARGET overlay_host)
        # Copy on plugin builds too: POST_BUILD on the host alone leaves stale
        # plugin binaries/assets whenever overlay_host.exe does not relink.
        add_custom_command(TARGET fyde_rhythm_web POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:overlay_host>/fyde_rhythm/native"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:fyde_rhythm>" "$<TARGET_FILE_DIR:overlay_host>/fyde_rhythm/native/fyde_rhythm.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/plugins/fyde_rhythm/plugin.json" "$<TARGET_FILE_DIR:overlay_host>/fyde_rhythm/plugin.json"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/plugins/fyde_rhythm/web" "$<TARGET_FILE_DIR:overlay_host>/fyde_rhythm/web"
            VERBATIM)
    endif()
endif()

if(OVERLAY_BUILD_LIVE_CAPTIONS)
    set(CAPTIONS_PACKAGE_DIR "${CMAKE_BINARY_DIR}/live_captions" CACHE PATH "Deployable caption plugin directory")
    add_subdirectory(plugins/live_captions)
    if(TARGET overlay_host)
        add_dependencies(overlay_host live_captions_package)
    endif()
endif()

if(OVERLAY_BUILD_TESTS)
    enable_testing()
    if(TARGET overlay_cef)
        add_executable(overlay_cef_lifecycle_tests tests/cef_lifecycle_tests.cpp)
        target_link_libraries(overlay_cef_lifecycle_tests PRIVATE overlay_cef "${CEF_LIB_RELEASE}" delayimp crypt32 wintrust gdi32)
        target_compile_options(overlay_cef_lifecycle_tests PRIVATE /EHsc)
        # Runs real CEF and uses the host's staged DLLs/resources. Opt in below
        # so a developer's running host is never displaced by ordinary CTest.
        option(OVERLAY_TEST_REAL_HOST "Run real CEF/host integration tests (requires free ports 43127/9222)" OFF)
        if(OVERLAY_TEST_REAL_HOST)
            add_test(NAME overlay_cef_lifecycle_tests COMMAND overlay_cef_lifecycle_tests)
            set_tests_properties(overlay_cef_lifecycle_tests PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)
        endif()
    endif()
    add_library(overlay_lifecycle_test_plugin SHARED tests/lifecycle_test_plugin.cpp)
    target_include_directories(overlay_lifecycle_test_plugin PRIVATE include)
    set_target_properties(overlay_lifecycle_test_plugin PROPERTIES PREFIX "")
    if(MSVC)
        target_compile_options(overlay_lifecycle_test_plugin PRIVATE /EHsc)
    endif()
    add_executable(overlay_core_tests tests/core_tests.cpp)
    target_sources(overlay_core_tests PRIVATE src/host/runtime_settings.cpp)
    target_include_directories(overlay_core_tests PRIVATE include)
    target_link_libraries(overlay_core_tests PRIVATE overlay_core)
    target_compile_definitions(overlay_core_tests PRIVATE OVERLAY_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        OVERLAY_TEST_PLUGIN_PATH="$<TARGET_FILE:overlay_lifecycle_test_plugin>")
    add_dependencies(overlay_core_tests overlay_lifecycle_test_plugin)
    if(MSVC)
        target_compile_options(overlay_core_tests PRIVATE /EHsc)
    endif()
    add_test(NAME overlay_core_tests COMMAND overlay_core_tests)
    add_executable(overlay_agent_host_fixture tests/agent_host_fixture.cpp src/host/control_server.cpp)
    target_link_libraries(overlay_agent_host_fixture PRIVATE overlay_core)
    if(MSVC)
        target_compile_options(overlay_agent_host_fixture PRIVATE /EHsc)
        target_compile_definitions(overlay_agent_host_fixture PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    endif()
    add_executable(overlay_storage_tests tests/storage_tests.cpp src/host/runtime_settings.cpp)
    target_link_libraries(overlay_storage_tests PRIVATE overlay_core)
    if(MSVC)
        target_compile_options(overlay_storage_tests PRIVATE /EHsc)
    endif()
    add_test(NAME overlay_storage_tests COMMAND overlay_storage_tests)
    set_tests_properties(overlay_storage_tests PROPERTIES TIMEOUT 30)
    if(WIN32 AND OVERLAY_BUILD_HOST)
        add_executable(overlay_input_injector tests/win32_keys.cpp)
        target_link_libraries(overlay_input_injector PRIVATE user32)
        add_executable(overlay_keyboard_capture_tests tests/keyboard_capture_tests.cpp
            src/host/input_coordinator.cpp src/host/cef_input_adapter.cpp src/host/cef_runtime.cpp)
        target_link_libraries(overlay_keyboard_capture_tests PRIVATE overlay_core)
        target_compile_definitions(overlay_keyboard_capture_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_compile_options(overlay_keyboard_capture_tests PRIVATE /EHsc)
        add_test(NAME overlay_keyboard_capture_tests COMMAND overlay_keyboard_capture_tests)
        set_tests_properties(overlay_keyboard_capture_tests PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)
        add_executable(overlay_keyboard_latency_probe tests/keyboard_hook_latency.cpp)
        target_link_libraries(overlay_keyboard_latency_probe PRIVATE overlay_core)
        target_compile_definitions(overlay_keyboard_latency_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_compile_options(overlay_keyboard_latency_probe PRIVATE /EHsc)
        add_executable(overlay_clipboard_tests tests/clipboard_tests.cpp src/host/clipboard_history.cpp src/host/clipboard_content.cpp)
        target_link_libraries(overlay_clipboard_tests PRIVATE overlay_core gdi32 windowscodecs)
        target_compile_definitions(overlay_clipboard_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_compile_options(overlay_clipboard_tests PRIVATE /EHsc)
        add_test(NAME overlay_clipboard_tests COMMAND overlay_clipboard_tests)
        set_tests_properties(overlay_clipboard_tests PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
        add_executable(overlay_clipboard_content_tests tests/clipboard_content_tests.cpp src/host/clipboard_history.cpp src/host/clipboard_content.cpp)
        target_link_libraries(overlay_clipboard_content_tests PRIVATE overlay_core gdi32 windowscodecs)
        target_compile_definitions(overlay_clipboard_content_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_compile_options(overlay_clipboard_content_tests PRIVATE /EHsc)
        add_test(NAME overlay_clipboard_content_tests COMMAND overlay_clipboard_content_tests)
    endif()
    find_program(OVERLAY_NODE_EXECUTABLE NAMES node)
    if(OVERLAY_NODE_EXECUTABLE)
        if(OVERLAY_TEST_REAL_HOST AND TARGET overlay_cef)
            foreach(scenario plugin_boundary acp profile markdown_container view_editor view_persistence webpage_toolbar switcher_popup popup desktop_bounds)
                add_test(NAME overlay_${scenario}_runtime_test
                    COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/${scenario}_runtime_test.mjs" "$<TARGET_FILE:overlay_host>")
                set_tests_properties(overlay_${scenario}_runtime_test PROPERTIES
                    TIMEOUT 180 RUN_SERIAL TRUE WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" LABELS "real-host")
            endforeach()
        endif()
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/plugins/acp/node_modules/playwright/index.mjs")
            add_test(NAME overlay_acp_page_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/acp_page_tests.mjs")
            add_test(NAME overlay_acp_ui_capability_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/acp_ui_capability_tests.mjs")
        endif()
        add_test(NAME overlay_mcp_host_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp_host_tests.mjs" "$<TARGET_FILE:overlay_agent_host_fixture>")
        add_test(NAME overlay_agent_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/agent_tests.mjs")
        add_test(NAME overlay_mcp_content_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp_content_tests.mjs")
        add_test(NAME overlay_acp_capability_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/acp_capability_tests.mjs")
        add_test(NAME overlay_acp_turn_view_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/acp_turn_view_tests.mjs")
        set_tests_properties(overlay_agent_tests overlay_mcp_host_tests PROPERTIES TIMEOUT 30)
        add_test(NAME overlay_view_editor_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/view_editor_tests.mjs")
        add_test(NAME overlay_view_switcher_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/view_switcher_tests.mjs")
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/plugins/acp/node_modules/playwright/index.mjs")
            add_test(NAME overlay_markdown_actions_page_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/markdown_actions_page_tests.mjs")
        endif()
        add_test(NAME overlay_clipboard_actions_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/clipboard_actions_tests.mjs")
        add_test(NAME overlay_acp_delivery_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/acp_delivery_tests.mjs")
        add_test(NAME overlay_markdown_container_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/markdown_container_tests.mjs")
        add_test(NAME overlay_dom_bridge_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/dom_bridge_tests.cjs")
        add_test(NAME overlay_manager_ui_tests COMMAND "${OVERLAY_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/manager_ui_tests.cjs")
        set_tests_properties(overlay_manager_ui_tests PROPERTIES TIMEOUT 30)
    endif()
endif()
