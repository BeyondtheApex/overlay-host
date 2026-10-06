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

Startup/Agent regressions use the actual rebuilt executable (building only core
tests is insufficient):

```bat
cmake --build G:\ai\build --target overlay_host overlay_cef_lifecycle_tests overlay_core_tests overlay_agent_host_fixture --parallel 4
G:\ai\build\overlay_cef_lifecycle_tests.exe
node G:\ai\tests\acp_runtime_test.mjs G:\ai\build\overlay_host.exe
```

The ACP test uses a local protocol fixture: no installed Agent, login, or
manually started service is needed. It checks automatic process launch, the
real CEF page/settings, streamed Markdown, restart/session recovery, early
shutdown during plugin loading, bridge error responses, and independent MCP
clients with selected typed tools. It retains synthetic data/logs/screenshots.
The CEF test covers browser creation canceled before the first message pump and
shutdown with pending creates. The bridge and host must share the MSVC exception
ABI (`_HAS_EXCEPTIONS=1`); CEF wrapper defaults must not leak into host code.

Configure `-DOVERLAY_TEST_REAL_HOST=ON` to include these and the existing desktop
runtime scenarios in CTest. They run serially and need ports 43127/9222 free.
Physical mouse/keyboard and desktop pixel tests additionally require an
unobstructed interactive desktop; don't interact with other windows during them.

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

Command contracts belong to the code registering each command. Host modules
set `CommandDescription::input_schema_json` alongside their handlers; native
plugins set `ovl_command_description::input_schema_json`; script plugins pass
`{inputSchema: ...}` to `overlay.commands.register`. Schemas use JSON Schema
Draft 7. New non-IME commands must provide an explicit input schema, including
an object with `additionalProperties: false` for commands without arguments.
Share reusable schema fragments within the owning module or plugin rather
than introducing a host lookup table keyed by command names.

The generic registry validates the supplied contracts and publishes them in
`overlay.commands.list`/`describe`. MCP reads these definitions and adapts
their transport shape; it has no separate business schema catalog. Legacy
plugins without schemas retain generic ABI compatibility (`boolean` for the
boolean argument flag, otherwise unconstrained `{}`). This fallback is not
field-level schema coverage. Core tests verify registration/reload ownership;
the real-host ACP test verifies every loaded non-IME command has an explicit
contract, checks rejected arguments, and repeats the audit after restart.

See [plugin-command-contracts.md](docs/plugin-command-contracts.md) for purpose
metadata, registration acknowledgements, runtime policies, bundled-package
restore, scoped dispatch, and the exact input/output coverage boundary.
`tests/plugin_boundary_runtime_test.mjs` additionally checks the expected
registration set, malformed IPC quarantine, reentrant script calls, failure
restart, dependency handling and persisted bundled disable/removal.

The optional native live-caption plugin lives in plugins/live_captions.
Use its standalone Release build and tools/install.mjs to link it into a running
host, or configure OVERLAY_BUILD_LIVE_CAPTIONS=ON after preparing its pinned
dependencies. Its runtime package is staged as live_captions beside the host
and discovered by the optional bundled-package entry. Models remain explicit
external paths. Its README and VALIDATION.md describe setup and real-host tests.
