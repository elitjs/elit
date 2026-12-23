import { renderToString } from '@elitjs/dom';
import { button, code, div, h1, li, p, span, ul } from '@elitjs/el';
import {
    createWindow,
    onMessage,
    windowDrag,
    windowMaximize,
    windowMinimize,
    windowQuit,
    windowSetAlwaysOnTop,
    windowSetTitle,
    windowUnmaximize,
    windowEval,
} from '@elitjs/desktop';

const APP_TITLE = 'Elit Hybrid Custom Titlebar';
const shouldAutoClose = typeof process !== 'undefined' && process.env?.ELIT_DESKTOP_AUTO_CLOSE === '1';

const pageStyle = {
    minHeight: '100%',
    background: 'linear-gradient(160deg, #0f172a 0%, #111827 55%, #1e293b 100%)',
    color: '#e5e7eb',
    fontFamily: '"Segoe UI", Tahoma, Geneva, Verdana, sans-serif',
    padding: '28px',
};

const shellStyle = {
    maxWidth: '880px',
    margin: '0 auto',
    background: 'rgba(15, 23, 42, 0.72)',
    border: '1px solid rgba(148, 163, 184, 0.18)',
    borderRadius: '22px',
    boxShadow: '0 22px 70px rgba(0, 0, 0, 0.35)',
    padding: '28px 30px',
};

const actionStyle = {
    border: 'none',
    borderRadius: '12px',
    padding: '11px 16px',
    fontSize: '14px',
    fontWeight: '700',
    cursor: 'pointer',
    color: '#0f172a',
};

function actionButton(label: string, command: string, background: string) {
    return button(
        {
            'data-command': command,
            style: { ...actionStyle, background },
            type: 'button',
        },
        label,
    );
}

const content = div(
    { style: pageStyle },
    div(
        { style: shellStyle },
        span(
            {
                style: {
                    display: 'inline-block',
                    fontSize: '12px',
                    fontWeight: '700',
                    letterSpacing: '0.08em',
                    textTransform: 'uppercase',
                    color: '#7dd3fc',
                    marginBottom: '12px',
                },
            },
            'Hybrid surface · WebView2',
        ),
        h1(
            {
                style: {
                    fontSize: '36px',
                    lineHeight: '1.1',
                    margin: '0 0 12px',
                },
            },
            'Frameless window with a custom title bar',
        ),
        p(
            {
                style: {
                    fontSize: '16px',
                    lineHeight: '1.7',
                    margin: '0 0 18px',
                    color: '#cbd5e1',
                },
            },
            'The bar above is HTML drawn by this page — there is no OS title bar. Drag it to move the window; the window buttons call the desktop shell through ',
            code('window.ipc.postMessage(...)'),
            '.',
        ),
        div(
            { style: { display: 'flex', flexWrap: 'wrap', gap: '10px', margin: '0 0 18px' } },
            actionButton('Ping backend', 'ping', '#7dd3fc'),
            actionButton('Reset title', 'reset', '#fde68a'),
            actionButton('Always on top', 'alwaysOnTop', '#86efac'),
            actionButton('Minimize', 'minimize', '#c4b5fd'),
            actionButton('Maximize', 'maximize', '#fbcfe8'),
            actionButton('Restore', 'unmaximize', '#fcd34d'),
            actionButton('Quit', 'close', '#fca5a5'),
        ),
        p(
            {
                id: 'status',
                style: {
                    minHeight: '24px',
                    margin: '0 0 20px',
                    padding: '12px 14px',
                    borderRadius: '12px',
                    background: 'rgba(56, 189, 248, 0.08)',
                    border: '1px solid rgba(56, 189, 248, 0.22)',
                    color: '#bae6fd',
                    fontSize: '14px',
                    lineHeight: '1.5',
                },
            },
            'Waiting for an action…',
        ),
        ul(
            {
                style: {
                    margin: '0',
                    paddingLeft: '20px',
                    lineHeight: '1.9',
                    color: '#94a3b8',
                    fontSize: '14px',
                },
            },
            li('Title bar: drag anywhere on the bar (not on the buttons) to move the window.'),
            li('Minimize / Maximize / Restore / Close and Always-on-top are shell commands.'),
            li('Frameless windows are resizable: drag any window edge (the shell injects a 6px edge probe).'),
            li(code('ELIT_DESKTOP_AUTO_CLOSE=1'), ' quits right after the page signals ready.'),
        ),
    ),
);

const pageCss = `
  * { box-sizing: border-box; }
  html, body { margin: 0; height: 100%; }
  body { overflow: hidden; background: #0f172a; }
  .titlebar {
    height: 40px;
    display: flex;
    align-items: stretch;
    background: #1e293b;
    border-bottom: 1px solid rgba(148, 163, 184, 0.18);
    font-family: "Segoe UI", Tahoma, Geneva, Verdana, sans-serif;
    user-select: none;
    -webkit-user-select: none;
  }
  .titlebar-drag {
    flex: 1;
    display: flex;
    align-items: center;
    gap: 10px;
    padding: 0 14px;
    cursor: default;
  }
  .app-dot {
    width: 10px;
    height: 10px;
    border-radius: 50%;
    background: #38bdf8;
    box-shadow: 0 0 12px rgba(56, 189, 248, 0.8);
  }
  .titlebar-title {
    color: #e2e8f0;
    font-size: 13px;
    letter-spacing: 0.02em;
  }
  .titlebar-actions {
    display: flex;
    align-items: center;
    gap: 6px;
    padding: 0 8px;
  }
  .win-btn {
    width: 34px;
    height: 26px;
    display: inline-flex;
    align-items: center;
    justify-content: center;
    border: 0;
    border-radius: 7px;
    background: #334155;
    color: #e2e8f0;
    font-size: 14px;
    line-height: 1;
    cursor: pointer;
  }
  .win-btn:hover { background: #475569; }
  .win-btn.close:hover { background: #dc2626; }
  .content { height: calc(100vh - 40px); overflow: auto; }
`;

const html = `<!doctype html>
<html lang="en">
  <head>
    <meta charset="utf-8" />
    <meta name="viewport" content="width=device-width, initial-scale=1" />
    <title>${APP_TITLE}</title>
    <style>${pageCss}</style>
  </head>
  <body>
    <header class="titlebar">
      <div class="titlebar-drag" id="titlebar-drag">
        <span class="app-dot"></span>
        <span class="titlebar-title">${APP_TITLE}</span>
      </div>
      <div class="titlebar-actions">
        <button class="win-btn" data-command="minimize" title="Minimize">&#8211;</button>
        <button class="win-btn" data-command="maximize" title="Maximize">&#9633;</button>
        <button class="win-btn" data-command="unmaximize" title="Restore">&#10064;</button>
        <button class="win-btn close" data-command="close" title="Close">&#215;</button>
      </div>
    </header>
    <main class="content">${renderToString(content)}</main>
    <script>
      (function () {
        const send = (command) => {
          if (window.ipc) window.ipc.postMessage(command);
        };

        document.getElementById('titlebar-drag').addEventListener('mousedown', (event) => {
          if (event.button === 0) send('drag');
        });

        document.addEventListener('click', (event) => {
          const target = event.target instanceof Element ? event.target.closest('[data-command]') : null;
          if (!target) return;
          send(target.getAttribute('data-command'));
        });

        window.addEventListener('DOMContentLoaded', () => send('ready'));
      })();
    </script>
  </body>
</html>`;

function normalizeCommand(message: string): string {
    try {
        const parsed = JSON.parse(message) as unknown;
        if (typeof parsed === 'string') return parsed;
        if (parsed && typeof parsed === 'object' && typeof (parsed as { cmd?: unknown }).cmd === 'string') {
            return (parsed as { cmd: string }).cmd;
        }
    } catch {
        // plain string command
    }
    return message;
}

function setStatus(text: string): void {
    const json = JSON.stringify(text);
    windowEval(`(() => { const el = document.getElementById('status'); if (el) el.textContent = ${json}; })();`);
}

onMessage((message) => {
    const command = normalizeCommand(message);

    if (command === 'ready') {
        windowSetTitle(APP_TITLE);
        setStatus('Page ready — the shell is listening.');
        if (shouldAutoClose) {
            windowQuit();
        }
        return;
    }

    if (command === 'drag') {
        windowDrag();
        return;
    }

    if (command === 'ping') {
        windowSetTitle(`${APP_TITLE} - IPC OK`);
        setStatus('pong from the backend — IPC roundtrip works.');
        return;
    }

    if (command === 'reset') {
        windowSetTitle(APP_TITLE);
        setStatus('Window title reset.');
        return;
    }

    if (command === 'alwaysOnTop') {
        windowSetAlwaysOnTop(true);
        setStatus('Window is now always on top.');
        return;
    }

    if (command === 'minimize') {
        windowMinimize();
        return;
    }

    if (command === 'maximize') {
        windowMaximize();
        return;
    }

    if (command === 'unmaximize') {
        windowUnmaximize();
        return;
    }

    if (command === 'close') {
        windowQuit();
    }
});

createWindow({
    title: APP_TITLE,
    width: 960,
    height: 680,
    decorations: false,
    resizable: true,
    minimizable: true,
    maximizable: true,
    closable: true,
    icon: './public/favicon.svg',
    html,
});
