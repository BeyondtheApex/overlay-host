cmake_minimum_required(VERSION 3.25)
project(meeting_native VERSION 1.0.0 LANGUAGES C CXX)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "ABI v1 targets 64-bit platforms")
endif()
include(GNUInstallDirs)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
if(MSVC)
  add_compile_options(/utf-8 /MP /Zc:__cplusplus)
endif()
option(MN_PREBUILT_GGML "Use pinned Windows Vulkan backend DLLs" ${WIN32})
set(GG "${CMAKE_CURRENT_SOURCE_DIR}/third_party/llama-patched/ggml")
if(MN_PREBUILT_GGML)
  foreach(name ggml ggml-base ggml-cpu ggml-vulkan)
    add_library(${name} SHARED IMPORTED GLOBAL)
    set_target_properties(${name} PROPERTIES
      IMPORTED_IMPLIB "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ggml/lib/${name}.lib"
      IMPORTED_LOCATION "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ggml/bin/${name}.dll"
      INTERFACE_INCLUDE_DIRECTORIES "${GG}/include"
      INTERFACE_COMPILE_DEFINITIONS "GGML_BACKEND_SHARED;GGML_SHARED;GGML_USE_VULKAN")
  endforeach()
else()
  set(GGML_VULKAN ON CACHE BOOL "Vulkan backend")
  add_subdirectory("${GG}" ggml EXCLUDE_FROM_ALL)
endif()
set(SPM_ENABLE_SHARED OFF CACHE BOOL "" FORCE)
set(SPM_ENABLE_TCMALLOC OFF CACHE BOOL "" FORCE)
set(SPM_BUILD_TEST OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/sentencepiece-0.2.0 sentencepiece EXCLUDE_FROM_ALL)
set(NEMO "${CMAKE_CURRENT_SOURCE_DIR}/third_party/nemo")
file(GLOB VENDOR_SRC CONFIGURE_DEPENDS
  "${NEMO}/src/runtime/ggml/*.cpp" "${NEMO}/src/asr/*.cpp"
  "${NEMO}/src/asr/features/*.cpp" "${NEMO}/src/asr/encoder/*.cpp"
  "${NEMO}/src/asr/decoders/*.cpp" "${NEMO}/src/asr/vad/*.cpp"
  "${NEMO}/src/asr/diar/*.cpp" "${NEMO}/src/asr/postproc/*.cpp" "${NEMO}/src/asr/pnc/*.cpp")
add_library(mn_vendor STATIC ${VENDOR_SRC}
  "${NEMO}/src/common/audio_decoder.cpp" "${NEMO}/src/common/audio_file.cpp"
  "${NEMO}/src/common/audio_resampler.cpp" "${NEMO}/src/common/json.cpp"
  "${NEMO}/src/common/parameter_parser.cpp" "${NEMO}/src/common/subtitles.cpp")
target_include_directories(mn_vendor PUBLIC "${NEMO}/include" PRIVATE
  "${NEMO}/src/common" "${NEMO}/src/runtime/ggml" "${NEMO}/src/asr"
  "${NEMO}/src/asr/features" "${NEMO}/src/asr/encoder" "${NEMO}/src/asr/decoders"
  "${NEMO}/src/asr/vad" "${NEMO}/src/asr/diar" "${NEMO}/src/asr/postproc"
  "${NEMO}/src/asr/pnc" "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sentencepiece-0.2.0/src")
target_compile_definitions(mn_vendor PUBLIC NEMO_SPEECH_STATIC PRIVATE NEMO_SPEECH_GGML_PATCHED=1)
target_link_libraries(mn_vendor PUBLIC ggml ggml-base ggml-cpu ggml-vulkan PRIVATE sentencepiece-static)
set_target_properties(mn_vendor PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
add_library(mn_audio STATIC third_party/miniaudio.c)
target_compile_definitions(mn_audio PUBLIC MA_NO_DECODING MA_NO_ENCODING MA_NO_RESOURCE_MANAGER MA_NO_NODE_GRAPH MA_NO_ENGINE)
target_include_directories(mn_audio PUBLIC third_party)
if(UNIX)
  target_link_libraries(mn_audio PUBLIC ${CMAKE_DL_LIBS} pthread m)
endif()
add_library(meeting_native SHARED src/meeting_native.cpp)
target_compile_definitions(meeting_native PRIVATE MN_BUILD)
target_include_directories(meeting_native PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>)
target_link_libraries(meeting_native PRIVATE mn_vendor mn_audio)
set_target_properties(meeting_native PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON SOVERSION 1)
if(MN_PREBUILT_GGML)
  foreach(name ggml ggml-base ggml-cpu ggml-vulkan)
    add_custom_command(TARGET meeting_native POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "$<TARGET_FILE:${name}>" "$<TARGET_FILE_DIR:meeting_native>")
    install(FILES "$<TARGET_FILE:${name}>" DESTINATION bin)
  endforeach()
endif()
enable_testing()
add_executable(mn_abi_test tests/abi.c)
target_link_libraries(mn_abi_test PRIVATE meeting_native)
add_test(NAME abi COMMAND mn_abi_test)
add_executable(mn_integration_test tests/integration.cpp)
target_link_libraries(mn_integration_test PRIVATE meeting_native)
add_executable(mn_device_test tests/devices.cpp)
target_link_libraries(mn_device_test PRIVATE meeting_native)
add_executable(mn_pcm_example examples/pcm.c)
target_link_libraries(mn_pcm_example PRIVATE meeting_native)
add_executable(mn_bench tools/bench.cpp)
target_link_libraries(mn_bench PRIVATE meeting_native)
if(WIN32)
  target_link_libraries(mn_bench PRIVATE psapi pdh)
endif()
install(TARGETS meeting_native EXPORT meeting_nativeTargets RUNTIME DESTINATION bin LIBRARY DESTINATION lib ARCHIVE DESTINATION lib)
install(TARGETS mn_bench RUNTIME DESTINATION bin)
include(CMakePackageConfigHelpers)
configure_package_config_file(cmake/meeting_nativeConfig.cmake.in
  "${CMAKE_CURRENT_BINARY_DIR}/meeting_nativeConfig.cmake" INSTALL_DESTINATION lib/cmake/meeting_native)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/meeting_nativeConfigVersion.cmake"
  VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(EXPORT meeting_nativeTargets NAMESPACE meeting_native:: DESTINATION lib/cmake/meeting_native)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/meeting_nativeConfig.cmake" "${CMAKE_CURRENT_BINARY_DIR}/meeting_nativeConfigVersion.cmake"
  DESTINATION lib/cmake/meeting_native)
install(FILES include/meeting_native.h DESTINATION include)
install(DIRECTORY third_party/licenses/ DESTINATION share/licenses)
