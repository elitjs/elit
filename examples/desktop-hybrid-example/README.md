# Elit Desktop Hybrid Example

A small project-style hybrid desktop app: the UI is an HTML page rendered inside WebView2, and the window is **frameless** with an app-drawn title bar (Electron/Tauri style).

## What it shows

- `createWindow({ decorations: false, resizable: true, ... })` for a borderless, edge-to-edge window
- App-drawn title bar: drag region (`windowDrag()`) and window buttons (`minimize`, `maximize`, `unmaximize`, `close`)
- `windowSetAlwaysOnTop(true)`, `windowSetTitle(...)`, `windowEval(...)` backend → page updates
- Page → backend commands through `window.ipc.postMessage('...')` + `onMessage(...)`
- Full-bleed content with no OS border; frameless resize edges are handled automatically by the shell (injected 6px edge probe) — no app code needed
- Window icon auto-prepared from `public/favicon.svg` (SVG rasterized to PNG)

## Project layout

```text
desktop-hybrid-example/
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
node packages/cli/dist/cli.js desktop run examples/desktop-hybrid-example/src/main.ts
```

Run from the example folder:

```bash
cd examples/desktop-hybrid-example
node ../../packages/cli/dist/cli.js desktop run
```

Build output:

```bash
npm run desktop:build
```

Smoke test without leaving the window open:

```bash
ELIT_DESKTOP_AUTO_CLOSE=1 npm run desktop:run
```

PowerShell:

```powershell
$env:ELIT_DESKTOP_AUTO_CLOSE = 1; npm run desktop:run
```

## Notes

- WebView2 does not wire `-webkit-app-region: drag`; the title bar starts a drag by sending a command on `mousedown` and the backend calls `windowDrag()`.
- Window commands are plain strings through `window.ipc.postMessage(...)`; both plain strings and `JSON.stringify({ cmd })` payloads are accepted by the handler in `src/main.ts`.
