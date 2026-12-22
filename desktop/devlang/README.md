# elit-desktop-native (DevLang)

DevLang implementation of the Elit native desktop host — an immediate-mode
Win32 renderer that consumes the same payload JSON as the egui/eframe Rust
host (`desktop/native_renderer.rs`) and emits the same interaction lines.
Goal: replace the Rust toolchain for the desktop target with the DevLang
toolchain (`d`/`devrun`/`devc`).

## Files

| File | Purpose |
| --- | --- |
| `main.dev` | renderer: payload JSON → tree walk → layout → widgets → interactions |
| `elitwin.c` | Win32 shim: window, message pump, GDI backbuffer, input state, C-owned text-edit buffer |
| `elitwin.dll` | prebuilt shim (adjacent prebuilt DLLs take precedence over automatic C preparation) |
| `sample-payload.json` | sample IR used by `--selftest` |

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
clang -shared -O2 -D_CRT_SECURE_NO_WARNINGS -o elitwin.dll elitwin.c -luser32 -lgdi32
```

Built and tested on Windows ARM64 (Clang 23, `aarch64-pc-windows-msvc`).

## Shim API (superset of the Phase 1 PoC)

Window lifecycle (`win_create`/`win_destroy`/`win_pump`/`win_should_close`),
size (`win_width`/`win_height`), mouse (`win_mouse_x/y/down`), async keys
(`win_key_pressed`), frame (`win_begin_frame`/`win_end_frame`/`win_frame_enter`),
drawing (`win_fill_rect`, `win_rect_outline`, `win_text_sized`,
`win_text_width`), cursors (`win_set_cursor`), titles (`win_set_title`) and a
C-owned focused text-edit buffer (`win_edit_begin`/`win_edit_text`/
`win_edit_enter`/`win_edit_end`) — WM_CHAR/Backspace are handled natively so
DevLang only ever reads complete strings.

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

- Vector drawing (`vector_drawing.rs`), embedded surfaces (webview/video,
  `embedded_surfaces.rs`), pickers/checkbox/radio (`form_controls.rs`),
  `desktopStyleVariants`, multi-value padding/box edges, border radius and
  DPI scaling are not implemented.
- Text rendering is GDI `TextOutW` with Segoe UI (no rich text wrapping).
- Layout is a simplified flex column/row pass (no wrapping, no grow/shrink).
- External routes are logged instead of opened in a browser.
