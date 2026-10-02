# Building

The Windows host uses CEF OSR as its core Web Surface backend. The CEF
distribution is a local external dependency (ignored by Git) at
`third_party/cef_binary_154.0.26+ge72305f+chromium-154.0.8037.58_windows64_minimal`.

The supported compiler is Visual Studio 18 Community:

```text
D:\Program Files\Microsoft Visual Studio\18\Community
```

Build from a Visual Studio developer environment:

FydeRhythm is optional and disabled by default. To build the local adapter,
follow `plugins/EXTERNAL_REPOSITORIES.md`, then configure with
`-DOVERLAY_BUILD_FYDE_RHYTHM_NATIVE=ON`.

```bat
call "D:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
cmake -S G:\ai -B G:\ai\build_cef -G Ninja -DCMAKE_BUILD_TYPE=Release -DOVERLAY_BUILD_TESTS=ON -DCEF_ROOT=G:\ai\third_party\cef_binary_154.0.26+ge72305f+chromium-154.0.8037.58_windows64_minimal
cmake --build G:\ai\build_cef --parallel 4
ctest --test-dir G:\ai\build_cef --output-on-failure
```

`build/` and `build_cef/` have independent executable directories. The data
root defaults to `%LOCALAPPDATA%/OverlayHost`; use `--portable` for `<exe>/data`, or
`--data-dir <absolute-path>` to select a specific root. Browser Profile
selection is persisted by `overlay.profile.select` and applies on the next
launch; `--profile <id>` overrides it for one launch. Do not run two hosts
against one data root. Before manually repairing a damaged JSON store, stop
the host and inspect its `.bak`; Chromium's profile directories are durable
user data, not disposable caches.

Plugin packages, enabled state, and native plugin data default to the global
`<data>/plugins/` directory. Package commands accept `scope: "profile"` to use
`<data>/profiles/profile-<active-id>/plugins/` instead; omitted scope means
`"global"`. The manager's install form exposes both scopes. An enabled global
package takes priority over a profile package with the same ID. Disabling or
removing the global package resumes the profile package. Built-in manager and
sample IDs remain global and cannot be installed as catalog packages. Profile
selection takes effect on restart, including its plugin catalog.

Only the current storage layout is supported: browser data lives under
`<data>/chromium/`, workspaces under `<data>/profiles/`, and `profiles.json`
uses schema version 2. Old root-level CEF data and v1 workspace/profile files
are rejected, not migrated. An existing `<exe>/data` directory is ignored
unless `--portable` is passed.

CTest includes storage rollback/selection tests and, when Node is available,
manager UI action and presentation tests. A real CEF regression with synthetic
local site data is available after building the Debug host (tested with Node.js
24; uses `node:sqlite` for an archived-tab fixture while the host is stopped):

```bat
node G:\ai\tests\profile_runtime_test.mjs G:\ai\build\overlay_host.exe
```

It requires ports 43127 and 9222 to be free, starts/stops its own host, and
retains its isolated temporary root for inspection. It covers Profile and
manager isolation, scene placement/pinning across restarts, independent View
resizing, archive restore, Unicode download paths, cancellation, and interrupted
download recovery. Downloads left active by a previous host process are marked
`interrupted`; this does not resume their partial files.

The host and `overlay_cli` use the same control-plane command registry. The
runtime binaries and CEF resources are copied beside `overlay_host.exe` by the
post-build step. CEF initialization must be verified on the target workstation;
the CEF binary distribution is version-coupled to the wrapper and resources.

For automation that needs to send structured commands, `overlay_cli --stdio`
keeps one loopback connection open and reads one JSON request per stdin line.
Each response is written as one JSON line to stdout. For example:

```powershell
'{"command":"markdown-container.update","arguments":{"markdown":"# Hello"}}' |
  .\overlay_cli.exe --stdio
```

The optional port follows `--stdio`; it defaults to `43127`. The existing
single-command form remains available for scripts that already pass JSON as an
argument.

The current implementation has a native C ABI plugin boundary and a loopback
JSON-lines control adapter. The sample plugin owns `plugins/sample/page.html`
and asks the host to create a CEF Surface; the host does not hard-code that
page. The verified Windows path imports CEF's D3D11 shared texture through an
application-owned bridge into a Slang-RHI D3D12 scene and presents it through
DirectComposition. A host-level JS/TS runtime and input routing are present;
general render-pass plugin ABI, TSF/IME end-to-end behavior, and cross-backend
support remain explicit work; they
must not be replaced with a CPU screenshot path or a Web-only plugin sandbox.

The scene tree is exposed consistently through the control plane, CLI and
native plugin ABI. Nodes support named parent/child relationships, reparenting,
recursive visibility and destruction, matrix or TRS transforms, and stable
ordering. Views support independent visibility, opacity, interaction and
surface binding. Picking uses the same camera and world transforms as render.
