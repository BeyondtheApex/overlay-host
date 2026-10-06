cmake_minimum_required(VERSION 3.25)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(live_captions LANGUAGES C CXX)
  get_filename_component(OVERLAY_SOURCE_DIR "../.." ABSOLUTE)
else()
  set(OVERLAY_SOURCE_DIR "${CMAKE_SOURCE_DIR}")
endif()
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
if(NOT TARGET nlohmann_json::nlohmann_json)
  find_path(JSON_INCLUDE_DIR nlohmann/json.hpp HINTS "${OVERLAY_SOURCE_DIR}/build/_deps/nlohmann_json-src/single_include" REQUIRED)
  add_library(captions_json INTERFACE)
  target_include_directories(captions_json INTERFACE "${JSON_INCLUDE_DIR}")
  add_library(nlohmann_json::nlohmann_json ALIAS captions_json)
endif()
add_subdirectory(library EXCLUDE_FROM_ALL)
add_executable(captions_measure EXCLUDE_FROM_ALL tests/measure.cpp)
target_link_libraries(captions_measure PRIVATE psapi)
target_compile_definitions(captions_measure PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
add_library(captions_impl SHARED native/plugin.cpp native/session.cpp native/network.cpp native/enhancement.cpp native/merge.cpp native/speakers.cpp native/rows.cpp)
add_executable(captions_enhancement_test EXCLUDE_FROM_ALL tests/enhancement.cpp tests/speakers.cpp tests/rows.cpp native/session.cpp native/network.cpp native/enhancement.cpp native/merge.cpp native/speakers.cpp native/rows.cpp)
target_link_libraries(captions_enhancement_test PRIVATE meeting_native mn_audio nlohmann_json::nlohmann_json winhttp crypt32)
target_compile_options(captions_enhancement_test PRIVATE /EHsc /utf-8)
target_compile_definitions(captions_enhancement_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_include_directories(captions_impl PRIVATE "${OVERLAY_SOURCE_DIR}/include")
target_link_libraries(captions_impl PRIVATE meeting_native mn_audio nlohmann_json::nlohmann_json winhttp crypt32)
target_compile_options(captions_impl PRIVATE /EHsc /utf-8)
target_compile_definitions(captions_impl PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
add_library(live_captions SHARED native/entry.cpp)
target_include_directories(live_captions PRIVATE "${OVERLAY_SOURCE_DIR}/include")
add_dependencies(live_captions captions_impl)
target_compile_options(live_captions PRIVATE /EHsc /utf-8)
target_compile_definitions(live_captions PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
set(CAPTIONS_PACKAGE_DIR "${CMAKE_CURRENT_BINARY_DIR}/package" CACHE PATH "Deployable caption plugin directory")
set_target_properties(live_captions PROPERTIES PREFIX "" RUNTIME_OUTPUT_DIRECTORY "${CAPTIONS_PACKAGE_DIR}/native")
add_custom_target(live_captions_package ALL
  DEPENDS live_captions captions_impl meeting_native
  COMMAND ${CMAKE_COMMAND} -E make_directory "${CAPTIONS_PACKAGE_DIR}/native"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:live_captions>" "${CAPTIONS_PACKAGE_DIR}/native/live_captions.dll"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:captions_impl>" "${CAPTIONS_PACKAGE_DIR}/native/captions_impl.dll"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:meeting_native>" "${CAPTIONS_PACKAGE_DIR}/native"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/library/third_party/ggml/bin" "${CAPTIONS_PACKAGE_DIR}/native"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/library/third_party/msvc-runtime" "${CAPTIONS_PACKAGE_DIR}/native"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/plugin.json" "${CAPTIONS_PACKAGE_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/web" "${CAPTIONS_PACKAGE_DIR}/web"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/library/third_party/licenses" "${CAPTIONS_PACKAGE_DIR}/licenses"
  VERBATIM)
add_custom_target(live_captions_assets
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/web" "${CAPTIONS_PACKAGE_DIR}/web")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/local-defaults.json")
  add_custom_command(TARGET live_captions_package POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/local-defaults.json" "${CAPTIONS_PACKAGE_DIR}/local-defaults.json")
endif()
