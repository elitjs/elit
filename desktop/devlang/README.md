# elit-desktop-native (DevLang)

DevLang implementation of the Elit native desktop host — an immediate-mode
Win32 renderer that consumes the same payload JSON as the egui/eframe Rust
host (`desktop/native_renderer.rs`) and emits the same interaction lines.
Goal: replace the Rust toolchain for the desktop target with the DevLang
toolchain (`d`/`devrun`/`devc`).

## Files

| File | Purpose |
| --- | --- |
| `main.dev` | native renderer: payload JSON → tree walk → layout → widgets → interactions |
| `shell.dev` | desktop shell: WebView2 host for externally-run JS runtimes (bun/node/deno child + command/IPC files, loopback HTTP server) |
| `elitwin.c` | Win32 shim: window, message pump, GDI backbuffer, input state, C-owned text-edit buffer, plus the full WebView2 COM host (environment/controller completed handlers, web-message queue, options object with additional browser arguments) |
| `elitwin.dll` | prebuilt shim (adjacent prebuilt DLLs take precedence over automatic C preparation) |
| `wag-shim.js` | JS shim bridging external runtimes to the shell via command/IPC files |
| `icon-raster.cjs` | dependency-free icon preparation shared by the CLI and wag-shim: rasterizes SVG window icons to PNG and converts ICO to PNG on macOS |
| `sample-payload.json` | sample IR used by `--selftest` |
| `webview2/` | Microsoft.Web.WebView2 SDK (header + per-arch loaders under `build/native/<arch>/`), extracted from the NuGet package |

## Run

From the repository root (DevLang executable from `DevLang/target/release/`):

```sh
d desktop/devlang/main.dev desktop/devlang/sample-payload.json   # interactive window
d desktop/devlang/main.dev -- --selftest                          # 90 frames + synthetic press
```

Selftest expectation: `SELFTEST PASS: interaction emitted -> {"action":"desktop:ping",...}`
and the interaction line appended to `.elit-devlang-selftest.jsonl`.

## Shim build

Automatic C preparation compiles `elitwin.c` but does not link the OS
libraries, so prebuild the DLL once (adjacent prebuilt DLLs take precedence):

```sh
clang -shared -O2 -D_CRT_SECURE_NO_WARNINGS -o elitwin.dll elitwin.c -luser32 -lgdi32 -lole32
```

Built and tested on Windows ARM64 (Clang 23, `aarch64-pc-windows-msvc`).

## Shim API (superset of the Phase 1 PoC)

Window lifecycle (`win_create`/`win_destroy`/`win_pump`/`win_should_close`),
size (`win_width`/`win_height`), mouse (`win_mouse_x/y/down`), async keys
(`win_key_pressed`), frame (`win_begin_frame`/`win_end_frame`/`win_frame_enter`),
drawing (`win_fill_rect`, `win_rect_outline`, `win_text_sized`,
`win_text_width`), cursors (`win_set_cursor`), titles (`win_set_title`), window
icons (`win_set_icon`; Win32 accepts ICO via `LoadImage` and PNG via
`CreateIconFromResourceEx`, Linux GTK uses `gtk_window_set_icon_from_file`,
macOS sets the Dock icon through AppKit) and a C-owned focused text-edit
buffer (`win_edit_begin`/`win_edit_text`/`win_edit_enter`/`win_edit_end`) —
WM_CHAR/Backspace are handled natively so DevLang only ever reads complete
strings. The hybrid shell also exports `webview_set_icon`. The native payload
carries `window.icon` (the CLI resolves `desktopRenderOptions.icon` or
auto-detects `icon.*`/`favicon.*` and rasterizes SVG to PNG); hybrid
`createWindow({ icon })` receives the same treatment through wag-shim.

## Interaction contract (parity with the Rust host)

- Press on an element with `nativeAction`/`nativeRoute`: emits
  `{"action","route","payload"}` where `payload` merges the control event
  (`{"event":"press","sourceTag":...}`) and parses `nativePayload` JSON.
- Enter inside a focused input: emits `{"event":"change","sourceTag":...,
  "inputType":...,"value":...}` as the payload.
- Built-in actions: `desktop:quit`, `desktop:ping`, `desktop:back`,
  `desktop:forward`, `desktop:clear-route`, `desktop:navigate` (internal
  routes update a navigation history and the window title; external
  `http(s)` routes are logged, not opened).
- Output: appended to `interactionOutput.file` as JSON lines and/or printed
  as `ELIT_NATIVE_INTERACTION {json}` on stdout.

## Shipping (Phase 4)

`std/json`/`std/fs`/`std/cli` are source-runtime modules, so run via `d run`
or ship as a bundled executable that embeds the runtime:

```sh
d bundle desktop/devlang/main.dev -o elit-desktop-native.exe
```

`elit-desktop-native.exe [payload.json]` then mirrors the Rust binary's
contract (auto-detects `elit-desktop-native.json` beside the executable is
planned; pass the payload path explicitly today). The `d build` native
compiler path is not usable yet because the stdlib modules above are
runtime-only in DevLang.

## Known gaps vs the Rust host (next phases)

- **Rust is fully removed**: the hybrid webview runtime shell
  (`desktop/main.rs` + `desktop/runtime/` + Cargo) was the last Rust piece and
  is replaced by `shell.dev` + `wag-shim.js`. The embedded QuickJS runtime
  mode is dropped — use `--runtime bun|node|deno` (external runtimes only).
- **WebView2 hosting note**: environment/controller creation follows the
  official pattern (vtable layouts verified against WebView2.h with compiler
  `offsetof`, COM STA init on the creating thread, exact completed-handler
  IIDs, free-threaded marshaler on the options object, self-locating loader).
  Two lifetime rules matter: the completed handler must AddRef the controller
  before returning (WebView2 releases its own reference, and later bounds
  updates then call through a freed vtable), and `put_Bounds` must not run
  inside `WM_SIZE` — the window proc only records the size and the UI worker
  applies it after pumping messages. With both in place the hybrid shell runs
  end-to-end (HTML render, IPC roundtrip, window icon).
- WebView/Media surfaces render placeholders (WebView2 COM script bridges,
  media playback and `drawOps` canvas commands are not implemented yet).
- Vector paths with cubic curves are stroked without fill; rich text
  wrapping, border-radius clipping and DPI scaling are pending.
- The `elit desktop build` runtime-bundle flow writes the payload JSON beside
  the executable instead of the old ELITNUI1 trailer embedding.
