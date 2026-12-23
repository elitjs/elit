# Elit Desktop Native Example

A small project-style **native** desktop app: the UI is an Elit element tree rendered directly by the DevLang native host (`desktop/devlang/main.dev` + `elitwin.c`) — no browser/WebView involved — inside a **frameless** window with an app-drawn title bar.

## What it shows

- `setDesktopRenderOptions({ decorations: false, resizable: true, ... })` → frameless, edge-to-edge window (no OS title bar, no border)
- Native window chrome: `decorations`, `resizable`, `minimizable`, `maximizable`, `closable`, `alwaysOnTop`, `x`, `y`, `maximized`
- `nativeDrag: true` on the title bar makes it a drag region; buttons nested inside keep their own hit regions
- Built-in window actions: `desktop:minimize`, `desktop:maximize`, `desktop:unmaximize`, `desktop:close`
- Existing built-in actions: `desktop:ping` (title → `… - IPC OK`), `nativeRoute` navigation, `desktop:back`
- Window icon auto-detected from `public/favicon.svg` and rasterized to PNG for the window

## Project layout

```text
desktop-native-example/
  elit.config.ts
  package.json
  public/
    favicon.svg
  src/
    main.ts
```

## Run it

From this folder (root repo dependencies installed / built once):

```bash
npm install
npm run desktop:run
```

From the repository root without installing inside the example:

```bash
node packages/cli/dist/cli.js desktop run --mode native examples/desktop-native-example/src/main.ts
```

Run from the example folder:

```bash
cd examples/desktop-native-example
node ../../packages/cli/dist/cli.js desktop run --mode native
```

Build output:

```bash
npm run desktop:build
```

## Notes

- Native layout supports a subset of CSS: `flexDirection` (`row` / `column`), `padding`, `gap`, `width`, `height`, `backgroundColor`, `color`, `fontSize`. A `row` container shrinks to its content; a `column` container fills the width.
- The window is frameless: the title text is only visible in the taskbar/tooltip (the `desktop:ping` / route actions still update it).
- Unlike the hybrid example, the native host applies its own `WM_NCHITTEST` resize handles along the frame edge.
- Use `elit desktop run --mode native` (or the config above) — hybrid is the default for `desktop.mode`.
