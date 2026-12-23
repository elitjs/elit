import { button, div, span } from '@elitjs/el';
import { setDesktopRenderOptions } from '@elitjs/render-context';

const APP_TITLE = 'Elit Native Custom Titlebar';

// Window options: frameless (custom title bar) window driven by the native
// DevLang renderer (desktop/devlang/main.dev + elitwin.c). The icon is
// auto-detected from public/favicon.svg by the CLI.
setDesktopRenderOptions({
    title: APP_TITLE,
    width: 960,
    height: 640,
    decorations: false,
    resizable: true,
    minimizable: true,
    maximizable: true,
    closable: true,
});

function titleButton(label: string, action: string, width: number) {
    return button(
        {
            nativeAction: action,
            style: { width: `${width}px`, height: '28px' },
        },
        label,
    );
}

// The whole bar is a drag region (nativeDrag); the buttons nested inside it
// keep their own hit regions and are checked before the container.
const titlebarRow = div(
    {
        style: {
            flexDirection: 'row',
            padding: '6px',
            gap: '8px',
        },
    },
    span(
        {
            style: {
                width: '540px',
                fontSize: '18px',
                color: '#f8fafc',
            },
        },
        APP_TITLE,
    ),
    titleButton('Minimize', 'desktop:minimize', 84),
    titleButton('Maximize', 'desktop:maximize', 84),
    titleButton('Restore', 'desktop:unmaximize', 84),
    titleButton('Close', 'desktop:close', 76),
);

const titlebar = div(
    {
        nativeDrag: true,
        style: {
            flexDirection: 'column',
            height: '40px',
            backgroundColor: '#1e293b',
            padding: '0px',
        },
    },
    titlebarRow,
);

const contentButtons = div(
    {
        style: {
            flexDirection: 'row',
            gap: '10px',
            padding: '0px',
        },
    },
    button({ nativeAction: 'desktop:ping', style: { width: '150px', height: '40px' } }, 'Ping host'),
    button({ nativeRoute: '/docs/desktop', style: { width: '170px', height: '40px' } }, 'Open docs route'),
    button({ nativeAction: 'desktop:back', style: { width: '110px', height: '40px' } }, 'Back'),
    button({ nativeAction: 'desktop:close', style: { width: '140px', height: '40px' } }, 'Close window'),
);

const page = div(
    {
        style: {
            flexDirection: 'column',
            backgroundColor: '#0f172a',
            padding: '0px',
        },
    },
    titlebar,
    div(
        {
            style: {
                flexDirection: 'column',
                padding: '26px',
                gap: '14px',
            },
        },
        span({ style: { fontSize: '34px', color: '#f8fafc' } }, 'Native desktop, custom title bar'),
        span(
            { style: { fontSize: '16px', color: '#94a3b8' } },
            'Rendered by the DevLang immediate-mode host straight from a plain Elit element tree.',
        ),
        contentButtons,
        div(
            {
                style: {
                    flexDirection: 'column',
                    backgroundColor: '#111c33',
                    padding: '16px',
                    gap: '8px',
                },
            },
            span({ style: { fontSize: '15px', color: '#e2e8f0' } }, 'Try it'),
            span(
                { style: { fontSize: '14px', color: '#94a3b8' } },
                'Drag the title bar to move the window; the title bar is a nativeDrag region.',
            ),
            span(
                { style: { fontSize: '14px', color: '#94a3b8' } },
                'Drag any window edge to resize; Maximize fills the monitor work area.',
            ),
            span(
                { style: { fontSize: '14px', color: '#94a3b8' } },
                'Ping, route and Back actions update the window title (shown in the taskbar).',
            ),
        ),
    ),
);

export default page;
