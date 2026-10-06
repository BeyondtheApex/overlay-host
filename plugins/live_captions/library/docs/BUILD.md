# Build notes

| Component | Revision |
|---|---|
| NVIDIA NeMo-Speech.cpp | v0.2.0, 47f4376 (2026-10-02) |
| llama.cpp / ggml | bd4f514db14d87fded667787a7a963bfbaa98e89 |
| ggml changes | The 19-patch series shipped with that NeMo release |
| SentencePiece | v0.2.0, static with bundled protobuf |
| miniaudio | 9634bedb5b5a2ca38c1ee7108a9358a4e233f14d |

Windows uses exactly four ggml backend DLLs from NVIDIA's official v0.2.0 Windows Vulkan archive. SHA256 values are in third_party/ggml/hashes.json. The verified release archive SHA256 is EDF15A04BA98740AA0AB75AE4681AC7AD0A488B22B35CE2CBEBD10590BB1C1E1. Matching patched headers are required: stock headers can shift custom operation enums and corrupt inference.

NeMo ASR/diarization, SentencePiece and miniaudio are compiled privately into meeting_native.dll. Only ggml.dll, ggml-base.dll, ggml-cpu.dll and ggml-vulkan.dll accompany it, plus the Microsoft C++ runtime if absent system-wide. Models and GPU drivers are separate.

Preparation scripts reconstruct modified vendor sources from pinned archives under ../research. Ordinary builds use the prepared self-contained third_party tree; Python is only a preparation/analysis tool. MSVC import-library tools are needed only to regenerate imports from verified DLL exports.

Generated NeMo changes: private static visibility; CJK token timing; intermediate word timing; late-punctuation accessor; explicit ASR CPU thread limit; range-based diarization output; old-probability discard after consumption. Model networks are not rewritten and no training framework runs in the library.

Source-built Vulkan on another 64-bit platform uses MN_PREBUILT_GGML=OFF plus a build-time Vulkan SDK/shader compiler. This path has not been validated here. The source tree is not evidence of a successful platform test.

Distributions need third-party notices and model licenses. tools/package.ps1 creates a package with binaries, header, import library, examples, documentation and SHA256 manifest. Models are separate explicit paths, with no silent download or recording.

Both model cards currently specify OpenMDW 1.1; pinned model cards and a saved license page are included under share/licenses/meeting-native-dependencies. The weights remain outside the binary package. docs/models.json records their local SHA256 hashes and exact sizes. Applications can use find_package(meeting_native 1 CONFIG REQUIRED) and link meeting_native::meeting_native from the installed CMake package.
