# External repositories

`plugins/fyde_rhythm` is an independent repository based on
`https://github.com/FydeOS/fydeRhythm.git`.

The local checkout keeps the upstream history and an overlay-host adapter
commit. It is intentionally excluded from the main repository index. The
host build uses this repository at `plugins/fyde_rhythm` only when
`OVERLAY_BUILD_FYDE_RHYTHM_NATIVE=ON` (default: OFF). The public upstream alone
does not contain the native adapter and overlay packaging files. No public
adapter fork/revision is configured here; use an existing adapter checkout
with `native/CMakeLists.txt`, `plugin.json` and `scripts/package-overlay.mjs`.
Run `pnpm install --frozen-lockfile` in that checkout before enabling the option.

Changes in this independent repository must be saved separately from the host
repository; the host index intentionally does not include them.
