// elit-devlang WAG shim (file-based IPC for the DevLang desktop shell).
//
// The DevLang shell cannot stream child stdio, so this shim replaces the
// stderr `__WAG__` protocol of the Rust host with files:
//   - commands (backend → shell): appended to %TEMP%\<commandsFile>
//   - messages  (shell → backend): polled from %TEMP%\<ipcFile>
//
// createWindowServer binds a TCP server on 127.0.0.1 (loopback only) and the
// shell navigates the WebView to http://127.0.0.1:<port>.

const fs = require('node:fs');
const path = require('node:path');

const commandsFile = process.env.ELIT_WAG_COMMANDS_FILE;
const ipcFile = process.env.ELIT_WAG_IPC_FILE;
const tempDir = require('node:os').tmpdir();

const __wag = (obj) => {
    if (!commandsFile) return;
    fs.appendFileSync(commandsFile, JSON.stringify(obj) + '\n');
};

let __onMessage = null;

globalThis.createWindow        = (opts) => __wag({ cmd: 'createWindow', opts: opts ?? {} });
globalThis.windowEval          = (code) => __wag({ cmd: 'windowEval', code });
globalThis.onMessage           = (fn) => { __onMessage = fn; };

globalThis.windowMinimize      = () => __wag({ cmd: 'minimize' });
globalThis.windowMaximize      = () => __wag({ cmd: 'maximize' });
globalThis.windowUnmaximize    = () => __wag({ cmd: 'unmaximize' });
globalThis.windowSetTitle      = (title) => __wag({ cmd: 'setTitle', title });
globalThis.windowDrag          = () => __wag({ cmd: 'drag' });
globalThis.windowSetPosition   = (x, y) => __wag({ cmd: 'setPosition', x, y });
globalThis.windowSetSize       = (w, h) => __wag({ cmd: 'setSize', w, h });
globalThis.windowSetAlwaysOnTop = (v) => __wag({ cmd: 'setAlwaysOnTop', value: v });
globalThis.windowQuit          = () => __wag({ cmd: 'quit' });

/** Loopback-only TCP server; the DevLang shell navigates the WebView here. */
globalThis.createWindowServer = async function (app, opts = {}) {
    const http = require('node:http');
    const server = http.createServer(app);
    await new Promise((resolve, reject) => {
        server.listen(opts.port ?? 0, '127.0.0.1', resolve);
        server.on('error', reject);
    });
    const address = server.address();
    const port = typeof address === 'object' && address ? address.port : 0;
    createWindow({ ...(opts ?? {}), proxy_port: port });
    return { port, host: '127.0.0.1', url: `http://127.0.0.1:${port}/` };
};

// Poll the IPC file: each line is forwarded to the backend onMessage handler.
let lastIpcOffset = 0;
setInterval(() => {
    if (!ipcFile || typeof __onMessage !== 'function') return;
    let text = '';
    try {
        text = fs.readFileSync(ipcFile, 'utf8');
    } catch {
        return;
    }
    if (text.length < lastIpcOffset) {
        lastIpcOffset = 0; /* file was truncated/rotated */
    }
    if (text.length <= lastIpcOffset) return;
    const chunk = text.slice(lastIpcOffset);
    lastIpcOffset = text.length;
    for (const line of chunk.split('\n')) {
        const trimmed = line.trim();
        if (trimmed) {
            try { __onMessage(trimmed); } catch (error) { console.error(error); }
        }
    }
}, 16);
