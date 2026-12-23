/*
 * elitwin.c — platform shim for the elit desktop DevLang renderer and
 * hybrid webview shell. One source file, three backends behind #ifdef:
 *
 *   _WIN32    Win32/GDI windows + WebView2 (elitwin.dll)
 *   __linux__ GTK3 + cairo + Pango windows + WebKitGTK (libelitwin.so)
 *   __APPLE__ AppKit + WKWebView via the Objective-C runtime C API
 *             (libelitwin.dylib)
 *
 * Every backend exports the same win_* (native renderer) and webview_*
 * (hybrid shell) symbols, so main.dev and shell.dev are platform-agnostic.
 *
 * Build:
 *   Windows: clang -shared -O2 -o elitwin.dll elitwin.c -luser32 -lgdi32 -lole32
 *   Linux:   apt install libgtk-3-dev libwebkit2gtk-4.1-dev   (once)
 *            cc -shared -O2 -fPIC -o libelitwin.so elitwin.c
 *   macOS:   cc -dynamiclib -O2 -o libelitwin.dylib elitwin.c
 *            (needs Xcode Command Line Tools)
 */

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "ole32.lib")
#include <objbase.h>
#endif
#ifdef __APPLE__
#include <objc/runtime.h>
#include <objc/message.h>
#include <stdlib.h>
#endif

#if defined(_WIN32)
#define DEVLANG_API __declspec(dllexport)
#elif defined(__GNUC__)
#define DEVLANG_API __attribute__((visibility("default")))
#else
#define DEVLANG_API
#endif

#define ELIT_EDIT_CAPACITY 8192

/* Window option flag bits shared by win_set_window_flags and
   webview_set_window_flags (computed by main.dev / shell.dev from payload
   and createWindow options). */
#define ELIT_WF_DECORATIONS 1
#define ELIT_WF_RESIZABLE 2
#define ELIT_WF_MINIMIZABLE 4
#define ELIT_WF_MAXIMIZABLE 8
#define ELIT_WF_CLOSABLE 16
#define ELIT_WF_ALWAYS_ON_TOP 32
#define ELIT_WF_DEFAULT (ELIT_WF_DECORATIONS | ELIT_WF_RESIZABLE | ELIT_WF_MINIMIZABLE | ELIT_WF_MAXIMIZABLE | ELIT_WF_CLOSABLE)

#if defined(_WIN32)



static HWND g_hwnd = NULL;
static int g_width = 0;
static int g_height = 0;
static int g_mouseX = 0;
static int g_mouseY = 0;
static int g_mouseDown = 0;
static int g_shouldClose = 0;
static int g_frameEnter = 0; /* Enter pressed while the edit buffer was active */
static HDC g_memDC = NULL;
static HBITMAP g_memBM = NULL;
static HGDIOBJ g_oldBM = NULL;
static HFONT g_fonts[16];
static int32_t g_fontSizes[16];
static int g_fontCount = 0;
static HFONT g_activeFont = NULL;
static int32_t g_activeFontSize = 0;
static COLORREF g_bg = RGB(16, 20, 28);
static HCURSOR g_cursorArrow = NULL;
static HCURSOR g_cursorText = NULL;

/* C-owned text edit buffer for the focused input. */
static char g_edit[ELIT_EDIT_CAPACITY];
static int g_editLen = 0;
static int g_editActive = 0;

static COLORREF devlang_to_colorref(int32_t rgb) {
    /* DevLang side uses 0xRRGGBB; COLORREF is 0x00BBGGRR. */
    return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}

static HFONT font_for_size(int32_t size) {
    int i;
    for (i = 0; i < g_fontCount; i++) {
        if (g_fontSizes[i] == size) return g_fonts[i];
    }
    if (g_fontCount >= 16) return g_fonts[0];
    {
        HFONT font = CreateFontW(-size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        if (!font) return NULL;
        g_fonts[g_fontCount] = font;
        g_fontSizes[g_fontCount] = size;
        g_fontCount += 1;
        return font;
    }
}

static void select_font(int32_t size) {
    HFONT font = font_for_size(size > 0 ? size : 16);
    if (font && font != g_activeFont) {
        SelectObject(g_memDC, font);
        g_activeFont = font;
        g_activeFontSize = size;
    }
}

static void ensure_backbuffer(int w, int h) {
    HDC windowDC;

    if (w <= 0) w = 1;
    if (h <= 0) h = 1;

    if (g_memDC) {
        DeleteDC(g_memDC);
        g_memDC = NULL;
    }
    if (g_memBM) {
        DeleteObject(g_memBM);
        g_memBM = NULL;
        g_oldBM = NULL;
    }

    windowDC = GetDC(g_hwnd);
    g_memDC = CreateCompatibleDC(windowDC);
    g_memBM = CreateCompatibleBitmap(windowDC, w, h);
    g_oldBM = SelectObject(g_memDC, g_memBM);
    ReleaseDC(g_hwnd, windowDC);

    g_activeFont = NULL;
    select_font(16);
    SetBkMode(g_memDC, TRANSPARENT);
}

static void apply_edit_char(WCHAR ch) {
    char utf8[8];
    int len;

    if (ch == L'\r' || ch == L'\n') {
        g_frameEnter = 1;
        return;
    }
    if (ch == 8 || ch == 127) { /* backspace: strip one UTF-8 character */
        while (g_editLen > 0 && (g_edit[g_editLen - 1] & 0xC0) == 0x80) g_editLen -= 1;
        if (g_editLen > 0) g_editLen -= 1;
        g_edit[g_editLen] = 0;
        return;
    }

    len = WideCharToMultiByte(CP_UTF8, 0, &ch, 1, utf8, sizeof(utf8), NULL, NULL);
    if (len <= 0) return;
    if (g_editLen + len >= ELIT_EDIT_CAPACITY) return;
    memcpy(g_edit + g_editLen, utf8, (SIZE_T)len);
    g_editLen += len;
    g_edit[g_editLen] = 0;
}

static int utf8_to_utf16(const char *utf8, WCHAR **out) {
    int count = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    WCHAR *wide;
    if (count <= 0) return 0;
    wide = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)count * sizeof(WCHAR));
    if (!wide) return 0;
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide, count);
    *out = wide;
    return count;
}

/* ---- window icons ----
 * .ico files load through LoadImage; any other file (the CLI/wag-shim
 * rasterizes SVG to PNG) is treated as a raw PNG, which
 * CreateIconFromResourceEx accepts directly as icon image data. */
static HICON g_winIconBig = NULL;
static HICON g_winIconSmall = NULL;

static HICON elit_load_icon_sized(const char *path, int cx, int cy) {
    WCHAR *wpath = NULL;
    HICON icon = NULL;
    if (!path || !path[0]) return NULL;
    if (utf8_to_utf16(path, &wpath) <= 0) return NULL;
    icon = (HICON)LoadImageW(NULL, wpath, IMAGE_ICON, cx, cy, LR_LOADFROMFILE);
    if (!icon) {
        HANDLE file = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD size = GetFileSize(file, NULL);
            if (size >= 8 && size <= 16u * 1024u * 1024u) {
                unsigned char *data = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, size);
                if (data) {
                    DWORD got = 0;
                    if (ReadFile(file, data, size, &got, NULL) && got == size &&
                        data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') {
                        icon = CreateIconFromResourceEx(data, size, TRUE, 0x00030000, cx, cy, LR_DEFAULTCOLOR);
                    }
                    HeapFree(GetProcessHeap(), 0, data);
                }
            }
            CloseHandle(file);
        }
    }
    HeapFree(GetProcessHeap(), 0, wpath);
    return icon;
}

static void elit_apply_window_icon(HWND hwnd, const char *path) {
    HICON big, smallIcon;
    if (!hwnd || !path || !path[0]) return;
    big = elit_load_icon_sized(path, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
    if (!big) return;
    smallIcon = elit_load_icon_sized(path, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
    if (g_winIconSmall && g_winIconSmall != g_winIconBig) DestroyIcon(g_winIconSmall);
    if (g_winIconBig) DestroyIcon(g_winIconBig);
    g_winIconBig = big;
    g_winIconSmall = smallIcon ? smallIcon : big;
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_winIconBig);
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_winIconSmall);
}

/* ---- window chrome options (custom title bar support) ---- */
static int32_t g_winFlags = ELIT_WF_DEFAULT;

/* Structural window style bits for the option flags. With decorations the
   window is a normal caption frame; without them it becomes a WS_POPUP
   (custom title bar) window that keeps WS_THICKFRAME resizing when asked. */
static LONG_PTR elit_window_style_bits(int32_t flags) {
    LONG_PTR style;
    if (flags & ELIT_WF_DECORATIONS) {
        style = WS_OVERLAPPED | WS_CAPTION;
        if (flags & ELIT_WF_CLOSABLE) style |= WS_SYSMENU;
        if (flags & ELIT_WF_RESIZABLE) style |= WS_THICKFRAME;
        if (flags & ELIT_WF_MINIMIZABLE) style |= WS_MINIMIZEBOX;
        if (flags & ELIT_WF_MAXIMIZABLE) style |= WS_MAXIMIZEBOX;
    } else {
        style = WS_POPUP;
        if (flags & ELIT_WF_RESIZABLE) style |= WS_THICKFRAME;
        if (flags & ELIT_WF_MINIMIZABLE) style |= WS_MINIMIZEBOX;
        if (flags & ELIT_WF_MAXIMIZABLE) style |= WS_MAXIMIZEBOX;
    }
    return style;
}

static void elit_apply_window_flags(HWND hwnd, int32_t flags) {
    LONG_PTR style;
    if (!hwnd) return;
    style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    style &= ~(LONG_PTR)(WS_OVERLAPPED | WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    style |= elit_window_style_bits(flags);
    SetWindowLongPtrW(hwnd, GWL_STYLE, style);
    SetWindowPos(hwnd, (flags & ELIT_WF_ALWAYS_ON_TOP) ? HWND_TOPMOST : HWND_NOTOPMOST,
                 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

/* A WS_POPUP (frameless) window maximizes over the taskbar by default;
   WM_GETMINMAXINFO clamps the maximized rect to the monitor work area. */
static void elit_fill_max_info(HWND hwnd, MINMAXINFO *mmi) {
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
        mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
        mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
        mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
        mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
    }
}

/* Frameless resizable windows drop the non-client frame completely
   (WM_NCCALCSIZE returns 0 so the client area covers the whole window rect);
   WM_NCHITTEST restores the resize handles along the outer edge. */
static LRESULT elit_frameless_hit_test(HWND hwnd, LPARAM lp) {
    POINT pt;
    RECT wr;
    int border;
    int left, right, top, bottom;
    if (IsZoomed(hwnd)) return HTCLIENT;
    pt.x = (int)(short)LOWORD(lp);
    pt.y = (int)(short)HIWORD(lp);
    if (!GetWindowRect(hwnd, &wr)) return HTCLIENT;
    border = GetSystemMetrics(SM_CXFRAME);
    if (border < 4) border = 4;
    if (border > 12) border = 12;
    left = pt.x < wr.left + border;
    right = pt.x >= wr.right - border;
    top = pt.y < wr.top + border;
    bottom = pt.y >= wr.bottom - border;
    if (top && left) return HTTOPLEFT;
    if (top && right) return HTTOPRIGHT;
    if (bottom && left) return HTBOTTOMLEFT;
    if (bottom && right) return HTBOTTOMRIGHT;
    if (left) return HTLEFT;
    if (right) return HTRIGHT;
    if (top) return HTTOP;
    if (bottom) return HTBOTTOM;
    return HTCLIENT;
}

/* Edge numbering shared by webview_start_resize (shell.dev JS edge probe):
   0 left, 1 right, 2 top, 3 bottom, 4 top-left, 5 top-right, 6 bottom-left,
   7 bottom-right. Starts the OS resize loop via WM_NCLBUTTONDOWN. */
static void elit_start_resize(HWND hwnd, int edge) {
    WPARAM hit;
    if (!hwnd) return;
    switch (edge) {
        case 0: hit = HTLEFT; break;
        case 1: hit = HTRIGHT; break;
        case 2: hit = HTTOP; break;
        case 3: hit = HTBOTTOM; break;
        case 4: hit = HTTOPLEFT; break;
        case 5: hit = HTTOPRIGHT; break;
        case 6: hit = HTBOTTOMLEFT; break;
        case 7: hit = HTBOTTOMRIGHT; break;
        default: return;
    }
    ReleaseCapture();
    SendMessageW(hwnd, WM_NCLBUTTONDOWN, hit, 0);
}

static LRESULT CALLBACK devlang_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CLOSE:
            g_shouldClose = 1;
            return 0;
        case WM_DESTROY:
            g_shouldClose = 1;
            PostQuitMessage(0);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                g_width = LOWORD(lp);
                g_height = HIWORD(lp);
                ensure_backbuffer(g_width, g_height);
            }
            return 0;
        case WM_GETMINMAXINFO: {
            LRESULT result = DefWindowProcW(hwnd, msg, wp, lp);
            if (!(g_winFlags & ELIT_WF_DECORATIONS)) {
                elit_fill_max_info(hwnd, (MINMAXINFO *)lp);
            }
            return result;
        }
        case WM_NCCALCSIZE:
            if (wp && !(g_winFlags & ELIT_WF_DECORATIONS)) {
                return 0; /* frameless: client area covers the whole window */
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_NCHITTEST: {
            if (!(g_winFlags & ELIT_WF_DECORATIONS) && (g_winFlags & ELIT_WF_RESIZABLE)) {
                LRESULT hit = elit_frameless_hit_test(hwnd, lp);
                if (hit != HTCLIENT) return hit;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        case WM_MOUSEMOVE:
            g_mouseX = (short)LOWORD(lp);
            g_mouseY = (short)HIWORD(lp);
            return 0;
        case WM_LBUTTONDOWN:
            g_mouseDown = 1;
            g_mouseX = (short)LOWORD(lp);
            g_mouseY = (short)HIWORD(lp);
            return 0;
        case WM_LBUTTONUP:
            g_mouseDown = 0;
            g_mouseX = (short)LOWORD(lp);
            g_mouseY = (short)HIWORD(lp);
            return 0;
        case WM_CHAR:
            if (g_editActive) apply_edit_char((WCHAR)wp);
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            if (g_memDC) {
                BitBlt(dc, 0, 0, g_width, g_height, g_memDC, 0, 0, SRCCOPY);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

DEVLANG_API int32_t win_create(const char *title, int32_t w, int32_t h) {
    WNDCLASSEXW wc;
    RECT rect;
    WCHAR *titleW = NULL;
    int titleChars;
    LONG_PTR style;

    if (g_hwnd) return 1;

    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = devlang_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"ElitDesktopDevLang";
    if (!RegisterClassExW(&wc)) return 0;

    g_cursorArrow = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    g_cursorText = LoadCursorW(NULL, (LPCWSTR)IDC_IBEAM);

    style = elit_window_style_bits(g_winFlags);
    rect.left = 0;
    rect.top = 0;
    rect.right = w;
    rect.bottom = h;
    if (g_winFlags & ELIT_WF_DECORATIONS) {
        /* frameless windows have no non-client frame: w x h is the window size */
        AdjustWindowRect(&rect, style, FALSE);
    }

    titleChars = utf8_to_utf16(title ? title : "", &titleW);
    if (titleChars <= 0) return 0;

    g_hwnd = CreateWindowExW(
        0, wc.lpszClassName, titleW, style,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rect.right - rect.left, rect.bottom - rect.top,
        NULL, NULL, wc.hInstance, NULL);
    HeapFree(GetProcessHeap(), 0, titleW);
    if (!g_hwnd) return 0;

    g_width = w;
    g_height = h;
    ShowWindow(g_hwnd, SW_SHOW);
    if (g_winFlags & ELIT_WF_ALWAYS_ON_TOP) {
        SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    ensure_backbuffer(w, h);
    return 1;
}

DEVLANG_API void win_destroy(void) {
    int i;
    if (g_hwnd) {
        DestroyWindow(g_hwnd);
        g_hwnd = NULL;
    }
    if (g_winIconSmall && g_winIconSmall != g_winIconBig) DestroyIcon(g_winIconSmall);
    if (g_winIconBig) DestroyIcon(g_winIconBig);
    g_winIconSmall = NULL;
    g_winIconBig = NULL;
    g_shouldClose = 1;
    if (g_memDC) {
        DeleteDC(g_memDC);
        g_memDC = NULL;
    }
    if (g_memBM) {
        DeleteObject(g_memBM);
        g_memBM = NULL;
        g_oldBM = NULL;
    }
    for (i = 0; i < g_fontCount; i++) {
        DeleteObject(g_fonts[i]);
    }
    g_fontCount = 0;
    g_activeFont = NULL;
}

DEVLANG_API int32_t win_should_close(void) { return g_shouldClose ? 1 : 0; }
DEVLANG_API int32_t win_width(void) { return g_width; }
DEVLANG_API int32_t win_height(void) { return g_height; }
DEVLANG_API int32_t win_mouse_x(void) { return g_mouseX; }
DEVLANG_API int32_t win_mouse_y(void) { return g_mouseY; }
DEVLANG_API int32_t win_mouse_down(void) {
    /* the button-up message can be lost (release outside the window, window
       moved by a press action, OS move loop): fall back to the physical state */
    if (g_mouseDown && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
        g_mouseDown = 0;
    }
    return g_mouseDown ? 1 : 0;
}
DEVLANG_API int32_t win_key_pressed(int32_t vk) {
    return (GetAsyncKeyState((int)vk) & 0x8000) ? 1 : 0;
}

DEVLANG_API void win_pump(void) {
    MSG msg;
    g_frameEnter = 0;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            g_shouldClose = 1;
            return;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    Sleep(1);
}

DEVLANG_API int32_t win_frame_enter(void) {
    return g_frameEnter ? 1 : 0;
}

DEVLANG_API void win_begin_frame(void) {
    RECT full;
    HBRUSH bg;
    if (!g_memDC) ensure_backbuffer(g_width, g_height);
    full.left = 0;
    full.top = 0;
    full.right = g_width;
    full.bottom = g_height;
    bg = CreateSolidBrush(g_bg);
    FillRect(g_memDC, &full, bg);
    DeleteObject(bg);
}

DEVLANG_API void win_end_frame(void) {
    HDC windowDC;
    if (!g_memDC || !g_hwnd) return;
    windowDC = GetDC(g_hwnd);
    BitBlt(windowDC, 0, 0, g_width, g_height, g_memDC, 0, 0, SRCCOPY);
    ReleaseDC(g_hwnd, windowDC);
    ValidateRect(g_hwnd, NULL);
}

DEVLANG_API void win_fill_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t rgb) {
    RECT rect;
    HBRUSH brush = CreateSolidBrush(devlang_to_colorref(rgb));
    rect.left = x;
    rect.top = y;
    rect.right = x + w;
    rect.bottom = y + h;
    FillRect(g_memDC, &rect, brush);
    DeleteObject(brush);
}

DEVLANG_API void win_rect_outline(int32_t x, int32_t y, int32_t w, int32_t h, int32_t rgb) {
    RECT rect;
    HBRUSH brush = CreateSolidBrush(devlang_to_colorref(rgb));
    rect.left = x;
    rect.top = y;
    rect.right = x + w;
    rect.bottom = y + h;
    FrameRect(g_memDC, &rect, brush);
    DeleteObject(brush);
}

DEVLANG_API void win_text_sized(int32_t x, int32_t y, const char *text, int32_t rgb, int32_t size) {
    WCHAR *wide = NULL;
    int chars = utf8_to_utf16(text ? text : "", &wide);
    if (!g_memDC) return;
    select_font(size);
    SetTextColor(g_memDC, devlang_to_colorref(rgb));
    SetBkMode(g_memDC, TRANSPARENT);
    if (chars > 0) {
        TextOutW(g_memDC, x, y, wide, chars - 1);
    }
    if (wide) HeapFree(GetProcessHeap(), 0, wide);
}

DEVLANG_API int32_t win_text_width(const char *text, int32_t size) {
    WCHAR *wide = NULL;
    int chars = utf8_to_utf16(text ? text : "", &wide);
    SIZE metrics;
    int width = 0;
    if (chars <= 0) return 0;
    select_font(size);
    if (GetTextExtentPoint32W(g_memDC, wide, chars - 1, &metrics)) {
        width = metrics.cx;
    }
    HeapFree(GetProcessHeap(), 0, wide);
    return width;
}

DEVLANG_API void win_set_cursor(int32_t kind) {
    HCURSOR cursor = kind == 1 ? g_cursorText : g_cursorArrow;
    if (cursor) SetCursor(cursor);
}

DEVLANG_API void win_set_title(const char *title) {
    WCHAR *wide = NULL;
    int chars = utf8_to_utf16(title ? title : "", &wide);
    if (chars > 0 && g_hwnd) {
        SetWindowTextW(g_hwnd, wide);
    }
    if (wide) HeapFree(GetProcessHeap(), 0, wide);
}

DEVLANG_API void win_set_icon(const char *path) {
    if (g_hwnd) elit_apply_window_icon(g_hwnd, path);
}

DEVLANG_API void win_set_window_flags(int32_t flags) {
    g_winFlags = flags;
    if (g_hwnd) elit_apply_window_flags(g_hwnd, flags);
}

/* Custom-title-bar dragging uses the OS non-client drag loop (the same
   technique as Tauri/winit: ReleaseCapture + WM_NCLBUTTONDOWN/HTCAPTION). */
DEVLANG_API void win_start_drag(void) {
    if (!g_hwnd) return;
    ReleaseCapture();
    SendMessageW(g_hwnd, WM_NCLBUTTONDOWN, (WPARAM)HTCAPTION, 0);
    /* the OS move loop consumes the button-up message; clear the flag so the
       next click is seen as a fresh press */
    g_mouseDown = 0;
}

DEVLANG_API void win_minimize(void) {
    if (g_hwnd) ShowWindow(g_hwnd, SW_MINIMIZE);
}

DEVLANG_API void win_maximize(void) {
    if (g_hwnd) ShowWindow(g_hwnd, SW_MAXIMIZE);
}

DEVLANG_API void win_unmaximize(void) {
    if (g_hwnd) ShowWindow(g_hwnd, SW_RESTORE);
}

DEVLANG_API void win_set_position(int32_t x, int32_t y) {
    if (g_hwnd) SetWindowPos(g_hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

DEVLANG_API void win_set_size(int32_t w, int32_t h) {
    if (g_hwnd) SetWindowPos(g_hwnd, NULL, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

DEVLANG_API void win_set_always_on_top(int32_t on) {
    if (on) g_winFlags |= ELIT_WF_ALWAYS_ON_TOP;
    else g_winFlags &= ~ELIT_WF_ALWAYS_ON_TOP;
    if (g_hwnd) {
        SetWindowPos(g_hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}


DEVLANG_API void win_ellipse(int32_t x, int32_t y, int32_t w, int32_t h,
                             int32_t fill, int32_t stroke, int32_t strokeWidth) {
    HBRUSH brush = fill >= 0 ? CreateSolidBrush(devlang_to_colorref(fill)) : NULL;
    HPEN pen = stroke >= 0
        ? CreatePen(PS_SOLID, strokeWidth > 0 ? strokeWidth : 1, devlang_to_colorref(stroke))
        : (HPEN)GetStockObject(NULL_PEN);
    HGDIOBJ oldBrush = brush ? SelectObject(g_memDC, brush) : SelectObject(g_memDC, GetStockObject(NULL_BRUSH));
    HGDIOBJ oldPen = SelectObject(g_memDC, pen);
    Ellipse(g_memDC, x, y, x + w, y + h);
    SelectObject(g_memDC, oldPen);
    SelectObject(g_memDC, oldBrush);
    if (brush) DeleteObject(brush);
    if (stroke >= 0) DeleteObject(pen);
}

DEVLANG_API void win_round_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t rx,
                                int32_t fill, int32_t stroke, int32_t strokeWidth) {
    HBRUSH brush = fill >= 0 ? CreateSolidBrush(devlang_to_colorref(fill)) : NULL;
    HPEN pen = stroke >= 0
        ? CreatePen(PS_SOLID, strokeWidth > 0 ? strokeWidth : 1, devlang_to_colorref(stroke))
        : (HPEN)GetStockObject(NULL_PEN);
    HGDIOBJ oldBrush = brush ? SelectObject(g_memDC, brush) : SelectObject(g_memDC, GetStockObject(NULL_BRUSH));
    HGDIOBJ oldPen = SelectObject(g_memDC, pen);
    RoundRect(g_memDC, x, y, x + w, y + h, rx > 0 ? rx * 2 : 1, rx > 0 ? rx * 2 : 1);
    SelectObject(g_memDC, oldPen);
    SelectObject(g_memDC, oldBrush);
    if (brush) DeleteObject(brush);
    if (stroke >= 0) DeleteObject(pen);
}


DEVLANG_API void win_line(int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                          int32_t rgb, int32_t strokeWidth) {
    HPEN pen = CreatePen(PS_SOLID, strokeWidth > 0 ? strokeWidth : 1, devlang_to_colorref(rgb));
    HGDIOBJ oldPen = SelectObject(g_memDC, pen);
    MoveToEx(g_memDC, x1, y1, NULL);
    LineTo(g_memDC, x2, y2);
    SelectObject(g_memDC, oldPen);
    DeleteObject(pen);
}


/* ---- focused text-edit buffer (C-owned) ---- */

DEVLANG_API void win_edit_begin(const char *text) {
    if (!text) text = "";
    strncpy(g_edit, text, ELIT_EDIT_CAPACITY - 1); /* hEdit buffer is NUL-guarded below */
    g_edit[ELIT_EDIT_CAPACITY - 1] = 0;
    g_editLen = (int)strlen(g_edit);
    g_editActive = 1;
}

DEVLANG_API void win_edit_end(void) {
    g_editActive = 0;
}

DEVLANG_API const char *win_edit_text(void) {
    return g_edit;
}

DEVLANG_API int32_t win_edit_enter(void) {
    return g_frameEnter ? 1 : 0;
}

/* Frame counter for tests */
static int32_t g_frameNumber = 0;
DEVLANG_API void win_frame_number(int32_t value) { g_frameNumber = value; }

/* ---- WebView2 hosting (hybrid webview shell) ----
 *
 * Pure C: the WebView2 COM interfaces are driven through partial vtable
 * structs whose member order matches the official WebView2.h declaration
 * order (verified against Microsoft.Web.WebView2 with compiler offsetof).
 * The loader DLL is resolved at runtime — walking up from this shim's own
 * location (auto-prepared shims live under .dev-cache/native/) — and the
 * loader can be forced with webview_set_loader.
 *
 * Threading: all WebView2/window work runs on a dedicated UI thread spun
 * up by webview_create. The DevLang main thread only queues tasks (navigate,
 * load html, scripts, resize, titles) that the UI thread executes inside
 * its own STA, and polls state through the same lock-guarded fields. This
 * keeps every COM touch inside one apartment and keeps window creation off
 * the runtime's main thread.
 *
 * Shell exports:
 *   webview_create(title, w, h, url) / webview_destroy()
 *   webview_ready / webview_should_close / webview_pump
 *   webview_navigate(url) / webview_load_html(html) / webview_init_script(js)
 *   webview_resize(w, h) / webview_set_title(title)
 *   webview_eval(js) / webview_post(json) / webview_pop_message()
 *   webview_set_loader(path)
 */

typedef struct Wv2Vtbl {
    void *unknown_query;
    void *unknown_addref;
    void *unknown_release;
    void *get_settings;
    void *get_source;
    HRESULT (__stdcall *Navigate)(void *, const wchar_t *);
    HRESULT (__stdcall *NavigateToString)(void *, const wchar_t *);
    void *nav_start_add; void *nav_start_rem;
    void *content_add; void *content_rem;
    void *src_add; void *src_rem;
    void *hist_add; void *hist_rem;
    void *nav_done_add; void *nav_done_rem;
    void *frame_start_add; void *frame_start_rem;
    void *frame_done_add; void *frame_done_rem;
    void *dialog_add; void *dialog_rem;
    void *perm_add; void *perm_rem;
    void *proc_fail_add; void *proc_fail_rem;
    HRESULT (__stdcall *AddScriptToExecuteOnDocumentCreated)(void *, const wchar_t *, void *);
    void *script_rem;
    HRESULT (__stdcall *ExecuteScript)(void *, const wchar_t *, void *);
    void *capture_preview;
    HRESULT (__stdcall *Reload)(void *);
    HRESULT (__stdcall *PostWebMessageAsJson)(void *, const wchar_t *);
    HRESULT (__stdcall *PostWebMessageAsString)(void *, const wchar_t *);
    HRESULT (__stdcall *add_WebMessageReceived)(void *, void *, void *);
    void *web_message_rem;
} Wv2Vtbl;

typedef struct Wv2EnvVtbl {
    void *unknown_query;
    void *unknown_addref;
    void *unknown_release;
    HRESULT (__stdcall *CreateCoreWebView2Controller)(void *, HWND, void *);
    void *filler[28];
} Wv2EnvVtbl;

typedef struct Wv2CtrlVtbl {
    void *unknown_query;
    void *unknown_addref;
    void *unknown_release;
    void *get_is_visible;
    HRESULT (__stdcall *put_IsVisible)(void *, int32_t);
    void *get_bounds;
    HRESULT (__stdcall *put_Bounds)(void *, RECT);
    void *zoom_get; void *zoom_put;
    void *zoom_add; void *zoom_rem;
    void *set_bounds_zoom;
    void *move_focus;
    void *move_focus_add; void *move_focus_rem;
    void *got_focus_add; void *got_focus_rem;
    void *lost_focus_add; void *lost_focus_rem;
    void *accel_add; void *accel_rem;
    void *get_parent; void *put_parent;
    void *notify_position;
    HRESULT (__stdcall *Close)(void *);
    HRESULT (__stdcall *get_CoreWebView2)(void *, void **);
} Wv2CtrlVtbl;

typedef struct Wv2ArgsVtbl {
    void *unknown_query;
    void *unknown_addref;
    void *unknown_release;
    void *get_source;
    HRESULT (__stdcall *get_WebMessageAsJson)(void *, wchar_t **);
} Wv2ArgsVtbl;

/* completed-handler vtable: [3] = Invoke */
typedef struct Wv2HandlerVtbl {
    void *unknown_query;
    void *unknown_addref;
    void *unknown_release;
    HRESULT (__stdcall *Invoke)(void *, HRESULT, void *);
} Wv2HandlerVtbl;

typedef struct WvHandler { Wv2HandlerVtbl *lpVtbl; } WvHandler;

typedef HRESULT (__stdcall *CreateEnvWithOptionsFn)(const wchar_t *, const wchar_t *, void *, void *);

/* The webview shell owns its window/state separately from the win_* renderer. */
static HWND g_wvHwnd = NULL;
static volatile LONG g_wvWidth = 0;
static volatile LONG g_wvHeight = 0;
static volatile LONG g_wvReady = 0;
static volatile LONG g_wvShouldClose = 0;
static void *g_wv2 = NULL;
static void *g_wv2Ctrl = NULL;
static volatile LONG g_wvBoundsDirty = 0;
static volatile LONG g_wvWindowFlags = ELIT_WF_DEFAULT;
static wchar_t *g_wvPendingUrl = NULL;
static wchar_t *g_wvPendingHtml = NULL;
static wchar_t *g_wvInitScript = NULL;
static char g_wvLoaderPath[MAX_PATH] = "";
static HMODULE g_wvLoaderModule = NULL;
static char g_wvMessages[64][4096];
static int g_wvMsgHead = 0;
static int g_wvMsgCount = 0;
static CRITICAL_SECTION g_wvMsgLock;
static int g_wvMsgLockInit = 0;

static const IID ELIT_IID_IUNKNOWN = { 0x00000000, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const IID ELIT_IID_WV2ENV_HANDLER = { 0x4e8a3389, 0xc9d8, 0x4bd2, { 0xb6, 0xb5, 0x12, 0x4f, 0xee, 0x6c, 0xc1, 0x4d } };
static const IID ELIT_IID_WV2CTRL_HANDLER = { 0x6c4819f3, 0xc9b7, 0x4260, { 0x81, 0x27, 0xc9, 0xf5, 0xbd, 0xe7, 0xf6, 0x8c } };
static const IID ELIT_IID_WV2WEBMSG_HANDLER = { 0x57213f19, 0x00e6, 0x49fa, { 0x8e, 0x07, 0x89, 0x8e, 0xa0, 0x1e, 0xcb, 0xd2 } };

/* Forward declarations: the env handler starts the controller request and the
   ctrl handler registers the web-message handler. */
static WvHandler g_wvCtrlHandler;
static WvHandler g_wvMsgHandler;

static int iid_equal(const IID *a, const IID *b) {
    const BYTE *pa = (const BYTE *)a;
    const BYTE *pb = (const BYTE *)b;
    int i;
    for (i = 0; i < 16; i++) {
        if (pa[i] != pb[i]) return 0;
    }
    return 1;
}

static void shell_msg_lock(void) {
    if (!g_wvMsgLockInit) {
        InitializeCriticalSection(&g_wvMsgLock);
        g_wvMsgLockInit = 1;
    }
    EnterCriticalSection(&g_wvMsgLock);
}

static void shell_msg_unlock(void) {
    LeaveCriticalSection(&g_wvMsgLock);
}

static void shell_store_message(const char *utf8) {
    int slot;
    shell_msg_lock();
    if (g_wvMsgCount < 64) {
        slot = (g_wvMsgHead + g_wvMsgCount) % 64;
        strncpy(g_wvMessages[slot], utf8, 4095); /* NUL-guarded below */
        g_wvMessages[slot][4095] = 0;
        g_wvMsgCount += 1;
    }
    shell_msg_unlock();
}

/* Process-lifetime singleton handlers: addref/release are no-ops. QueryInterface
   accepts IUnknown and the specific completed/event handler IIDs the WebView2
   runtime asks for. */
/* Back IMarshal with the system free-threaded marshaler: raw hand-rolled
   objects cannot be marshalled across apartments, and the WebView2 runtime
   marshals handlers/options before use. */
static const IID ELIT_IID_IMARSHAL = { 0x00000003, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static void *g_wvHandlerFTM = NULL;

static HRESULT shell_handler_ftm(void) {
    if (!g_wvHandlerFTM) {
        HRESULT hr = CoCreateFreeThreadedMarshaler(NULL, (IUnknown **)&g_wvHandlerFTM);
        if (FAILED(hr)) return hr;
    }
    return S_OK;
}

static HRESULT __stdcall shell_handler_query(WvHandler *self, const IID *riid, void **out) {
    void **vt;
    HRESULT (__stdcall *qi)(void *, const IID *, void **);
    if (!out) return E_POINTER;
    if (iid_equal(riid, &ELIT_IID_IUNKNOWN) ||
        iid_equal(riid, &ELIT_IID_WV2ENV_HANDLER) ||
        iid_equal(riid, &ELIT_IID_WV2CTRL_HANDLER) ||
        iid_equal(riid, &ELIT_IID_WV2WEBMSG_HANDLER)) {
        *out = self;
        return S_OK;
    }
    if (iid_equal(riid, &ELIT_IID_IMARSHAL) && shell_handler_ftm() == S_OK && g_wvHandlerFTM) {
        vt = *(void ***)g_wvHandlerFTM;
        qi = (HRESULT (__stdcall *)(void *, const IID *, void **))vt[0];
        return qi(g_wvHandlerFTM, riid, out);
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG __stdcall shell_handler_addref(WvHandler *self) { (void)self; return 1; }
static ULONG __stdcall shell_handler_release(WvHandler *self) { (void)self; return 1; }

/* completed-handler for AddScriptToExecuteOnDocumentCreated: WebView2
   dereferences this when the script registers - a NULL handler here
   crashes the browser process silently (the white-screen root cause). */
static HRESULT __stdcall shell_scriptdone_invoke(WvHandler *self, HRESULT result, void *script_id) {
    (void)self; (void)result; (void)script_id;
    return S_OK;
}
static Wv2HandlerVtbl scriptdone_vtbl = {
    (void *)&shell_handler_query, (void *)&shell_handler_addref, (void *)&shell_handler_release,
    (void *)&shell_scriptdone_invoke
};
static WvHandler scriptdone_h = { (Wv2HandlerVtbl *)&scriptdone_vtbl };

static HRESULT __stdcall shell_env_handler_invoke(WvHandler *self, HRESULT result, void *environment) {
    Wv2EnvVtbl *vt;
    (void)self;
    if (FAILED(result) || !environment) {
        g_wvShouldClose = 1;
        return S_OK;
    }
    vt = *(Wv2EnvVtbl **)environment;
    vt->CreateCoreWebView2Controller(environment, g_wvHwnd, (void *)&g_wvCtrlHandler);
    return S_OK;
}

static HRESULT __stdcall shell_ctrl_handler_invoke(WvHandler *self, HRESULT result, void *controller) {
    Wv2CtrlVtbl *vt;
    RECT bounds;
    void *webview = NULL;
    Wv2Vtbl *wv;
    (void)self;
    if (FAILED(result) || !controller) {
        g_wvShouldClose = 1;
        return S_OK;
    }
    g_wv2Ctrl = controller;
    vt = *(Wv2CtrlVtbl **)controller;
    /* keep the controller alive past this callback: WebView2 releases its own
       reference once the completed handler returns, and later WM_SIZE /
       resize bounds updates would otherwise call through a freed vtable */
    ((ULONG (__stdcall *)(void *))vt->unknown_addref)(controller);
    bounds.left = 0;
    bounds.top = 0;
    bounds.right = g_wvWidth;
    bounds.bottom = g_wvHeight;
    vt->put_Bounds(controller, bounds);
    g_wvBoundsDirty = 0;
    vt->put_IsVisible(controller, 1);
    if (vt->get_CoreWebView2(controller, &webview) == S_OK && webview) {
        g_wv2 = webview;
        wv = *(Wv2Vtbl **)webview;
        if (g_wvInitScript) {
            wv->AddScriptToExecuteOnDocumentCreated(webview, g_wvInitScript, (WvHandler *)&scriptdone_h);
        }
        wv->add_WebMessageReceived(webview, (void *)&g_wvMsgHandler, NULL);
        if (g_wvPendingHtml) {
            wv->NavigateToString(webview, g_wvPendingHtml);
            HeapFree(GetProcessHeap(), 0, g_wvPendingHtml);
            g_wvPendingHtml = NULL;
        } else if (g_wvPendingUrl) {
            wv->Navigate(webview, g_wvPendingUrl);
            HeapFree(GetProcessHeap(), 0, g_wvPendingUrl);
            g_wvPendingUrl = NULL;
        }
        g_wvReady = 1;
    }
    return S_OK;
}

static HRESULT __stdcall shell_webmsg_invoke(WvHandler *self, void *sender, void *args) {
    Wv2ArgsVtbl *vt;
    wchar_t *raw = NULL;
    (void)self;
    (void)sender;
    vt = *(Wv2ArgsVtbl **)args;
    if (vt->get_WebMessageAsJson(args, &raw) == S_OK && raw) {
        int len = WideCharToMultiByte(CP_UTF8, 0, raw, -1, NULL, 0, NULL, NULL);
        if (len > 0) {
            char *utf8 = (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)len);
            if (utf8) {
                WideCharToMultiByte(CP_UTF8, 0, raw, -1, utf8, len, NULL, NULL);
                shell_store_message(utf8);
                HeapFree(GetProcessHeap(), 0, utf8);
            }
        }
        CoTaskMemFree(raw);
    }
    return S_OK;
}

/* handler vtables (static singletons) */
static Wv2HandlerVtbl g_wvEnvHandlerVtbl = {
    (void *)&shell_handler_query, (void *)&shell_handler_addref, (void *)&shell_handler_release,
    (void *)&shell_env_handler_invoke
};
static Wv2HandlerVtbl g_wvCtrlHandlerVtbl = {
    (void *)&shell_handler_query, (void *)&shell_handler_addref, (void *)&shell_handler_release,
    (void *)&shell_ctrl_handler_invoke
};
static Wv2HandlerVtbl g_wvMsgHandlerVtbl = {
    (void *)&shell_handler_query, (void *)&shell_handler_addref, (void *)&shell_handler_release,
    (void *)&shell_webmsg_invoke
};
static WvHandler g_wvEnvHandler = { (Wv2HandlerVtbl *)&g_wvEnvHandlerVtbl };
static WvHandler g_wvCtrlHandler = { (Wv2HandlerVtbl *)&g_wvCtrlHandlerVtbl };
static WvHandler g_wvMsgHandler = { (Wv2HandlerVtbl *)&g_wvMsgHandlerVtbl };

/* ICoreWebView2EnvironmentOptions: [3..10] are the full base interface. */
typedef struct Wv2OptionsVtbl {
    void *unknown_query;
    void *unknown_addref;
    void *unknown_release;
    HRESULT (__stdcall *get_AdditionalBrowserArguments)(void *, wchar_t **);
    HRESULT (__stdcall *put_AdditionalBrowserArguments)(void *, const wchar_t *);
    HRESULT (__stdcall *get_Language)(void *, wchar_t **);
    HRESULT (__stdcall *put_Language)(void *, const wchar_t *);
    HRESULT (__stdcall *get_TargetCompatibleBrowserVersion)(void *, wchar_t **);
    HRESULT (__stdcall *put_TargetCompatibleBrowserVersion)(void *, const wchar_t *);
    HRESULT (__stdcall *get_AllowSingleSignOnUsingOSPrimaryAccount)(void *, int32_t *);
    HRESULT (__stdcall *put_AllowSingleSignOnUsingOSPrimaryAccount)(void *, int32_t);
} Wv2OptionsVtbl;

typedef struct WvOptions { Wv2OptionsVtbl *lpVtbl; } WvOptions;

/* Chromium flags the WebView2 browser process starts with. Kept empty by
   default; --no-sandbox helps on some Windows-on-ARM VMs where the Chromium
   sandbox cannot spawn. */
static const char *WV2_BROWSER_ARGS = "";

/* Browser executable folder override; empty = installed WebView2 runtime. */
static const wchar_t *WV2_BROWSER_FOLDER = L"";

static const IID ELIT_IID_WV2OPTIONS = { 0x2fde08a8, 0x1e9a, 0x4766, { 0x8c, 0x05, 0x95, 0xa9, 0xce, 0xb9, 0xd1, 0xc5 } };

/* The options object travels across apartments inside the WebView2 loader,
   which needs a proxy — a raw hand-rolled object cannot be marshalled, so
   back IMarshal with the system free-threaded marshaler. */
static void *g_wvOptionsFTM = NULL;

static HRESULT shell_options_ftm(void) {
    if (!g_wvOptionsFTM) {
        HRESULT hr = CoCreateFreeThreadedMarshaler(NULL, (IUnknown **)&g_wvOptionsFTM);
        if (FAILED(hr)) return hr;
    }
    return S_OK;
}

/* Allocate a wide string with the COM allocator for the runtime to free. */
static wchar_t *shell_co_string(const wchar_t *text) {
    SIZE_T bytes = (lstrlenW(text) + 1) * sizeof(WCHAR);
    wchar_t *copy = (wchar_t *)CoTaskMemAlloc(bytes);
    if (copy) {
        memcpy(copy, text, bytes);
    }
    return copy;
}

static HRESULT __stdcall shell_options_query(WvOptions *self, const IID *riid, void **out) {
    void **vt;
    HRESULT (__stdcall *qi)(void *, const IID *, void **);
    if (!out) return E_POINTER;
    if (iid_equal(riid, &ELIT_IID_IUNKNOWN) || iid_equal(riid, &ELIT_IID_WV2OPTIONS)) {
        *out = self;
        return S_OK;
    }
    if (iid_equal(riid, &ELIT_IID_IMARSHAL) && shell_options_ftm() == S_OK && g_wvOptionsFTM) {
        vt = *(void ***)g_wvOptionsFTM;
        qi = (HRESULT (__stdcall *)(void *, const IID *, void **))vt[0];
        return qi(g_wvOptionsFTM, riid, out);
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG __stdcall shell_options_addref(WvOptions *self) { (void)self; return 1; }
static ULONG __stdcall shell_options_release(WvOptions *self) { (void)self; return 1; }

static HRESULT __stdcall shell_options_get_args(WvOptions *self, wchar_t **value) {
    int count;
    wchar_t *wide;
    (void)self;
    if (!value) return E_POINTER;
    *value = NULL;
    if (!WV2_BROWSER_ARGS[0]) {
        return S_OK;
    }
    count = MultiByteToWideChar(CP_UTF8, 0, WV2_BROWSER_ARGS, -1, NULL, 0);
    wide = (wchar_t *)CoTaskMemAlloc((SIZE_T)count * sizeof(WCHAR));
    if (!wide) return E_OUTOFMEMORY;
    MultiByteToWideChar(CP_UTF8, 0, WV2_BROWSER_ARGS, -1, wide, count);
    *value = wide;
    return S_OK;
}

static HRESULT __stdcall shell_options_put_args(WvOptions *self, const wchar_t *value) {
    (void)self;
    (void)value;
    return S_OK; /* accepted; arguments stay fixed for this process */
}

static HRESULT __stdcall shell_options_get_language(WvOptions *self, wchar_t **value) {
    (void)self;
    if (!value) return E_POINTER;
    *value = shell_co_string(L"");
    return *value ? S_OK : E_OUTOFMEMORY;
}

static HRESULT __stdcall shell_options_put_language(WvOptions *self, const wchar_t *value) {
    (void)self;
    (void)value;
    return S_OK;
}

typedef HRESULT (__stdcall *GetAvailableVersionFn)(const wchar_t *, wchar_t **);

static HRESULT __stdcall shell_options_get_target_version(WvOptions *self, wchar_t **value) {
    static wchar_t *cached = NULL;
    (void)self;
    if (!value) return E_POINTER;
    if (!cached && g_wvLoaderModule) {
        GetAvailableVersionFn getVersion = (GetAvailableVersionFn)(void (*)(void))GetProcAddress(
            g_wvLoaderModule, "GetAvailableCoreWebView2BrowserVersionString");
        wchar_t *installed = NULL;
        if (getVersion && getVersion(NULL, &installed) == S_OK && installed) {
            cached = shell_co_string(installed);
            CoTaskMemFree(installed);
        }
    }
    if (cached) {
        *value = shell_co_string(cached);
        return *value ? S_OK : E_OUTOFMEMORY;
    }
    *value = shell_co_string(L"");
    return *value ? S_OK : E_OUTOFMEMORY;
}

static HRESULT __stdcall shell_options_put_target_version(WvOptions *self, const wchar_t *value) {
    (void)self;
    (void)value;
    return S_OK;
}

static HRESULT __stdcall shell_options_get_sso(WvOptions *self, int32_t *value) {
    (void)self;
    if (!value) return E_POINTER;
    *value = 0;
    return S_OK;
}

static HRESULT __stdcall shell_options_put_sso(WvOptions *self, int32_t value) {
    (void)self;
    (void)value;
    return S_OK;
}

static Wv2OptionsVtbl g_wvOptionsVtbl = {
    (void *)&shell_options_query, (void *)&shell_options_addref, (void *)&shell_options_release,
    (void *)&shell_options_get_args, (void *)&shell_options_put_args,
    (void *)&shell_options_get_language, (void *)&shell_options_put_language,
    (void *)&shell_options_get_target_version, (void *)&shell_options_put_target_version,
    (void *)&shell_options_get_sso, (void *)&shell_options_put_sso
};
static WvOptions g_wvOptions = { (Wv2OptionsVtbl *)&g_wvOptionsVtbl };

/* put_Bounds must not run inside WM_SIZE: WebView2's synchronous bounds
   update re-enters the window procedure while MoveWindow is still sending
   messages, which terminated the host process. WM_SIZE only records the new
   size; the UI worker applies it after pumping messages. */
static void shell_sync_controller_bounds(void) {
    Wv2CtrlVtbl *vt;
    RECT bounds;
    if (!g_wvBoundsDirty || !g_wv2Ctrl) return;
    g_wvBoundsDirty = 0;
    vt = *(Wv2CtrlVtbl **)g_wv2Ctrl;
    bounds.left = 0;
    bounds.top = 0;
    bounds.right = g_wvWidth;
    bounds.bottom = g_wvHeight;
    vt->put_Bounds(g_wv2Ctrl, bounds);
}

static LRESULT CALLBACK shell_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CLOSE:
            /* the worker closes the WebView2 controller before destroying the
               window (destroying the parent first crashes WebView2 teardown) */
            g_wvShouldClose = 1;
            return 0;
        case WM_DESTROY:
            g_wvShouldClose = 1;
            PostQuitMessage(0);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                g_wvWidth = LOWORD(lp);
                g_wvHeight = HIWORD(lp);
                g_wvBoundsDirty = 1;
            }
            return 0;
        case WM_GETMINMAXINFO: {
            LRESULT result = DefWindowProcW(hwnd, msg, wp, lp);
            if (!(g_wvWindowFlags & ELIT_WF_DECORATIONS)) {
                elit_fill_max_info(hwnd, (MINMAXINFO *)lp);
            }
            return result;
        }
        case WM_NCCALCSIZE:
            if (wp && !(g_wvWindowFlags & ELIT_WF_DECORATIONS)) {
                return 0; /* frameless: client area covers the whole window */
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_NCHITTEST: {
            if (!(g_wvWindowFlags & ELIT_WF_DECORATIONS) && (g_wvWindowFlags & ELIT_WF_RESIZABLE)) {
                LRESULT hit = elit_frameless_hit_test(hwnd, lp);
                if (hit != HTCLIENT) return hit;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static HMODULE shell_try_loader_dir(const wchar_t *dir) {
    static const wchar_t *formats[] = {
        L"%s\\WebView2Loader.dll",
        L"%s\\webview2\\build\\native\\arm64\\WebView2Loader.dll",
        L"%s\\webview2\\build\\native\\x64\\WebView2Loader.dll",
        NULL
    };
    int c;
    for (c = 0; formats[c]; c++) {
        wchar_t path[MAX_PATH * 2];
        HMODULE loaded;
        wsprintfW(path, formats[c], dir);
        loaded = LoadLibraryW(path);
        if (loaded) return loaded;
    }
    return NULL;
}

static HMODULE shell_load_webview2_loader(void) {
    HMODULE self = NULL;
    /* explicit override from webview_set_loader */
    if (g_wvLoaderPath[0]) {
        WCHAR *wide = NULL;
        HMODULE loaded = NULL;
        if (utf8_to_utf16(g_wvLoaderPath, &wide) > 0) {
            loaded = LoadLibraryW(wide);
            HeapFree(GetProcessHeap(), 0, wide);
        }
        if (loaded) return loaded;
    }
    /* locate this shim DLL and walk up from its directory: the auto-prepared
       shim lives under <sources>/.dev-cache/native/, packaged copies sit beside
       the app — both keep the WebView2 SDK layout within a few parent levels */
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)&shell_load_webview2_loader, &self)) {
        WCHAR selfPath[MAX_PATH];
        if (GetModuleFileNameW(self, selfPath, MAX_PATH) > 0) {
            DWORD i;
            int depth = 0;
            for (i = lstrlenW(selfPath); i > 0 && depth < 8; i--) {
                if (selfPath[i - 1] == L'\\' || selfPath[i - 1] == L'/') {
                    HMODULE loaded;
                    selfPath[i - 1] = 0;
                    loaded = shell_try_loader_dir(selfPath);
                    if (loaded) return loaded;
                    depth += 1;
                }
            }
        }
    }
    return LoadLibraryW(L"WebView2Loader.dll");
}

DEVLANG_API void webview_set_loader(const char *path) {
    if (path && path[0]) {
        strncpy(g_wvLoaderPath, path, MAX_PATH - 1); /* NUL-guarded below */
        g_wvLoaderPath[MAX_PATH - 1] = 0;
    }
}

/* ---- dedicated UI thread ----
 *
 * The window, the environment and every COM call live on one worker thread
 * with its own STA and message pump. The DevLang main thread communicates
 * through the lock-guarded fields above and a small task queue below.
 */

#define WV_TASK_NAVIGATE 1
#define WV_TASK_LOAD_HTML 2
#define WV_TASK_EVAL 3
#define WV_TASK_POST 4
#define WV_TASK_INIT_SCRIPT 5
#define WV_TASK_SET_TITLE 6
#define WV_TASK_SET_ICON 7
#define WV_TASK_RESIZE 8
#define WV_TASK_SET_FLAGS 9
#define WV_TASK_DRAG 10
#define WV_TASK_MINIMIZE 11
#define WV_TASK_MAXIMIZE 12
#define WV_TASK_UNMAXIMIZE 13
#define WV_TASK_SET_POSITION 14
#define WV_TASK_SET_SIZE 15
#define WV_TASK_SET_TOPMOST 16
#define WV_TASK_RESIZE_EDGE 17

typedef struct WvTask {
    struct WvTask *next;
    int kind;
    char *arg;
    int32_t width;
    int32_t height;
} WvTask;

static WvTask *g_wvTaskHead = NULL;
static WvTask *g_wvTaskTail = NULL;
static CRITICAL_SECTION g_wvTaskLock;
static int g_wvTaskLockInit = 0;
static HANDLE g_wvThread = NULL;
static volatile LONG g_wvCloseRequested = 0;

static void shell_task_lock(void) {
    if (!g_wvTaskLockInit) {
        InitializeCriticalSection(&g_wvTaskLock);
        g_wvTaskLockInit = 1;
    }
    EnterCriticalSection(&g_wvTaskLock);
}

static void shell_task_unlock(void) {
    LeaveCriticalSection(&g_wvTaskLock);
}

static char *shell_dup_utf8(const char *text) {
    size_t len = strlen(text ? text : "") + 1;
    char *copy = (char *)HeapAlloc(GetProcessHeap(), 0, len);
    if (copy) {
        memcpy(copy, text ? text : "", len);
    }
    return copy;
}

static void shell_push_task(int kind, const char *arg, int32_t width, int32_t height) {
    WvTask *task = (WvTask *)HeapAlloc(GetProcessHeap(), 0, sizeof(WvTask));
    if (!task) return;
    task->next = NULL;
    task->kind = kind;
    task->arg = arg ? shell_dup_utf8(arg) : NULL;
    task->width = width;
    task->height = height;
    shell_task_lock();
    if (g_wvTaskTail) {
        g_wvTaskTail->next = task;
    } else {
        g_wvTaskHead = task;
    }
    g_wvTaskTail = task;
    shell_task_unlock();
    if (g_wvHwnd) {
        PostMessageW(g_wvHwnd, WM_APP + 1, 0, 0);
    }
}

static WvTask *shell_pop_task(void) {
    WvTask *task = NULL;
    shell_task_lock();
    if (g_wvTaskHead) {
        task = g_wvTaskHead;
        g_wvTaskHead = task->next;
        if (!g_wvTaskHead) g_wvTaskTail = NULL;
    }
    shell_task_unlock();
    return task;
}

static void shell_free_task(WvTask *task) {
    if (task->arg) HeapFree(GetProcessHeap(), 0, task->arg);
    HeapFree(GetProcessHeap(), 0, task);
}

static void shell_run_task(WvTask *task) {
    Wv2Vtbl *wv;
    WCHAR *wide = NULL;
    if (task->kind == WV_TASK_SET_ICON) {
        /* needs only the window handle, so it applies before the controller
           finishes establishing */
        HWND target = g_wvHwnd;
        if (target && task->arg) elit_apply_window_icon(target, task->arg);
        shell_free_task(task);
        return;
    }
    if (task->kind == WV_TASK_RESIZE) {
        /* window operations run on the UI thread; the controller bounds sync
           happens after MoveWindow returns, never inside its WM_SIZE */
        HWND target = g_wvHwnd;
        if (target) {
            MoveWindow(target, 0, 0, task->width, task->height, TRUE);
            shell_sync_controller_bounds();
        }
        shell_free_task(task);
        return;
    }
    if (task->kind == WV_TASK_SET_FLAGS) {
        HWND target = g_wvHwnd;
        g_wvWindowFlags = task->width;
        if (target) elit_apply_window_flags(target, task->width);
        shell_free_task(task);
        return;
    }
    if (task->kind == WV_TASK_DRAG) {
        HWND target = g_wvHwnd;
        if (target) {
            ReleaseCapture();
            SendMessageW(target, WM_NCLBUTTONDOWN, (WPARAM)HTCAPTION, 0);
        }
        shell_free_task(task);
        return;
    }
    if (task->kind == WV_TASK_MINIMIZE) {
        HWND target = g_wvHwnd;
        if (target) ShowWindow(target, SW_MINIMIZE);
        shell_free_task(task);
        return;
    }
    if (task->kind == WV_TASK_MAXIMIZE) {
        HWND target = g_wvHwnd;
        if (target) ShowWindow(target, SW_MAXIMIZE);
        shell_free_task(task);
        return;
    }
    if (task->kind == WV_TASK_UNMAXIMIZE) {
        HWND target = g_wvHwnd;
        if (target) ShowWindow(target, SW_RESTORE);
        shell_free_task(task);
        return;
    }
    if (task->kind == WV_TASK_SET_POSITION) {
        HWND target = g_wvHwnd;
        if (target) SetWindowPos(target, NULL, task->width, task->height, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        shell_free_task(task);
        return;
    }
    if (task->kind == WV_TASK_SET_SIZE) {
        HWND target = g_wvHwnd;
        if (target) SetWindowPos(target, NULL, 0, 0, task->width, task->height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        shell_free_task(task);
        return;
    }
    if (task->kind == WV_TASK_SET_TOPMOST) {
        int on = task->width != 0;
        HWND target = g_wvHwnd;
        if (on) g_wvWindowFlags |= ELIT_WF_ALWAYS_ON_TOP;
        else g_wvWindowFlags &= ~ELIT_WF_ALWAYS_ON_TOP;
        if (target) SetWindowPos(target, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        shell_free_task(task);
        return;
    }
    if (task->kind == WV_TASK_RESIZE_EDGE) {
        HWND target = g_wvHwnd;
        if (target) elit_start_resize(target, task->width);
        shell_free_task(task);
        return;
    }
    if (!g_wv2) {
        shell_free_task(task);
        return;
    }
    wv = *(Wv2Vtbl **)g_wv2;
    switch (task->kind) {
        case WV_TASK_NAVIGATE:
            if (utf8_to_utf16(task->arg, &wide) > 0) {
                wv->Navigate(g_wv2, wide);
                HeapFree(GetProcessHeap(), 0, wide);
            }
            break;
        case WV_TASK_LOAD_HTML:
            if (utf8_to_utf16(task->arg, &wide) > 0) {
                wv->NavigateToString(g_wv2, wide);
                HeapFree(GetProcessHeap(), 0, wide);
            }
            break;
        case WV_TASK_EVAL:
            if (utf8_to_utf16(task->arg, &wide) > 0) {
                wv->ExecuteScript(g_wv2, wide, NULL);
                HeapFree(GetProcessHeap(), 0, wide);
            }
            break;
        case WV_TASK_POST:
            if (utf8_to_utf16(task->arg, &wide) > 0) {
                wv->PostWebMessageAsJson(g_wv2, wide);
                HeapFree(GetProcessHeap(), 0, wide);
            }
            break;
        case WV_TASK_INIT_SCRIPT:
            if (utf8_to_utf16(task->arg, &wide) > 0) {
                if (g_wvInitScript) HeapFree(GetProcessHeap(), 0, g_wvInitScript);
                g_wvInitScript = wide;
                wv->AddScriptToExecuteOnDocumentCreated(g_wv2, g_wvInitScript, (WvHandler *)&scriptdone_h);
            }
            break;
        case WV_TASK_SET_TITLE: {
            HWND target = g_wvHwnd;
            if (utf8_to_utf16(task->arg, &wide) > 0) {
                SetWindowTextW(target, wide);
                HeapFree(GetProcessHeap(), 0, wide);
            }
            break;
        }
        default:
            break;
    }
    shell_free_task(task);
}

static void shell_drain_tasks(void) {
    WvTask *task;
    while ((task = shell_pop_task()) != NULL) {
        shell_run_task(task);
    }
}

struct WvThreadParams {
    char *title;
    int32_t width;
    int32_t height;
};

static DWORD WINAPI shell_webview_thread(void *param) {
    struct WvThreadParams *params = (struct WvThreadParams *)param;
    WNDCLASSEXW wc;
    RECT rect;
    WCHAR *titleW = NULL;
    int titleChars;
    HRESULT hrInit;
    HMODULE loader;
    MSG msg;

    hrInit = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hrInit) && hrInit != RPC_E_CHANGED_MODE) {
        g_wvShouldClose = 1;
        return 0;
    }

    {
        typedef BOOL (WINAPI *SetCtxFn)(void *);
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        SetCtxFn setCtx = user32 ? (SetCtxFn)(void (*)(void))GetProcAddress(user32, "SetProcessDpiAwarenessContext") : NULL;
        if (setCtx) setCtx((void *)-4); /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */
    }

    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = shell_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"ElitDesktopShell";
    if (!RegisterClassExW(&wc)) {
        g_wvShouldClose = 1;
        return 0;
    }

    rect.left = 0;
    rect.top = 0;
    rect.right = params->width;
    rect.bottom = params->height;
    AdjustWindowRect(&rect, elit_window_style_bits(g_wvWindowFlags), FALSE);

    titleChars = utf8_to_utf16(params->title ? params->title : "", &titleW);
    if (titleChars <= 0) {
        g_wvShouldClose = 1;
        return 0;
    }

    /* WS_VISIBLE at creation: ShowWindow from any host thread inside the
       DevLang runtime process silently terminated the worker thread. */
    g_wvHwnd = CreateWindowExW(0, wc.lpszClassName, titleW,
        elit_window_style_bits(g_wvWindowFlags) | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
        rect.right - rect.left, rect.bottom - rect.top,
        NULL, NULL, wc.hInstance, NULL);
    HeapFree(GetProcessHeap(), 0, titleW);
    if (!g_wvHwnd) {
        g_wvShouldClose = 1;
        return 0;
    }

    g_wvWidth = params->width;
    g_wvHeight = params->height;

    loader = shell_load_webview2_loader();
    g_wvLoaderModule = loader;
    {
        CreateEnvWithOptionsFn createEnv = loader
            ? (CreateEnvWithOptionsFn)(void (*)(void))GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions")
            : NULL;
        typedef HRESULT (__stdcall *CreateEnvSimpleFn)(void *);
        CreateEnvSimpleFn createSimple = loader ? (CreateEnvSimpleFn)(void (*)(void))GetProcAddress(loader, "CreateCoreWebView2Environment") : NULL;
        if (createSimple) {
            /* Prefer the simple environment API — the entry point the
               proven-working Rust webview2-com hosts use. */
            createSimple((void *)&g_wvEnvHandler);
        } else if (createEnv) {
            createEnv(WV2_BROWSER_FOLDER[0] ? WV2_BROWSER_FOLDER : NULL, NULL, (void *)&g_wvOptions, (void *)&g_wvEnvHandler);
        } else {
            g_wvShouldClose = 1;
        }
    }

    /* Pump until the environment/controller settle. */
    {
        DWORD start = GetTickCount();
        while (!g_wvReady && !g_wvShouldClose && GetTickCount() - start < 15000) {
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) { g_wvShouldClose = 1; break; }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            shell_drain_tasks();
            shell_sync_controller_bounds();
            Sleep(1);
        }
    }

    while (!g_wvShouldClose) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { g_wvShouldClose = 1; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (g_wvShouldClose) break;
        shell_drain_tasks();
        shell_sync_controller_bounds();
        Sleep(8);
    }

    if (g_wv2Ctrl) {
        Wv2CtrlVtbl *vt = *(Wv2CtrlVtbl **)g_wv2Ctrl;
        vt->Close(g_wv2Ctrl);
        ((ULONG (__stdcall *)(void *))vt->unknown_release)(g_wv2Ctrl);
        g_wv2Ctrl = NULL;
    }
    if (g_wvHwnd) {
        DestroyWindow(g_wvHwnd);
        g_wvHwnd = NULL;
    }
    if (g_winIconSmall && g_winIconSmall != g_winIconBig) DestroyIcon(g_winIconSmall);
    if (g_winIconBig) DestroyIcon(g_winIconBig);
    g_winIconSmall = NULL;
    g_winIconBig = NULL;
    CoUninitialize();
    return 0;
}

DEVLANG_API int32_t webview_create(const char *title, int32_t w, int32_t h, const char *url) {
    static int started = 0;

    if (g_wvHwnd && g_wvThread) {
        /* repeated createWindow: the shell owns one window — apply the title */
        if (title && title[0]) {
            shell_push_task(WV_TASK_SET_TITLE, title, 0, 0);
        }
        return 1;
    }
    if (started) {
        return 1; /* thread already winding up or down */
    }
    started = 1;

    {
        struct WvThreadParams params;
        char *titleCopy = shell_dup_utf8(title);
        params.title = titleCopy;
        params.width = w;
        params.height = h;
        if (url && url[0]) {
            WCHAR *urlW = NULL;
            if (utf8_to_utf16(url, &urlW) > 0) {
                g_wvPendingUrl = urlW;
            }
        }
        g_wvThread = CreateThread(NULL, 0, shell_webview_thread, &params, 0, NULL);
        if (!g_wvThread) {
            if (titleCopy) HeapFree(GetProcessHeap(), 0, titleCopy);
            g_wvShouldClose = 1;
            return 0;
        }

        /* Wait until the controller settles. params stays alive on this
           frame until the worker consumed it. */
        {
            DWORD start = GetTickCount();
            while (!g_wvReady && !g_wvShouldClose && GetTickCount() - start < 15000) {
                Sleep(5);
            }
        }
        if (titleCopy) HeapFree(GetProcessHeap(), 0, titleCopy);
    }
    return 1;
}

DEVLANG_API int32_t webview_ready(void) { return g_wvReady ? 1 : 0; }
DEVLANG_API int32_t webview_should_close(void) {
    static int last = -1;
    int v = g_wvShouldClose ? 1 : 0;
    if (v != last) {
        last = v;
    }
    return v;
}
DEVLANG_API int32_t webview_width(void) { return g_wvWidth; }
DEVLANG_API int32_t webview_height(void) { return g_wvHeight; }

DEVLANG_API void webview_pump(void) {
    /* The UI thread pumps its own messages; the DevLang thread only polls. */
    Sleep(8);
}

DEVLANG_API void webview_navigate(const char *url) {
    shell_push_task(WV_TASK_NAVIGATE, url, 0, 0);
}

DEVLANG_API void webview_load_html(const char *html) {
    shell_push_task(WV_TASK_LOAD_HTML, html, 0, 0);
}

DEVLANG_API void webview_init_script(const char *script) {
    shell_push_task(WV_TASK_INIT_SCRIPT, script, 0, 0);
}

DEVLANG_API void webview_resize(int32_t w, int32_t h) {
    g_wvWidth = w;
    g_wvHeight = h;
    shell_push_task(WV_TASK_RESIZE, NULL, w, h);
}

DEVLANG_API void webview_set_title(const char *title) {
    shell_push_task(WV_TASK_SET_TITLE, title, 0, 0);
}

DEVLANG_API void webview_set_icon(const char *path) {
    shell_push_task(WV_TASK_SET_ICON, path, 0, 0);
}

DEVLANG_API void webview_set_window_flags(int32_t flags) {
    shell_push_task(WV_TASK_SET_FLAGS, NULL, flags, 0);
}

DEVLANG_API void webview_start_drag(void) {
    shell_push_task(WV_TASK_DRAG, NULL, 0, 0);
}

DEVLANG_API void webview_start_resize(int32_t edge) {
    shell_push_task(WV_TASK_RESIZE_EDGE, NULL, edge, 0);
}

DEVLANG_API void webview_minimize(void) {
    shell_push_task(WV_TASK_MINIMIZE, NULL, 0, 0);
}

DEVLANG_API void webview_maximize(void) {
    shell_push_task(WV_TASK_MAXIMIZE, NULL, 0, 0);
}

DEVLANG_API void webview_unmaximize(void) {
    shell_push_task(WV_TASK_UNMAXIMIZE, NULL, 0, 0);
}

DEVLANG_API void webview_set_position(int32_t x, int32_t y) {
    shell_push_task(WV_TASK_SET_POSITION, NULL, x, y);
}

DEVLANG_API void webview_set_size(int32_t w, int32_t h) {
    shell_push_task(WV_TASK_SET_SIZE, NULL, w, h);
}

DEVLANG_API void webview_set_always_on_top(int32_t on) {
    shell_push_task(WV_TASK_SET_TOPMOST, NULL, on, 0);
}

DEVLANG_API void webview_eval(const char *js) {
    shell_push_task(WV_TASK_EVAL, js, 0, 0);
}

DEVLANG_API void webview_post(const char *json) {
    shell_push_task(WV_TASK_POST, json, 0, 0);
}

DEVLANG_API const char *webview_pop_message(void) {
    static char out[4096];
    out[0] = 0;
    shell_msg_lock();
    if (g_wvMsgCount > 0) {
        strncpy(out, g_wvMessages[g_wvMsgHead], 4095); /* NUL-guarded below */
        out[4095] = 0;
        g_wvMsgHead = (g_wvMsgHead + 1) % 64;
        g_wvMsgCount -= 1;
    }
    shell_msg_unlock();
    return out;
}

DEVLANG_API void webview_destroy(void) {
    g_wvShouldClose = 1;
    {
        HWND target = g_wvHwnd;
        if (target) {
            PostMessageW(target, WM_CLOSE, 0, 0);
        }
    }
    /* Wait for the UI worker to close the controller and destroy the window
       before the runtime tears the process down. */
    if (g_wvThread) {
        WaitForSingleObject(g_wvThread, 3000);
        CloseHandle(g_wvThread);
        g_wvThread = NULL;
    }
}
#elif defined(__APPLE__)

/* ---- AppKit + WKWebView backend ----
 *
 * Everything is driven through the Objective-C runtime C API
 * (objc_msgSend with per-signature casts), so this file stays plain C.
 * devc passes -undefined dynamic_lookup on macOS, which defers all the
 * framework symbols (NSApp/WKWebView/CoreText) to load time — no
 * -framework flags needed. Requires Xcode Command Line Tools to compile.
 */

#include <objc/runtime.h>
#include <objc/message.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct { double x, y; } CGPoint;
typedef struct { double width, height; } CGSize;
typedef struct { CGPoint origin; CGSize size; } CGRect;
typedef struct { long location, length; } CFRange;
CFRange CFRangeMake(long location, long length);

#define ELIT_APP_STYLE 15UL /* titled|closable|miniaturizable|resizable */
#define ELIT_BACKING 2UL    /* NSBackingStoreBuffered */

static int32_t g_macWindowFlags = ELIT_WF_DEFAULT;
static unsigned long elit_mac_style_mask(int32_t flags);
static void elit_mac_poll_drag(void);
static void elit_mac_poll_resize(void);

static SEL sel(const char *name) { return sel_registerName(name); }

/* per-signature objc_msgSend casts */
static id (*msg0)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
static id (*msg1)(id, SEL, id) = (id (*)(id, SEL, id))objc_msgSend;
static CGPoint (*msgpt)(id, SEL) = (CGPoint (*)(id, SEL))objc_msgSend;
static CGRect (*msgrect)(id, SEL) = (CGRect (*)(id, SEL))objc_msgSend;
static id (*msgrect_id)(id, SEL, CGRect, id) = (id (*)(id, SEL, CGRect, id))objc_msgSend;
static void (*msgv1)(id, SEL, id) = (void (*)(id, SEL, id))objc_msgSend;
static void (*msgv_cg)(id, SEL, id, CGPoint) = (void (*)(id, SEL, id, CGPoint))objc_msgSend;
static void (*msgv_d)(id, SEL, double) = (void (*)(id, SEL, double))objc_msgSend;
static void (*msgv_ii)(id, SEL, int, int) = (void (*)(id, SEL, int, int))objc_msgSend;
static id (*msg_rect)(id, SEL, CGRect, unsigned long, long, long) =
    (id (*)(id, SEL, CGRect, unsigned long, long, long))objc_msgSend;

static void (*msgv_ul)(id, SEL, unsigned long) = (void (*)(id, SEL, unsigned long))objc_msgSend;
static void (*msgv_l)(id, SEL, long) = (void (*)(id, SEL, long))objc_msgSend;
static long (*msgl0)(id, SEL) = (long (*)(id, SEL))objc_msgSend;
static signed char (*msgb0)(id, SEL) = (signed char (*)(id, SEL))objc_msgSend;
static void (*msgv_pt)(id, SEL, CGPoint) = (void (*)(id, SEL, CGPoint))objc_msgSend;
static void (*msgv_sz)(id, SEL, CGSize) = (void (*)(id, SEL, CGSize))objc_msgSend;
static void (*msgv_rect_b)(id, SEL, CGRect, unsigned char) = (void (*)(id, SEL, CGRect, unsigned char))objc_msgSend;

static void (*msgv_2o)(id, SEL, id, id) = (void (*)(id, SEL, id, id))objc_msgSend;
static void (*msgv_1o)(id, SEL, id) = (void (*)(id, SEL, id))objc_msgSend;
static void (*msg_2o)(id, SEL, id, id) = (void (*)(id, SEL, id, id))objc_msgSend;

static CGRect cg_make(double x, double y, double w, double h) {
    CGRect r;
    r.origin.x = x; r.origin.y = y;
    r.size.width = w; r.size.height = h;
    return r;
}

static id nsstring(const char *utf8) {
    id cls = objc_getClass("NSString");
    id str = msg1((id)cls, sel("stringWithUTF8String:"), (id)utf8);
    return str;
}

/* ---- state ---- */
static id g_app = NULL;
static id g_hwnd = NULL;        /* renderer NSWindow */
static id g_content = NULL;     /* window contentView */
static id g_imgView = NULL;     /* NSImageView showing frames */
static void *g_bmpCtx = NULL;   /* CGBitmapContextRef backbuffer */
static unsigned char *g_bmp = NULL;
static int g_width = 0;
static int g_height = 0;
static int g_mouseX = 0;
static int g_mouseY = 0;
static int g_mouseDown = 0;
static int g_shouldClose = 0;
static int g_frameEnter = 0;
static int g_editActive = 0;
static char g_edit[ELIT_EDIT_CAPACITY];
static int g_editLen = 0;
static int g_keysDown[256];
static double g_bgR = 16 / 255.0, g_bgG = 20 / 255.0, g_bgB = 28 / 255.0;

/* webview state */
static id g_wvWindow = NULL;
static id g_wvView = NULL;
static id g_wvConfig = NULL;
static int g_wvReady = 0;
static int g_wvShouldClose = 0;
static int g_wvPendingInit = 0;
static id g_wvUcm = NULL;
static char g_wvMessages[64][4096];
static int g_wvMsgHead = 0;
static int g_wvMsgCount = 0;
static char g_wvCompatScript[] =
    "window.ipc = { postMessage: function(s){ window.webkit.messageHandlers.elit.postMessage(String(s)); } };";

static void shell_store_message(const char *utf8) {
    if (g_wvMsgCount < 64) {
        int slot = (g_wvMsgHead + g_wvMsgCount) % 64;
        strncpy(g_wvMessages[slot], utf8, 4095); /* NUL-guarded below */
        g_wvMessages[slot][4095] = 0;
        g_wvMsgCount += 1;
    }
}

/* CoreText / CoreFoundation symbols resolve lazily (dynamic_lookup). */
typedef const void *CFTypeRef;
typedef const void *CFStringRef;
typedef struct { const void *_ctors; } *CFAttributedStringRef;
typedef const void *CTFontRef;
typedef const void *CTLineRef;
CFAttributedStringRef CFAttributedStringCreateMutable(void *alloc, long max_len);
void CFAttributedStringReplaceString(CFAttributedStringRef str, CFRange range, const void *replacement);
long CFStringGetLength(const void *str);
void CFAttributedStringSetAttribute(CFAttributedStringRef str, CFRange range, const void *name, const void *value);
CTLineRef CTLineCreateWithAttributedString(const void *attr_str);
void CTLineDraw(CTLineRef line, void *context);
CTFontRef CTFontCreateWithName(const void *name, double size, void *matrix);
void CGContextSetTextMatrix(void *ctx, const void *transform_identity_is_null_ok);
void CGContextSetTextPosition(void *ctx, double x, double y);
void CGContextSetRGBFillColor(void *ctx, double r, double g, double b, double a);
id CFStringCreateWithCString2(void *alloc, const char *bytes, unsigned long encoding) {
    /* implemented via NSString above; placeholder kept unused */
    (void)alloc; (void)bytes; (void)encoding;
    return NULL;
}
#define kCFStringEncodingUTF8 0x08000100UL

/* The WKScriptMessageHandler callback:
   - (void)userContentController:(id)uc didReceiveScriptMessage:(id)msg */
static void elit_msg_handler_imp(id self, SEL _cmd, id controller, id message) {
    (void)self; (void)controller;
    id body = msg0(message, sel("body"));
    id desc = msg0(body, sel("description"));
    const char *raw = (const char *)msg0(desc, sel("UTF8String"));
    if (raw) shell_store_message(raw);
}

static id elit_event_handler_imp(id self, SEL _cmd, id event) {
    (void)self; (void)_cmd;
    /* NSEvent types: keyDown=10, keyUp=11, mouseMoved=5, leftMouseDown=1, leftMouseUp=2 */
    long type = (long)(long)msg0(event, sel("type"));
    CGPoint loc = msgpt(event, sel("locationInWindow"));
    /* location is in window coords (bottom-left origin) — convert to top-left later */
    if (type == 5 || type == 1 || type == 2) {
        id window = msg0(event, sel("window"));
        if (window) {
            id contentView = msg0(window, sel("contentView"));
            CGRect fr = msgrect(contentView, sel("frame"));
            g_mouseX = (int)loc.x;
            g_mouseY = (int)(fr.size.height - loc.y);
        }
        if (type == 1) g_mouseDown = 1;
        if (type == 2) g_mouseDown = 0;
    } else if (type == 10 || type == 11) {
        int pressed = (type == 10);
        id chars = msg0(event, sel("characters"));
        const char *utf8 = (const char *)msg0(chars, sel("UTF8String"));
        unsigned long keycodes = (unsigned long)(unsigned long)msg0(event, sel("keyCode"));
        (void)keycodes;
        if (utf8 && utf8[0]) {
            unsigned char c = (unsigned char)utf8[0];
            int vk = 0;
            if (c == 27) vk = 27;
            else if (c == 13) { vk = 13; if (pressed && g_editActive) g_frameEnter = 1; }
            else if (c == 127) vk = 8;
            else if (c == 9) vk = 9;
            else if (c == 32) vk = 32;
            else if (c >= 'a' && c <= 'z') vk = c - 'a' + 'A';
            else if (c >= 'A' && c <= 'Z') vk = c;
            else if (c >= '0' && c <= '9') vk = c;
            if (vk > 0 && vk < 256) g_keysDown[vk] = pressed;
            if (pressed && g_editActive && c >= 32 && c != 127 && g_editLen + 1 < ELIT_EDIT_CAPACITY) {
                g_edit[g_editLen++] = c;
                g_edit[g_editLen] = 0;
            }
            if (pressed && g_editActive && c == 127 && g_editLen > 0) {
                g_editLen -= 1;
                g_edit[g_editLen] = 0;
            }
        }
    }
    return NULL; /* pass the event through */
}

/* the runtime-built handler class (created lazily) */
static Class g_wvHandlerClass = NULL;
static Class g_eventHandlerClass = NULL;

static void elit_ensure_classes(void) {
    if (!g_wvHandlerClass) {
        g_wvHandlerClass = objc_allocateClassPair((Class)objc_getClass("NSObject"), "ElitWvMessageHandler", 0);
        class_addMethod(g_wvHandlerClass, sel("userContentController:didReceiveScriptMessage:"),
                        (IMP)elit_msg_handler_imp, "v@:@@");
        objc_registerClassPair(g_wvHandlerClass);
    }
    if (!g_eventHandlerClass) {
        g_eventHandlerClass = objc_allocateClassPair((Class)objc_getClass("NSObject"), "ElitWvEventHandler", 0);
        class_addMethod(g_eventHandlerClass, sel("handleEvent:"),
                        (IMP)elit_event_handler_imp, "@@:@");
        objc_registerClassPair(g_eventHandlerClass);
    }
}



DEVLANG_API int32_t win_create(const char *title, int32_t w, int32_t h) {
    elit_ensure_classes();
    if (g_hwnd) return 1;

    g_app = msg0((id)objc_getClass("NSApplication"), sel("sharedApplication"));
    /* NSApplicationActivationPolicyRegular = 0 */
    msgv1(g_app, sel("setActivationPolicy:"), (id)0);

    g_hwnd = msg_rect((id)objc_getClass("NSWindow"),
        sel("initWithContentRect:styleMask:backing:defer:"),
        cg_make(0, 0, w, h), elit_mac_style_mask(g_macWindowFlags), ELIT_BACKING, 0);
    msgv1(g_hwnd, sel("setTitle:"), (id)nsstring(title ? title : ""));
    g_content = msg0(g_hwnd, sel("contentView"));

    /* frame image view fills the content view */
    {
        id frame = msg0(g_content, sel("frame"));
        CGRect *fr = (CGRect *)&frame;
        g_imgView = msg_rect((id)objc_getClass("NSImageView"),
            sel("initWithFrame:"), *fr, 0, 0, 0);
        {
            id *viewPtr = &g_imgView;
            (void)viewPtr;
        }
        /* auto-resize with the window */
        msgv1(g_imgView, sel("setAutoresizingMask:"), (id)(long)18UL); /* width|height */
        msgv_1o(g_content, sel("addSubview:"), g_imgView);
    }

    /* event monitors (mouse + keys) */
    {
        id handlerCls = (id)g_eventHandlerClass;
        id handler = msg0(handlerCls, sel("new"));
        /* NSEventTypeMask: keyDown 1<<10, keyUp 1<<11, mouseMoved 1<<5, leftMouseDown 1<<1, leftMouseUp 1<<2 */
        unsigned long mask = (1UL << 10) | (1UL << 11) | (1UL << 5) | (1UL << 1) | (1UL << 2);
        id evtCls = (id)objc_getClass("NSEvent");
        id maskNum = msg0(evtCls, sel("withMaskHelper:")) ? NULL : NULL;
        (void)maskNum;
        /* addLocalMonitorForEventsMatchingMask:handler: takes the mask as an
           NSUInteger argument */
        id (*addLocal)(id, SEL, unsigned long, id) =
            (id (*)(id, SEL, unsigned long, id))objc_msgSend;
        addLocal(evtCls, sel("addLocalMonitorForEventsMatchingMask:handler:"), mask, handler);
    }

    msgv1(g_hwnd, sel("setTitle:"), (id)nsstring(title ? title : ""));
    {
        void (*makeKeyAndOrderFront)(id, SEL) = (void (*)(id, SEL))objc_msgSend;
        makeKeyAndOrderFront(g_hwnd, sel("makeKeyAndOrderFront:"));
    }
    g_width = w;
    g_height = h;
    return 1;
}

DEVLANG_API void win_destroy(void) {
    if (g_hwnd) {
        msgv1(g_hwnd, sel("close"), NULL);
        g_hwnd = NULL;
    }
    g_shouldClose = 1;
    if (g_bmpCtx) {
        /* CFRelease-like: the CGContext is released via the runtime */
        void (*cfrel)(const void *) = (void (*)(const void *))objc_msgSend;
        (void)cfrel;
        g_bmpCtx = NULL;
    }
    if (g_bmp) {
        free(g_bmp);
        g_bmp = NULL;
    }
}

DEVLANG_API int32_t win_should_close(void) { return g_shouldClose ? 1 : 0; }
DEVLANG_API int32_t win_width(void) { return g_width; }
DEVLANG_API int32_t win_height(void) { return g_height; }
DEVLANG_API int32_t win_mouse_x(void) { return g_mouseX; }
DEVLANG_API int32_t win_mouse_y(void) { return g_mouseY; }
DEVLANG_API int32_t win_mouse_down(void) { return g_mouseDown ? 1 : 0; }
DEVLANG_API int32_t win_key_pressed(int32_t vk) {
    if (vk > 0 && vk < 256) return g_keysDown[vk] ? 1 : 0;
    return 0;
}

DEVLANG_API void win_pump(void) {
    g_frameEnter = 0;
    elit_mac_poll_drag();
    elit_mac_poll_resize();
    /* run the current run loop mode briefly so AppKit events flow */
    {
        id runLoop = msg0((id)objc_getClass("NSRunLoop"), sel("currentRunLoop"));
        id dateCls = (id)objc_getClass("NSDate");
        id distant = msg0(dateCls, sel("distantPast"));
        /* runMode:beforeDate: */
        void (*runMode)(id, SEL, id, id) = (void (*)(id, SEL, id, id))objc_msgSend;
        runMode(runLoop, sel("runMode:beforeDate:"), (id)nsstring("kCFRunLoopDefaultMode"), distant);
    }
}

DEVLANG_API int32_t win_frame_enter(void) { return g_frameEnter ? 1 : 0; }

/* backbuffer helpers */
static void elit_backbuffer(int32_t w, int32_t h) {
    if (g_bmpCtx && g_width == w && g_height == h) return;
    g_bmpCtx = NULL;
    if (g_bmp) {
        free(g_bmp);
        g_bmp = NULL;
    }
    if (w <= 0 || h <= 0) return;
    g_bmp = (unsigned char *)malloc((size_t)w * h * 4);
    g_width = w;
    g_height = h;
    /* BGRA, 8bpc, premultiplied */
    {
        void *ctx = NULL;
        /* CGBitmapContextCreate via runtime-free CoreGraphics C symbol */
        extern void *CGBitmapContextCreate(void *data, unsigned long width, unsigned long height,
                                           unsigned long bitsPerComponent, unsigned long bytesPerRow,
                                           void *colorSpace, unsigned long bitmapInfo);
        extern void *CGColorSpaceCreateDeviceRGB(void);
        extern void CFRelease(const void *cf);
        void *cs = CGColorSpaceCreateDeviceRGB();
        ctx = CGBitmapContextCreate(g_bmp, (unsigned long)w, (unsigned long)h, 8,
                                    (unsigned long)w * 4, cs,
                                    4UL /* kCGImageAlphaPremultipliedFirst | byte order 32 little */);
        CFRelease(cs);
        g_bmpCtx = ctx;
    }
    /* fill with the default background */
    {
        void (*fill)(void *, CGRect) = (void (*)(void *, CGRect))objc_msgSend;
        (void)fill;
    }
    {
        unsigned long i;
        unsigned long total = (unsigned long)w * h;
        for (i = 0; i < total; i++) {
            /* BGRA premultiplied-first layout: B G R A on little endian when
               kCGImageAlphaPremultipliedFirst with byteOrder32Little */
            g_bmp[i * 4 + 0] = (unsigned char)(g_bgB * 255);
            g_bmp[i * 4 + 1] = (unsigned char)(g_bgG * 255);
            g_bmp[i * 4 + 2] = (unsigned char)(g_bgR * 255);
            g_bmp[i * 4 + 3] = 255;
        }
    }
}

/* CoreGraphics C entry points resolve lazily like the rest */
extern void *CGBitmapContextCreate(void *data, unsigned long width, unsigned long height,
                                   unsigned long bitsPerComponent, unsigned long bytesPerRow,
                                   void *colorSpace, unsigned long bitmapInfo);
extern void *CGColorSpaceCreateDeviceRGB(void);
extern void CFRelease(const void *cf);
extern void CGContextSetRGBFillColor(void *ctx, double r, double g, double b, double a);
extern void CGContextSetRGBStrokeColor(void *ctx, double r, double g, double b, double a);
extern void CGContextFillRect(void *ctx, CGRect rect);
extern void CGContextStrokeRectWithWidth(void *ctx, CGRect rect, double width);
extern void CGContextSetLineWidth(void *ctx, double width);
extern void CGContextBeginPath(void *ctx);
extern void CGContextMoveToPoint(void *ctx, double x, double y);
extern void CGContextAddLineToPoint(void *ctx, double x, double y);
extern void CGContextAddEllipseInRect(void *ctx, CGRect rect);
extern void CGContextAddArc(void *ctx, double x, double y, double radius, double start, double end, int clockwise);
extern void CGContextClosePath(void *ctx);
extern void CGContextDrawPath(void *ctx, long mode);
extern void CGContextSaveGState(void *ctx);
extern void CGContextRestoreGState(void *ctx);
extern void CGContextTranslateCTM(void *ctx, double x, double y);
extern void CGContextScaleCTM(void *ctx, double sx, double sy);
extern void *CGBitmapContextCreateImage(void *ctx);
extern void CGContextSetTextPosition(void *ctx, double x, double y);

DEVLANG_API void win_begin_frame(void) {
    elit_backbuffer(g_width, g_height);
}

DEVLANG_API void win_end_frame(void) {
    if (!g_bmpCtx || !g_imgView) return;
    {
        void *image = CGBitmapContextCreateImage(g_bmpCtx);
        id nsImage = msg_rect((id)objc_getClass("NSImage"),
            sel("initWithCGImage:size:"), (id)image, cg_make(0, 0, g_width, g_height), 0, 0);
        msgv1(g_imgView, sel("setImage:"), nsImage);
        /* NSImage copied by setImage — release ours */
        void (*release)(id, SEL) = (void (*)(id, SEL))objc_msgSend;
        release(nsImage, sel("release"));
    }
}

static void devlang_to_rgb(int32_t rgb, double *r, double *g, double *b) {
    *r = ((rgb >> 16) & 0xFF) / 255.0;
    *g = ((rgb >> 8) & 0xFF) / 255.0;
    *b = (rgb & 0xFF) / 255.0;
}

DEVLANG_API void win_fill_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t rgb) {
    elit_backbuffer(g_width, g_height);
    if (!g_bmpCtx) return;
    {
        double r, g, b;
        devlang_to_rgb(rgb, &r, &g, &b);
        CGContextSetRGBFillColor(g_bmpCtx, r, g, b, 1.0);
        /* top-left origin: flip */
        CGContextFillRect(g_bmpCtx, cg_make(x, g_height - y - h, w, h));
    }
}

DEVLANG_API void win_rect_outline(int32_t x, int32_t y, int32_t w, int32_t h, int32_t rgb) {
    elit_backbuffer(g_width, g_height);
    if (!g_bmpCtx) return;
    {
        double r, g, b;
        devlang_to_rgb(rgb, &r, &g, &b);
        CGContextSetRGBStrokeColor(g_bmpCtx, r, g, b, 1.0);
        CGContextSetLineWidth(g_bmpCtx, 1);
        CGContextStrokeRectWithWidth(g_bmpCtx, cg_make(x, g_height - y - h, w, h), 1);
    }
}

DEVLANG_API void win_text_sized(int32_t x, int32_t y, const char *text, int32_t rgb, int32_t size) {
    elit_backbuffer(g_width, g_height);
    if (!g_bmpCtx) return;
    {
        double r, g, b;
        CFStringRef cfs;
        CFAttributedStringRef as;
        CFRange whole;
        CTFontRef font;
        CTLineRef line;
        devlang_to_rgb(rgb, &r, &g, &b);
        if (!text) text = "";
        cfs = (CFStringRef)nsstring(text);
        /* NSString is toll-free bridged to CFString */
        as = CFAttributedStringCreateMutable(NULL, 0);
        whole.location = 0;
        whole.length = (long)CFStringGetLength((const void *)cfs);
        CFAttributedStringReplaceString(as, CFRangeMake(0, 0), (const void *)cfs);
        font = CTFontCreateWithName((const void *)nsstring("Helvetica-Bold"), size > 0 ? size : 16, NULL);
        /* kCTFontAttributeName via a lazily bound extern */
        {
            extern const void *kCTFontAttributeName;
            CFAttributedStringSetAttribute(as, whole, &kCTFontAttributeName, (const void *)font);
        }
        line = CTLineCreateWithAttributedString((const void *)as);
        CGContextSetRGBFillColor(g_bmpCtx, r, g, b, 1.0);
        CGContextSetTextPosition(g_bmpCtx, (double)x, (double)(g_height - y - size));
        CTLineDraw(line, g_bmpCtx);
    }
}

DEVLANG_API int32_t win_text_width(const char *text, int32_t size) {
    int32_t w = 0;
    if (!text) text = "";
    {
        CFStringRef cfs = (CFStringRef)nsstring(text);
        CFAttributedStringRef as = CFAttributedStringCreateMutable(NULL, 0);
        CFRange whole;
        CTFontRef font = CTFontCreateWithName((const void *)nsstring("Helvetica-Bold"), size > 0 ? size : 16, NULL);
        CTLineRef line;
        double bounds = 0;
        whole.location = 0;
        whole.length = (long)CFStringGetLength((const void *)cfs);
        CFAttributedStringReplaceString(as, CFRangeMake(0, 0), (const void *)cfs);
        {
            extern const void *kCTFontAttributeName;
            CFAttributedStringSetAttribute(as, whole, &kCTFontAttributeName, (const void *)font);
        }
        line = CTLineCreateWithAttributedString((const void *)as);
        bounds = msgd_ill(0, 0, 0, NULL); /* placeholder no-op */
        (void)bounds;
        {
            extern double CTLineGetTypographicBounds(CTLineRef line, double *ascent, double *descent, double *leading);
            double ascent = 0, descent = 0, leading = 0;
            bounds = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
        }
        w = (int32_t)(bounds < 0 ? 0 : bounds);
    }
    return w;
}

DEVLANG_API void win_set_cursor(int32_t kind) {
    /* cursor tracking handled by AppKit defaults; edit-mode cursor is a
       visual nicety only */
    (void)kind;
}

/* AppKit has no per-window icon; the application icon (Dock) is the window
   icon equivalent. NSImage reads PNG/JPEG/TIFF (the CLI/wag-shim converts
   SVG and ICO to PNG first). */
static void elit_apply_app_icon(const char *path) {
    id image, app;
    if (!path || !path[0]) return;
    image = msg1((id)objc_getClass("NSImage"), sel("imageWithContentsOfFile:"), (id)nsstring(path));
    if (!image) return;
    app = msg0((id)objc_getClass("NSApplication"), sel("sharedApplication"));
    if (app) msgv1(app, sel("setApplicationIconImage:"), image);
}

/* ---- window chrome options (custom title bar support) ---- */
static id g_dragWindow = NULL;
static CGPoint g_dragStartMouse;
static CGPoint g_dragStartOrigin;
static id g_resizeWindow = NULL;
static int g_resizeEdge = -1;
static CGPoint g_resizeStartMouse;
static CGRect g_resizeStartFrame;

/* NSWindowStyleMask bits: titled=1, closable=2, miniaturizable=4, resizable=8 */
static unsigned long elit_mac_style_mask(int32_t flags) {
    unsigned long mask = 0;
    if (flags & ELIT_WF_DECORATIONS) {
        mask |= 1UL;
        if (flags & ELIT_WF_CLOSABLE) mask |= 2UL;
        if (flags & ELIT_WF_MINIMIZABLE) mask |= 4UL;
        if (flags & ELIT_WF_RESIZABLE) mask |= 8UL;
    } else if (flags & ELIT_WF_RESIZABLE) {
        mask |= 8UL; /* borderless but resizable */
    }
    return mask;
}

static void elit_apply_mac_window_flags(id window, int32_t flags) {
    if (!window) return;
    g_macWindowFlags = flags;
    msgv_ul(window, sel("setStyleMask:"), elit_mac_style_mask(flags));
    /* NSFloatingWindowLevel = 3, NSNormalWindowLevel = 0 */
    msgv_l(window, sel("setLevel:"), (flags & ELIT_WF_ALWAYS_ON_TOP) ? 3L : 0L);
}

/* Custom-title-bar dragging: remember the pointer and window origin, then
   follow the pointer from the pump loop while the primary button is down. */
static void elit_mac_start_drag(id window) {
    if (!window) return;
    g_dragWindow = window;
    g_dragStartMouse = msgpt((id)objc_getClass("NSEvent"), sel("mouseLocation"));
    g_dragStartOrigin = msgrect(window, sel("frame")).origin;
}

static void elit_mac_poll_drag(void) {
    CGPoint mouse, origin;
    if (!g_dragWindow) return;
    if ((msgl0((id)objc_getClass("NSEvent"), sel("pressedMouseButtons")) & 1L) == 0) {
        g_dragWindow = NULL;
        return;
    }
    mouse = msgpt((id)objc_getClass("NSEvent"), sel("mouseLocation"));
    origin.x = g_dragStartOrigin.x + (mouse.x - g_dragStartMouse.x);
    origin.y = g_dragStartOrigin.y + (mouse.y - g_dragStartMouse.y);
    msgv_pt(g_dragWindow, sel("setFrameOrigin:"), origin);
}

/* Borderless resize dragging: edge numbering matches webview_start_resize
   (0 left, 1 right, 2 top, 3 bottom, 4..7 corners); the pump follows the
   pointer and adjusts the frame while the primary button is down. */
static void elit_mac_start_resize(id window, int edge) {
    if (!window || edge < 0 || edge > 7) return;
    g_resizeWindow = window;
    g_resizeEdge = edge;
    g_resizeStartMouse = msgpt((id)objc_getClass("NSEvent"), sel("mouseLocation"));
    g_resizeStartFrame = msgrect(window, sel("frame"));
}

static void elit_mac_poll_resize(void) {
    CGPoint mouse;
    CGRect frame;
    double dx, dy;
    if (!g_resizeWindow) return;
    if ((msgl0((id)objc_getClass("NSEvent"), sel("pressedMouseButtons")) & 1L) == 0) {
        g_resizeWindow = NULL;
        return;
    }
    mouse = msgpt((id)objc_getClass("NSEvent"), sel("mouseLocation"));
    frame = g_resizeStartFrame;
    dx = mouse.x - g_resizeStartMouse.x;
    dy = mouse.y - g_resizeStartMouse.y;
    if (g_resizeEdge == 0 || g_resizeEdge == 4 || g_resizeEdge == 6) {
        frame.origin.x += dx;
        frame.size.width -= dx;
    }
    if (g_resizeEdge == 1 || g_resizeEdge == 5 || g_resizeEdge == 7) frame.size.width += dx;
    /* AppKit screen coordinates have a bottom-left origin: top edge is +y */
    if (g_resizeEdge == 2 || g_resizeEdge == 4 || g_resizeEdge == 5) frame.size.height += dy;
    if (g_resizeEdge == 3 || g_resizeEdge == 6 || g_resizeEdge == 7) {
        frame.origin.y += dy;
        frame.size.height -= dy;
    }
    if (frame.size.width < 1) frame.size.width = 1;
    if (frame.size.height < 1) frame.size.height = 1;
    msgv_rect_b(g_resizeWindow, sel("setFrame:display:"), frame, 1);
}

static void elit_mac_set_position(id window, int32_t x, int32_t y) {
    CGRect frame, screen;
    if (!window) return;
    frame = msgrect(window, sel("frame"));
    screen = msgrect(msg0((id)objc_getClass("NSScreen"), sel("mainScreen")), sel("frame"));
    frame.origin.x = x;
    frame.origin.y = screen.size.height - y - frame.size.height;
    msgv_pt(window, sel("setFrameOrigin:"), frame.origin);
}

static void elit_mac_set_size(id window, int32_t w, int32_t h) {
    CGSize size;
    if (!window) return;
    size.width = w;
    size.height = h;
    msgv_sz(window, sel("setContentSize:"), size);
}

DEVLANG_API void win_set_window_flags(int32_t flags) {
    elit_apply_mac_window_flags(g_hwnd, flags);
}

DEVLANG_API void win_start_drag(void) {
    elit_mac_start_drag(g_hwnd);
}

DEVLANG_API void win_minimize(void) {
    if (g_hwnd) msgv1(g_hwnd, sel("miniaturize:"), NULL);
}

DEVLANG_API void win_maximize(void) {
    if (g_hwnd && !msgb0(g_hwnd, sel("isZoomed"))) msgv1(g_hwnd, sel("zoom:"), NULL);
}

DEVLANG_API void win_unmaximize(void) {
    if (g_hwnd && msgb0(g_hwnd, sel("isZoomed"))) msgv1(g_hwnd, sel("zoom:"), NULL);
}

DEVLANG_API void win_set_position(int32_t x, int32_t y) {
    elit_mac_set_position(g_hwnd, x, y);
}

DEVLANG_API void win_set_size(int32_t w, int32_t h) {
    elit_mac_set_size(g_hwnd, w, h);
}

DEVLANG_API void win_set_always_on_top(int32_t on) {
    if (on) g_macWindowFlags |= ELIT_WF_ALWAYS_ON_TOP;
    else g_macWindowFlags &= ~ELIT_WF_ALWAYS_ON_TOP;
    if (g_hwnd) msgv_l(g_hwnd, sel("setLevel:"), on ? 3L : 0L);
}

DEVLANG_API void win_set_title(const char *title) {
    if (g_hwnd) {
        msgv1(g_hwnd, sel("setTitle:"), (id)nsstring(title ? title : ""));
    }
}

DEVLANG_API void win_set_icon(const char *path) {
    elit_apply_app_icon(path);
}

DEVLANG_API void win_ellipse(int32_t x, int32_t y, int32_t w, int32_t h,
                             int32_t fill, int32_t stroke, int32_t strokeWidth) {
    elit_backbuffer(g_width, g_height);
    if (!g_bmpCtx) return;
    {
        CGRect rect = cg_make(x, g_height - y - h, w, h);
        if (fill >= 0) {
            double r, g, b;
            devlang_to_rgb(fill, &r, &g, &b);
            CGContextSetRGBFillColor(g_bmpCtx, r, g, b, 1.0);
            CGContextFillRect(g_bmpCtx, rect); /* approximation for ellipse fill */
        }
        if (stroke >= 0) {
            double r, g, b;
            devlang_to_rgb(stroke, &r, &g, &b);
            CGContextSetRGBStrokeColor(g_bmpCtx, r, g, b, 1.0);
            CGContextSetLineWidth(g_bmpCtx, strokeWidth > 0 ? strokeWidth : 1);
            CGContextAddEllipseInRect(g_bmpCtx, rect);
            CGContextDrawPath(g_bmpCtx, 2 /* stroke */);
        }
    }
}

DEVLANG_API void win_round_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t rx,
                                int32_t fill, int32_t stroke, int32_t strokeWidth) {
    /* rendered as a plain rect on macOS in this first pass */
    (void)rx;
    win_fill_rect(x, y, w, h, fill >= 0 ? fill : 0);
    if (stroke >= 0) {
        win_rect_outline(x, y, w, h, stroke);
    }
}

DEVLANG_API void win_line(int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                          int32_t rgb, int32_t strokeWidth) {
    elit_backbuffer(g_width, g_height);
    if (!g_bmpCtx) return;
    {
        double r, g, b;
        devlang_to_rgb(rgb, &r, &g, &b);
        CGContextSetRGBStrokeColor(g_bmpCtx, r, g, b, 1.0);
        CGContextSetLineWidth(g_bmpCtx, strokeWidth > 0 ? strokeWidth : 1);
        CGContextBeginPath(g_bmpCtx);
        CGContextMoveToPoint(g_bmpCtx, x1, g_height - y1);
        CGContextAddLineToPoint(g_bmpCtx, x2, g_height - y2);
        CGContextDrawPath(g_bmpCtx, 2 /* stroke */);
    }
}

/* ---- focused text-edit buffer (C-owned) ---- */

DEVLANG_API void win_edit_begin(const char *text) {
    if (!text) text = "";
    strncpy(g_edit, text, ELIT_EDIT_CAPACITY - 1); /* NUL-guarded below */
    g_edit[ELIT_EDIT_CAPACITY - 1] = 0;
    g_editLen = (int)strlen(g_edit);
    g_editActive = 1;
}

DEVLANG_API void win_edit_end(void) {
    g_editActive = 0;
}

DEVLANG_API const char *win_edit_text(void) {
    return g_edit;
}

DEVLANG_API int32_t win_edit_enter(void) {
    return g_frameEnter ? 1 : 0;
}

/* Frame counter for tests */
static int32_t g_frameNumber = 0;
DEVLANG_API void win_frame_number(int32_t value) { g_frameNumber = value; }

/* ---- WKWebView hybrid shell ---- */

DEVLANG_API int32_t webview_create(const char *title, int32_t w, int32_t h, const char *url) {
    elit_ensure_classes();
    if (g_wvWindow) {
        if (title && title[0]) msgv1(g_wvWindow, sel("setTitle:"), (id)nsstring(title));
        return 1;
    }

    g_wvConfig = msg0((id)objc_getClass("WKWebViewConfiguration"), sel("new"));
    {
        id ucc = msg0(g_wvConfig, sel("userContentController"));
        id handler = msg1((id)g_wvHandlerClass, sel("new"));
        msgv_cg(ucc, sel("addScriptMessageHandler:name:"), handler, (id)nsstring("elit"));
        g_wvUcm = ucc;
    }

    g_wvView = msgrect_id((id)objc_getClass("WKWebView"),
        sel("initWithFrame:configuration:"), cg_make(0, 0, w, h), (id)g_wvConfig);

    g_wvWindow = msg_rect((id)objc_getClass("NSWindow"),
        sel("initWithContentRect:styleMask:backing:defer:"),
        cg_make(0, 0, w, h), elit_mac_style_mask(g_macWindowFlags), ELIT_BACKING, 0);
    msgv1(g_wvWindow, sel("setTitle:"), (id)nsstring(title ? title : ""));
    {
        id content = msg0(g_wvWindow, sel("contentView"));
        msgv_1o(content, sel("addSubview:"), g_wvView);
        /* resize with the window */
        msgv1(g_wvView, sel("setAutoresizingMask:"), (id)(long)18UL);
    }
    {
        void (*makeKeyAndOrderFront)(id, SEL) = (void (*)(id, SEL))objc_msgSend;
        makeKeyAndOrderFront(g_wvWindow, sel("makeKeyAndOrderFront:"));
    }
    g_wvReady = 1;
    if (url && url[0]) {
        id nsurlCls = (id)objc_getClass("NSURL");
        id nsurl = msg1(nsurlCls, sel("URLWithString:"), (id)nsstring(url));
        id reqCls = (id)objc_getClass("NSURLRequest");
        id req = msg1(reqCls, sel("requestWithURL:"), nsurl);
        msgv1(g_wvView, sel("loadRequest:"), req);
    }
    return 1;
}

DEVLANG_API int32_t webview_ready(void) { return g_wvReady ? 1 : 0; }
DEVLANG_API int32_t webview_should_close(void) { return g_wvShouldClose ? 1 : 0; }
DEVLANG_API int32_t webview_width(void) { return g_width; }
DEVLANG_API int32_t webview_height(void) { return g_height; }

DEVLANG_API void webview_pump(void) {
    win_pump();
}

DEVLANG_API void webview_navigate(const char *url) {
    if (g_wvView && url && url[0]) {
        id nsurlCls = (id)objc_getClass("NSURL");
        id nsurl = msg1(nsurlCls, sel("URLWithString:"), (id)nsstring(url));
        id reqCls = (id)objc_getClass("NSURLRequest");
        id req = msg1(reqCls, sel("requestWithURL:"), nsurl);
        msgv1(g_wvView, sel("loadRequest:"), req);
    }
}

DEVLANG_API void webview_load_html(const char *html) {
    if (g_wvView && html) {
        msg_2o(g_wvView, sel("loadHTMLString:baseURL:"), (id)nsstring(html), NULL);
    }
}

/* The passed script is Windows-specific; on macOS the WebKitGTK-style
   compat user script exposing window.ipc replaces it. */
DEVLANG_API void webview_init_script(const char *script) {
    (void)script;
    if (g_wvUcm && !g_wvPendingInit) {
        id uScriptCls = (id)objc_getClass("WKUserScript");
        id scriptObj = msg_2o(uScriptCls,
            sel("initWithSource:injectionTime:forMainFrameOnly:"),
            (id)nsstring(g_wvCompatScript), NULL);
        msgv_1o(g_wvUcm, sel("addUserScript:"), scriptObj);
        g_wvPendingInit = 1;
    }
}

DEVLANG_API void webview_resize(int32_t w, int32_t h) {
    elit_mac_set_size(g_wvWindow, w, h);
}

DEVLANG_API void webview_set_title(const char *title) {
    if (g_wvWindow && title) {
        msgv1(g_wvWindow, sel("setTitle:"), (id)nsstring(title));
    }
}

DEVLANG_API void webview_set_icon(const char *path) {
    elit_apply_app_icon(path);
}

DEVLANG_API void webview_set_window_flags(int32_t flags) {
    elit_apply_mac_window_flags(g_wvWindow, flags);
}

DEVLANG_API void webview_start_drag(void) {
    elit_mac_start_drag(g_wvWindow);
}

DEVLANG_API void webview_start_resize(int32_t edge) {
    elit_mac_start_resize(g_wvWindow, (int)edge);
}

DEVLANG_API void webview_minimize(void) {
    if (g_wvWindow) msgv1(g_wvWindow, sel("miniaturize:"), NULL);
}

DEVLANG_API void webview_maximize(void) {
    if (g_wvWindow && !msgb0(g_wvWindow, sel("isZoomed"))) msgv1(g_wvWindow, sel("zoom:"), NULL);
}

DEVLANG_API void webview_unmaximize(void) {
    if (g_wvWindow && msgb0(g_wvWindow, sel("isZoomed"))) msgv1(g_wvWindow, sel("zoom:"), NULL);
}

DEVLANG_API void webview_set_position(int32_t x, int32_t y) {
    elit_mac_set_position(g_wvWindow, x, y);
}

DEVLANG_API void webview_set_size(int32_t w, int32_t h) {
    elit_mac_set_size(g_wvWindow, w, h);
}

DEVLANG_API void webview_set_always_on_top(int32_t on) {
    if (on) g_macWindowFlags |= ELIT_WF_ALWAYS_ON_TOP;
    else g_macWindowFlags &= ~ELIT_WF_ALWAYS_ON_TOP;
    if (g_wvWindow) msgv_l(g_wvWindow, sel("setLevel:"), on ? 3L : 0L);
}

DEVLANG_API void webview_eval(const char *js) {
    if (g_wvView && js) {
        /* evaluateJavaScript:completionHandler: */
        void (*msg2)(id, SEL, id, id) = (void (*)(id, SEL, id, id))objc_msgSend;
        msg2(g_wvView, sel("evaluateJavaScript:completionHandler:"), (id)nsstring(js), NULL);
    }
}

DEVLANG_API void webview_post(const char *json) {
    if (g_wvView && json) {
        char script[4200];
        snprintf(script, sizeof(script),
                 "window.dispatchEvent(new MessageEvent('elit-host-message', { data: %s }))",
                 json);
        webview_eval(script);
    }
}

DEVLANG_API const char *webview_pop_message(void) {
    static char out[4096];
    out[0] = 0;
    if (g_wvMsgCount > 0) {
        strncpy(out, g_wvMessages[g_wvMsgHead], 4095); /* NUL-guarded below */
        out[4095] = 0;
        g_wvMsgHead = (g_wvMsgHead + 1) % 64;
        g_wvMsgCount -= 1;
    }
    return out;
}

DEVLANG_API void webview_destroy(void) {
    g_wvShouldClose = 1;
    if (g_wvWindow) {
        msgv1(g_wvWindow, sel("close"), NULL);
        g_wvWindow = NULL;
        g_wvView = NULL;
    }
}

DEVLANG_API void webview_set_loader(const char *path) {
    (void)path; /* WKWebView comes from system frameworks — no loader */
}


/* Unsupported platform: no exports are defined, so the runtime reports
   the first missing FFI symbol as a clear error. */


#elif defined(__linux__)

#include <stdio.h>

/* ---- GTK3 + cairo + Pango + WebKitGTK backend ----
 *
 * All GTK/WebKit/Pango/cairo entry points are declared locally (matching
 * the stable C ABIs) because devc's native-build passes no external include
 * paths. Link libraries are requested with
 *   #pragma comment(lib, "gtk-3")
 * which DevLang's native preparation turns into -l flags.
 */

#pragma comment(lib, "gtk-3")
#pragma comment(lib, "pangocairo-1.0")
#pragma comment(lib, "webkit2gtk-4.1")

/* opaque handles */
typedef struct _GtkWidget GtkWidget;
typedef struct _GtkWindow GtkWindow;
typedef struct _GtkContainer GtkContainer;
typedef struct _cairo cairo_t;
typedef struct _cairo_surface cairo_surface_t;
typedef struct _PangoLayout PangoLayout;
typedef struct _PangoFontDescription PangoFontDescription;
typedef struct _WebKitWebView WebKitWebView;
typedef struct _WebKitUserContentManager WebKitUserContentManager;
typedef struct _WebKitJavascriptResult WebKitJavascriptResult;
typedef struct _WebKitUserScript WebKitUserScript;
typedef struct _JSCValue JSCValue;
/* GDK3 event layouts (field order from gdkevents.h) */
typedef struct _GdkEventKey {
    int type;
    void *window;
    signed char send_event;
    unsigned int time;
    unsigned int state;
    unsigned int keyval;
    int length;
    char *string;
    unsigned short hardware_keycode;
    unsigned char group;
    unsigned int is_modifier;
} GdkEventKey;
typedef struct _GdkEventMotion {
    int type;
    void *window;
    signed char send_event;
    unsigned int time;
    double x;
    double y;
    double *axes;
    unsigned int state;
    short is_hint;
    void *device;
    double x_root;
    double y_root;
} GdkEventMotion;
typedef struct _GdkEventButton {
    int type;
    void *window;
    signed char send_event;
    unsigned int time;
    double x;
    double y;
    double *axes;
    unsigned int state;
    unsigned int button;
    void *device;
    double x_root;
    double y_root;
} GdkEventButton;

typedef void *GObject;
typedef void *GdkWindow;
typedef void *GClosure;

/* GtkAllocation = GdkRectangle { int x, y, width, height } */
typedef struct { int x, y, width, height; } GtkAllocation;

/* GDK keyvals (subset) */
#define GDK_KEY_Escape 0xff1b
#define GDK_KEY_Return 0xff0d
#define GDK_KEY_KP_Enter 0xff8d
#define GDK_KEY_BackSpace 0xff08
#define GDK_KEY_Delete 0xffff
#define GDK_KEY_Tab 0xff09
#define GDK_KEY_space 0x20
#define GDK_KEY_Shift_L 0xffe1
#define GDK_KEY_Shift_R 0xffe2
#define GDK_KEY_Control_L 0xffe5
#define GDK_KEY_Control_R 0xffe6
#define GDK_KEY_Alt_L 0xffe9
#define GDK_KEY_Left 0xff51
#define GDK_KEY_Up 0xff52
#define GDK_KEY_Right 0xff53
#define GDK_KEY_Down 0xff54
/* arrows: GDK_Left=0xff51 Up=0xff52 Right=0xff53 Down=0xff54 */

/* cairo */
cairo_t *cairo_create(cairo_surface_t *target);
void cairo_destroy(cairo_t *cr);
cairo_surface_t *cairo_image_surface_create(int format, int width, int height);
void cairo_surface_destroy(cairo_surface_t *surface);
void cairo_set_source_rgb(cairo_t *cr, double red, double green, double blue);
void cairo_set_source_surface(cairo_t *cr, cairo_surface_t *surface, double x, double y);
void cairo_paint(cairo_t *cr);
void cairo_rectangle(cairo_t *cr, double x, double y, double width, double height);
void cairo_fill(cairo_t *cr);
void cairo_stroke(cairo_t *cr);
void cairo_set_line_width(cairo_t *cr, double width);
void cairo_move_to(cairo_t *cr, double x, double y);
void cairo_line_to(cairo_t *cr, double x, double y);
void cairo_arc(cairo_t *cr, double xc, double yc, double radius, double angle1, double angle2);
void cairo_select_font_face(cairo_t *cr, const char *family, int slant, int weight);
void cairo_show_text(cairo_t *cr, const char *utf8);
void cairo_set_font_size(cairo_t *cr, double size);
int cairo_status(cairo_t *cr);

/* GLib/GObject */
unsigned long g_signal_connect_data(void *instance, const char *detailed_signal,
                                    void *c_handler, void *data, void *destroy_data, int connect_flags);
char *g_strdup(const char *str);
void g_free(void *mem);
void g_object_unref(void *object);
unsigned int gdk_keyval_to_unicode(unsigned int keyval);

/* GTK */
void gtk_init_check(int *argc, char ***argv);
GtkWidget *gtk_window_new(int type);
void gtk_window_set_title(GtkWindow *window, const char *title);
int gtk_window_set_icon_from_file(GtkWindow *window, const char *filename, void **err);
void gtk_window_set_default_size(GtkWindow *window, int width, int height);
void gtk_window_set_resizable(GtkWindow *window, int resizable);
void gtk_window_set_decorated(GtkWindow *window, int setting);
void gtk_window_set_deletable(GtkWindow *window, int setting);
void gtk_window_set_keep_above(GtkWindow *window, int setting);
void gtk_window_maximize(GtkWindow *window);
void gtk_window_unmaximize(GtkWindow *window);
void gtk_window_iconify(GtkWindow *window);
void gtk_window_move(GtkWindow *window, int x, int y);
void gtk_window_resize(GtkWindow *window, int width, int height);
void gtk_window_begin_move_drag(GtkWindow *window, int button, int root_x, int root_y, unsigned int timestamp);
void gtk_window_begin_resize_drag(GtkWindow *window, int edge, int button, int root_x, int root_y, unsigned int timestamp);
void *gdk_display_get_default(void);
void *gdk_display_get_default_seat(void *display);
void *gdk_seat_get_pointer(void *seat);
int gdk_device_get_position(void *device, void **screen, int *x, int *y);
GtkWidget *gtk_drawing_area_new(void);
void gtk_container_add(GtkContainer *container, GtkWidget *widget);
void gtk_widget_show_all(GtkWidget *widget);
void gtk_widget_queue_draw(GtkWidget *widget);
void gtk_widget_add_events(GtkWidget *widget, int events);
void gtk_widget_set_can_focus(GtkWidget *widget, int can_focus);
void gtk_widget_grab_focus(GtkWidget *widget);
void gtk_widget_destroy(GtkWidget *widget);
void gtk_main_iteration_do(int blocking);
int gtk_events_pending(void);
void gtk_widget_get_allocation(GtkWidget *widget, GtkAllocation *allocation);
GdkWindow *gtk_widget_get_window(GtkWidget *widget);
void gdk_window_set_cursor(GdkWindow *window, void *cursor);
void *gdk_cursor_new_from_name(GdkWindow *parent_window, const char *name);

/* Pango via pangocairo */
PangoLayout *pango_cairo_create_layout(cairo_t *cr);
void pango_cairo_show_layout(cairo_t *cr, PangoLayout *layout);
void pango_layout_set_text(PangoLayout *layout, const char *text, int length);
void pango_layout_set_font_description(PangoLayout *layout, const PangoFontDescription *desc);
void pango_layout_get_pixel_size(PangoLayout *layout, int *width, int *height);
PangoFontDescription *pango_font_description_from_string(const char *str);
void pango_font_description_free(PangoFontDescription *desc);

/* WebKitGTK 4.1 */
WebKitWebView *webkit_web_view_new(void);
WebKitWebView *webkit_web_view_new_with_user_content_manager(void *manager);
void *webkit_user_content_manager_new(void);
int webkit_user_content_manager_register_script_message_handler(void *manager, const char *name);
WebKitUserScript *webkit_user_script_new(const char *source);
void webkit_user_script_unref(WebKitUserScript *script);
void webkit_user_content_manager_add_script(void *manager, WebKitUserScript *script);
void webkit_web_view_load_html(WebKitWebView *view, const char *content, const char *base_uri);
void webkit_web_view_load_uri(WebKitWebView *view, const char *uri);
void webkit_web_view_evaluate_javascript(WebKitWebView *view, const char *script, int length,
                                         const char *world_name, const char *source_uri,
                                         void *cancellable, void *callback, void *user_data);
JSCValue *webkit_javascript_result_get_js_value(WebKitJavascriptResult *result);
char *jsc_value_to_string(JSCValue *value);
void webkit_javascript_result_unref(WebKitJavascriptResult *result);

/* GDK event masks */
#define GDK_POINTER_MOTION_MASK (1 << 2)
#define GDK_BUTTON_MOTION_MASK (1 << 4)
#define GDK_BUTTON_PRESS_MASK (1 << 8)
#define GDK_BUTTON_RELEASE_MASK (1 << 9)
#define GDK_KEY_PRESS_MASK (1 << 10)
#define GDK_KEY_RELEASE_MASK (1 << 11)
#define GDK_STRUCTURE_MASK (1 << 14)

/* ---- state ---- */
static GtkWidget *g_hwnd = NULL;        /* renderer window */
static GtkWidget *g_drawArea = NULL;
static cairo_surface_t *g_surface = NULL; /* backbuffer (image surface) */
static cairo_t *g_cr = NULL;
static int g_surfaceW = 0;
static int g_surfaceH = 0;
static int g_width = 0;
static int g_height = 0;
static int g_mouseX = 0;
static int g_mouseY = 0;
static int g_mouseDown = 0;
static int g_shouldClose = 0;
static int g_frameEnter = 0;
static PangoFontDescription *g_fonts[16];
static int32_t g_fontSizes[16];
static int g_fontCount = 0;
static PangoFontDescription *g_activeFont = NULL;
static int32_t g_activeFontSize = 0;

static char g_edit[ELIT_EDIT_CAPACITY];
static int g_editLen = 0;
static int g_editActive = 0;
static int g_editCursorText = 0;

/* webview state */
static GtkWidget *g_wvWindow = NULL;
static GtkWidget *g_wvView = NULL;
static void *g_wvUcm = NULL;
static int g_wvReady = 0;
static int g_wvShouldClose = 0;
static int g_wvPendingInit = 0;   /* compat script pending injection */
static char g_wvMessages[64][4096];
static int g_wvMsgHead = 0;
static int g_wvMsgCount = 0;
static char g_wvCompatScript[] =
    "window.ipc = { postMessage: function(s){ window.webkit.messageHandlers.elit.postMessage(String(s)); } };";

static void shell_store_message(const char *utf8) {
    if (g_wvMsgCount < 64) {
        int slot = (g_wvMsgHead + g_wvMsgCount) % 64;
        strncpy(g_wvMessages[slot], utf8, 4095); /* NUL-guarded below */
        g_wvMessages[slot][4095] = 0;
        g_wvMsgCount += 1;
    }
}

static int linux_keyval_to_vk(unsigned int keyval) {
    switch (keyval) {
        case GDK_KEY_Escape: return 27;
        case GDK_KEY_Return: case GDK_KEY_KP_Enter: return 13;
        case GDK_KEY_BackSpace: return 8;
        case GDK_KEY_Delete: return 46;
        case GDK_KEY_Tab: return 9;
        case GDK_KEY_space: return 32;
        case GDK_KEY_Shift_L: case GDK_KEY_Shift_R: return 16;
        case GDK_KEY_Control_L: case GDK_KEY_Control_R: return 17;
        case GDK_KEY_Alt_L: return 18;
        case GDK_KEY_Left: return 37;
        case GDK_KEY_Up: return 38;
        case GDK_KEY_Right: return 39;
        case GDK_KEY_Down: return 40;
        default: {
            unsigned int uni = gdk_keyval_to_unicode(keyval);
            if (uni >= 'a' && uni <= 'z') return uni - 'a' + 'A';
            if (uni >= 0x20 && uni < 0x7f) return (int)uni;
            return 0;
        }
    }
}

static int g_keysDown[256];

static void cb_window_destroy(void *widget, void *data) {
    (void)widget; (void)data;
    g_shouldClose = 1;
}

static int cb_draw(void *widget, void *cr, void *data) {
    (void)widget; (void)data;
    if (g_surface) {
        cairo_set_source_surface((cairo_t *)cr, g_surface, 0, 0);
        cairo_paint((cairo_t *)cr);
    }
    return 1; /* TRUE: handled */
}

static void cb_configure(void *widget, void *event, void *data) {
    (void)event; (void)data;
    GtkAllocation alloc;
    gtk_widget_get_allocation((GtkWidget *)widget, &alloc);
    if (alloc.width > 0 && alloc.height > 0) {
        g_width = alloc.width;
        g_height = alloc.height;
    }
}

static int cb_motion(void *widget, GdkEventMotion *event, void *data) {
    (void)widget; (void)data;
    g_mouseX = (int)event->x;
    g_mouseY = (int)event->y;
    return 0;
}

static int cb_button(void *widget, GdkEventButton *event, void *data) {
    (void)widget; (void)data;
    g_mouseX = (int)event->x;
    g_mouseY = (int)event->y;
    /* type: 4 = button-press, 5 = double press, 7 = button-release */
    g_mouseDown = ((int)event->type == 4 || (int)event->type == 5) ? 1 : ((int)event->type == 7 ? 0 : g_mouseDown);
    return 0;
}

static int cb_key(void *widget, GdkEventKey *event, void *data) {
    (void)widget; (void)data;
    /* type: 8 = key-press, 9 = key-release */
    int pressed = ((int)event->type == 8);
    int vk = linux_keyval_to_vk((unsigned int)event->keyval);
    if (vk > 0 && vk < 256) {
        g_keysDown[vk] = pressed;
        if (vk == 13) g_frameEnter = pressed && g_editActive;
    }
    if (pressed && g_editActive) {
        if ((int)event->keyval == GDK_KEY_BackSpace || (int)event->keyval == GDK_KEY_Delete) {
            while (g_editLen > 0 && (g_edit[g_editLen - 1] & 0xC0) == 0x80) g_editLen -= 1;
            if (g_editLen > 0) g_editLen -= 1;
            g_edit[g_editLen] = 0;
        } else if (event->string && event->string[0] >= 0x20) {
            int i = 0;
            while (event->string[i] && g_editLen + 1 < ELIT_EDIT_CAPACITY) {
                g_edit[g_editLen++] = event->string[i++];
            }
            g_edit[g_editLen] = 0;
        }
    }
    return 0;
}

static PangoFontDescription *font_for_size(int32_t size) {
    int i;
    for (i = 0; i < g_fontCount; i++) {
        if (g_fontSizes[i] == size) return g_fonts[i];
    }
    if (g_fontCount >= 16) return g_fonts[0];
    {
        char name[64];
        PangoFontDescription *desc;
        snprintf(name, sizeof(name), "Sans %d", size > 0 ? size : 16);
        desc = pango_font_description_from_string(name);
        g_fonts[g_fontCount] = desc;
        g_fontSizes[g_fontCount] = size;
        g_fontCount += 1;
        return desc;
    }
}

static void select_font(int32_t size, cairo_t *cr) {
    PangoFontDescription *desc = font_for_size(size);
    (void)cr;
    if (desc && desc != g_activeFont) {
        g_activeFont = desc;
        g_activeFontSize = size;
    }
}

/* ---- window chrome options (custom title bar support) ---- */
static int32_t g_gtkWindowFlags = ELIT_WF_DEFAULT;

static void elit_apply_gtk_flags(GtkWidget *widget, int32_t flags) {
    if (!widget) return;
    gtk_window_set_decorated((GtkWindow *)widget, (flags & ELIT_WF_DECORATIONS) ? 1 : 0);
    gtk_window_set_resizable((GtkWindow *)widget, (flags & ELIT_WF_RESIZABLE) ? 1 : 0);
    gtk_window_set_deletable((GtkWindow *)widget, (flags & ELIT_WF_CLOSABLE) ? 1 : 0);
    gtk_window_set_keep_above((GtkWindow *)widget, (flags & ELIT_WF_ALWAYS_ON_TOP) ? 1 : 0);
}

static void elit_gtk_start_drag(GtkWidget *widget) {
    void *display;
    void *seat;
    void *pointer;
    int x = 0, y = 0;
    if (!widget) return;
    display = gdk_display_get_default();
    seat = display ? gdk_display_get_default_seat(display) : NULL;
    pointer = seat ? gdk_seat_get_pointer(seat) : NULL;
    if (!pointer) return;
    if (!gdk_device_get_position(pointer, NULL, &x, &y)) return;
    gtk_window_begin_move_drag((GtkWindow *)widget, 1, x, y, 0); /* GDK_CURRENT_TIME */
}

DEVLANG_API int32_t win_create(const char *title, int32_t w, int32_t h) {
    int argc = 0;
    char **argv = NULL;
    if (g_hwnd) return 1;
    gtk_init_check(&argc, &argv);

    g_hwnd = (GtkWidget *)gtk_window_new(0); /* GTK_WINDOW_TOPLEVEL */
    gtk_window_set_title((GtkWindow *)g_hwnd, title ? title : "");
    gtk_window_set_default_size((GtkWindow *)g_hwnd, w, h);
    elit_apply_gtk_flags(g_hwnd, g_gtkWindowFlags);

    g_drawArea = gtk_drawing_area_new();
    gtk_container_add((GtkContainer *)g_hwnd, g_drawArea);
    gtk_widget_add_events(g_drawArea,
        GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
        GDK_KEY_PRESS_MASK | GDK_KEY_RELEASE_MASK | GDK_STRUCTURE_MASK);
    gtk_widget_set_can_focus(g_drawArea, 1);

    g_signal_connect_data(g_hwnd, "destroy", (void *)cb_window_destroy, NULL, NULL, 0);
    g_signal_connect_data(g_drawArea, "draw", (void *)cb_draw, NULL, NULL, 0);
    g_signal_connect_data(g_drawArea, "configure-event", (void *)cb_configure, NULL, NULL, 0);
    g_signal_connect_data(g_drawArea, "motion-notify-event", (void *)cb_motion, NULL, NULL, 0);
    g_signal_connect_data(g_drawArea, "button-press-event", (void *)cb_button, NULL, NULL, 0);
    g_signal_connect_data(g_drawArea, "button-release-event", (void *)cb_button, NULL, NULL, 0);
    g_signal_connect_data(g_hwnd, "key-press-event", (void *)cb_key, NULL, NULL, 0);
    g_signal_connect_data(g_hwnd, "key-release-event", (void *)cb_key, NULL, NULL, 0);

    g_width = w;
    g_height = h;
    gtk_widget_show_all(g_hwnd);
    gtk_widget_grab_focus(g_drawArea);
    return 1;
}

DEVLANG_API void win_destroy(void) {
    if (g_hwnd) {
        gtk_widget_destroy(g_hwnd);
        g_hwnd = NULL;
    }
    g_shouldClose = 1;
    if (g_surface) {
        cairo_surface_destroy(g_surface);
        g_surface = NULL;
    }
    if (g_cr) {
        cairo_destroy(g_cr);
        g_cr = NULL;
    }
}

DEVLANG_API int32_t win_should_close(void) { return g_shouldClose ? 1 : 0; }
DEVLANG_API int32_t win_width(void) { return g_width; }
DEVLANG_API int32_t win_height(void) { return g_height; }
DEVLANG_API int32_t win_mouse_x(void) { return g_mouseX; }
DEVLANG_API int32_t win_mouse_y(void) { return g_mouseY; }
DEVLANG_API int32_t win_mouse_down(void) { return g_mouseDown ? 1 : 0; }
DEVLANG_API int32_t win_key_pressed(int32_t vk) {
    if (vk > 0 && vk < 256) return g_keysDown[vk] ? 1 : 0;
    return 0;
}

DEVLANG_API void win_pump(void) {
    g_frameEnter = 0;
    while (gtk_events_pending()) {
        gtk_main_iteration_do(0);
    }
}

DEVLANG_API int32_t win_frame_enter(void) { return g_frameEnter ? 1 : 0; }

DEVLANG_API void win_begin_frame(void) {
    if (g_surface && g_cr && g_width == g_surfaceW && g_height == g_surfaceH) {
        /* keep surface when dimensions unchanged */
    } else {
        if (g_cr) { cairo_destroy(g_cr); g_cr = NULL; }
        if (g_surface) { cairo_surface_destroy(g_surface); g_surface = NULL; }
        if (g_width > 0 && g_height > 0) {
            g_surface = cairo_image_surface_create(0 /* ARGB32 */, g_width, g_height);
            g_surfaceW = g_width;
            g_surfaceH = g_height;
            g_cr = cairo_create(g_surface);
        }
    }
    if (g_cr) {
        cairo_set_source_rgb(g_cr, 16 / 255.0, 20 / 255.0, 28 / 255.0);
        cairo_paint(g_cr);
    }
}

DEVLANG_API void win_end_frame(void) {
    if (g_drawArea) {
        gtk_widget_queue_draw(g_drawArea);
        /* flush synchronously so frame timing stays deterministic */
        while (gtk_events_pending()) {
            gtk_main_iteration_do(0);
        }
    }
}

static void devlang_to_rgb(int32_t rgb, double *r, double *g, double *b) {
    *r = ((rgb >> 16) & 0xFF) / 255.0;
    *g = ((rgb >> 8) & 0xFF) / 255.0;
    *b = (rgb & 0xFF) / 255.0;
}

DEVLANG_API void win_fill_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t rgb) {
    if (!g_cr) return;
    {
        double r, g, b;
        devlang_to_rgb(rgb, &r, &g, &b);
        cairo_set_source_rgb(g_cr, r, g, b);
        cairo_rectangle(g_cr, x, y, w, h);
        cairo_fill(g_cr);
    }
}

DEVLANG_API void win_rect_outline(int32_t x, int32_t y, int32_t w, int32_t h, int32_t rgb) {
    if (!g_cr) return;
    {
        double r, g, b;
        devlang_to_rgb(rgb, &r, &g, &b);
        cairo_set_source_rgb(g_cr, r, g, b);
        cairo_rectangle(g_cr, x + 0.5, y + 0.5, w - 1, h - 1);
        cairo_set_line_width(g_cr, 1);
        cairo_stroke(g_cr);
    }
}

DEVLANG_API void win_text_sized(int32_t x, int32_t y, const char *text, int32_t rgb, int32_t size) {
    if (!g_cr) return;
    {
        double r, g, b;
        PangoLayout *layout;
        devlang_to_rgb(rgb, &r, &g, &b);
        cairo_set_source_rgb(g_cr, r, g, b);
        select_font(size, g_cr);
        layout = pango_cairo_create_layout(g_cr);
        pango_layout_set_text(layout, text ? text : "", -1);
        pango_layout_set_font_description(layout, g_activeFont);
        cairo_move_to(g_cr, x, y);
        pango_cairo_show_layout(g_cr, layout);
        {
            int tw = 0, th = 0;
            pango_layout_get_pixel_size(layout, &tw, &th);
            (void)tw;
            (void)th;
        }
        g_object_unref(layout);
    }
}

DEVLANG_API int32_t win_text_width(const char *text, int32_t size) {
    int width = 0, height = 0;
    PangoLayout *layout;
    PangoFontDescription *desc;
    if (!g_cr) {
        /* no backbuffer yet — measure on a throwaway context is skipped */
        return (int)(strlen(text ? text : "") * size * 0.55);
    }
    desc = font_for_size(size);
    layout = pango_cairo_create_layout(g_cr);
    pango_layout_set_text(layout, text ? text : "", -1);
    pango_layout_set_font_description(layout, desc);
    pango_layout_get_pixel_size(layout, &width, &height);
    {
        extern void g_object_unref(void *object);
        g_object_unref(layout);
    }
    return width;
}

DEVLANG_API void win_set_cursor(int32_t kind) {
    GdkWindow *gdkwin = g_hwnd ? gtk_widget_get_window(g_hwnd) : NULL;
    if (gdkwin) {
        void *cursor = gdk_cursor_new_from_name(gdkwin, kind == 1 ? "text" : "default");
        (void)cursor; /* cursor is owned by the window once set */
        gdk_window_set_cursor(gdkwin, cursor);
        g_editCursorText = kind == 1;
    }
}

DEVLANG_API void win_set_title(const char *title) {
    if (g_hwnd) {
        gtk_window_set_title((GtkWindow *)g_hwnd, title ? title : "");
    }
}

DEVLANG_API void win_set_icon(const char *path) {
    if (g_hwnd && path && path[0]) {
        gtk_window_set_icon_from_file((GtkWindow *)g_hwnd, path, NULL);
    }
}

DEVLANG_API void win_set_window_flags(int32_t flags) {
    g_gtkWindowFlags = flags;
    elit_apply_gtk_flags(g_hwnd, flags);
}

DEVLANG_API void win_start_drag(void) {
    elit_gtk_start_drag(g_hwnd);
}

DEVLANG_API void win_minimize(void) {
    if (g_hwnd) gtk_window_iconify((GtkWindow *)g_hwnd);
}

DEVLANG_API void win_maximize(void) {
    if (g_hwnd) gtk_window_maximize((GtkWindow *)g_hwnd);
}

DEVLANG_API void win_unmaximize(void) {
    if (g_hwnd) gtk_window_unmaximize((GtkWindow *)g_hwnd);
}

DEVLANG_API void win_set_position(int32_t x, int32_t y) {
    if (g_hwnd) gtk_window_move((GtkWindow *)g_hwnd, x, y);
}

DEVLANG_API void win_set_size(int32_t w, int32_t h) {
    if (g_hwnd) gtk_window_resize((GtkWindow *)g_hwnd, w, h);
}

DEVLANG_API void win_set_always_on_top(int32_t on) {
    if (on) g_gtkWindowFlags |= ELIT_WF_ALWAYS_ON_TOP;
    else g_gtkWindowFlags &= ~ELIT_WF_ALWAYS_ON_TOP;
    if (g_hwnd) gtk_window_set_keep_above((GtkWindow *)g_hwnd, on ? 1 : 0);
}

DEVLANG_API void win_ellipse(int32_t x, int32_t y, int32_t w, int32_t h,
                             int32_t fill, int32_t stroke, int32_t strokeWidth) {
    if (!g_cr) return;
    {
        double cx = x + w / 2.0;
        double cy = y + h / 2.0;
        double rx = w / 2.0;
        double ry = h / 2.0;
        cairo_save(g_cr);
        cairo_translate(g_cr, cx, cy);
        cairo_scale(g_cr, 1.0, (rx > 0 && ry > 0) ? ry / rx : 1.0);
        cairo_arc(g_cr, 0, 0, rx > 0 ? rx : 1, 0, 6.283185307179586);
        cairo_restore(g_cr);
        if (fill >= 0) {
            double r, g, b;
            devlang_to_rgb(fill, &r, &g, &b);
            cairo_set_source_rgb(g_cr, r, g, b);
            cairo_fill_preserve(g_cr);
        }
        if (stroke >= 0) {
            double r, g, b;
            devlang_to_rgb(stroke, &r, &g, &b);
            cairo_set_source_rgb(g_cr, r, g, b);
            cairo_set_line_width(g_cr, strokeWidth > 0 ? strokeWidth : 1);
            cairo_stroke(g_cr);
        }
    }
}

DEVLANG_API void win_round_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t rx,
                                int32_t fill, int32_t stroke, int32_t strokeWidth) {
    if (!g_cr) return;
    {
        double r0 = rx > 0 ? rx : 0;
        double r = r0 > w / 2.0 ? w / 2.0 : r0;
        if (r > h / 2.0) r = h / 2.0;
        cairo_move_to(g_cr, x + r, y);
        cairo_line_to(g_cr, x + w - r, y);
        cairo_arc(g_cr, x + w - r, y + r, r, -1.5707963267948966, 0);
        cairo_line_to(g_cr, x + w, y + h - r);
        cairo_arc(g_cr, x + w - r, y + h - r, r, 0, 1.5707963267948966);
        cairo_line_to(g_cr, x + r, y + h);
        cairo_arc(g_cr, x + r, y + h - r, r, 1.5707963267948966, 3.141592653589793);
        cairo_line_to(g_cr, x, y + r);
        cairo_arc(g_cr, x + r, y + r, r, 3.141592653589793, 4.71238898038469);
        cairo_close_path(g_cr);
        if (fill >= 0) {
            double r, g, b;
            devlang_to_rgb(fill, &r, &g, &b);
            cairo_set_source_rgb(g_cr, r, g, b);
            cairo_fill_preserve(g_cr);
        }
        if (stroke >= 0) {
            double r, g, b;
            devlang_to_rgb(stroke, &r, &g, &b);
            cairo_set_source_rgb(g_cr, r, g, b);
            cairo_set_line_width(g_cr, strokeWidth > 0 ? strokeWidth : 1);
            cairo_stroke(g_cr);
        }
    }
}

DEVLANG_API void win_line(int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                          int32_t rgb, int32_t strokeWidth) {
    if (!g_cr) return;
    {
        double r, g, b;
        devlang_to_rgb(rgb, &r, &g, &b);
        cairo_set_source_rgb(g_cr, r, g, b);
        cairo_set_line_width(g_cr, strokeWidth > 0 ? strokeWidth : 1);
        cairo_move_to(g_cr, x1, y1);
        cairo_line_to(g_cr, x2, y2);
        cairo_stroke(g_cr);
    }
}

/* ---- focused text-edit buffer (C-owned) ---- */

DEVLANG_API void win_edit_begin(const char *text) {
    if (!text) text = "";
    strncpy(g_edit, text, ELIT_EDIT_CAPACITY - 1); /* NUL-guarded below */
    g_edit[ELIT_EDIT_CAPACITY - 1] = 0;
    g_editLen = (int)strlen(g_edit);
    g_editActive = 1;
    win_set_cursor(1);
}

DEVLANG_API void win_edit_end(void) {
    g_editActive = 0;
    win_set_cursor(0);
}

DEVLANG_API const char *win_edit_text(void) {
    return g_edit;
}

DEVLANG_API int32_t win_edit_enter(void) {
    return g_frameEnter ? 1 : 0;
}

/* Frame counter for tests */
static int32_t g_frameNumber = 0;
DEVLANG_API void win_frame_number(int32_t value) { g_frameNumber = value; }

/* ---- WebView2/WebKitGTK hybrid shell ---- */

static int cb_script_message(void *manager, WebKitJavascriptResult *result, void *data) {
    (void)manager; (void)data;
    if (result) {
        JSCValue *value = webkit_javascript_result_get_js_value(result);
        if (value) {
            char *text = jsc_value_to_string(value);
            if (text) {
                shell_store_message(text);
                g_free(text);
            }
        }
        webkit_javascript_result_unref(result);
    }
    return 1;
}

DEVLANG_API int32_t webview_create(const char *title, int32_t w, int32_t h, const char *url) {
    if (g_wvWindow) {
        if (title && title[0]) gtk_window_set_title((GtkWindow *)g_wvWindow, title);
        return 1;
    }
    g_wvUcm = webkit_user_content_manager_new();
    webkit_user_content_manager_register_script_message_handler(g_wvUcm, "elit");
    g_signal_connect_data(g_wvUcm, "script-message-received::elit",
                          (void *)cb_script_message, NULL, NULL, 0);
    g_wvView = (GtkWidget *)webkit_web_view_new_with_user_content_manager(g_wvUcm);
    g_wvWindow = (GtkWidget *)gtk_window_new(0);
    gtk_window_set_title((GtkWindow *)g_wvWindow, title ? title : "");
    gtk_window_set_default_size((GtkWindow *)g_wvWindow, w, h);
    gtk_container_add((GtkContainer *)g_wvWindow, g_wvView);
    gtk_widget_show_all(g_wvWindow);
    g_wvReady = 1;
    if (url && url[0]) {
        webkit_web_view_load_uri((WebKitWebView *)g_wvView, url);
    }
    return 1;
}

DEVLANG_API int32_t webview_ready(void) { return g_wvReady ? 1 : 0; }
DEVLANG_API int32_t webview_should_close(void) { return g_wvShouldClose ? 1 : 0; }
DEVLANG_API int32_t webview_width(void) { return g_width; }
DEVLANG_API int32_t webview_height(void) { return g_height; }

DEVLANG_API void webview_pump(void) {
    while (gtk_events_pending()) {
        gtk_main_iteration_do(0);
    }
}

DEVLANG_API void webview_navigate(const char *url) {
    if (g_wvView && url && url[0]) {
        webkit_web_view_load_uri((WebKitWebView *)g_wvView, url);
    }
}

DEVLANG_API void webview_load_html(const char *html) {
    if (g_wvView && html) {
        webkit_web_view_load_html((WebKitWebView *)g_wvView, html, NULL);
    }
}

/* The passed script is Windows-specific (chrome.webview); on Linux the
   WebKitGTK user script exposing window.ipc replaces it. */
DEVLANG_API void webview_init_script(const char *script) {
    (void)script;
    if (g_wvUcm && !g_wvPendingInit) {
        WebKitUserScript *userScript = webkit_user_script_new(g_wvCompatScript);
        webkit_user_content_manager_add_script(g_wvUcm, userScript);
        /* WebKitUserScript is referenced by the manager once added */
        g_wvPendingInit = 1;
    }
}

DEVLANG_API void webview_resize(int32_t w, int32_t h) {
    if (g_wvWindow) {
        gtk_window_set_default_size((GtkWindow *)g_wvWindow, w, h);
    }
}

DEVLANG_API void webview_set_title(const char *title) {
    if (g_wvWindow && title) {
        gtk_window_set_title((GtkWindow *)g_wvWindow, title);
    }
}

DEVLANG_API void webview_set_icon(const char *path) {
    if (g_wvWindow && path && path[0]) {
        gtk_window_set_icon_from_file((GtkWindow *)g_wvWindow, path, NULL);
    }
}

DEVLANG_API void webview_set_window_flags(int32_t flags) {
    g_gtkWindowFlags = flags;
    elit_apply_gtk_flags(g_wvWindow, flags);
}

DEVLANG_API void webview_start_drag(void) {
    elit_gtk_start_drag(g_wvWindow);
}

DEVLANG_API void webview_start_resize(int32_t edge) {
    /* edge numbering -> GDK_WINDOW_EDGE_* */
    int gdkEdge = -1;
    void *display;
    void *seat;
    void *pointer;
    int x = 0, y = 0;
    if (edge == 0) gdkEdge = 3;       /* WEST */
    else if (edge == 1) gdkEdge = 4;  /* EAST */
    else if (edge == 2) gdkEdge = 1;  /* NORTH */
    else if (edge == 3) gdkEdge = 6;  /* SOUTH */
    else if (edge == 4) gdkEdge = 0;  /* NORTH_WEST */
    else if (edge == 5) gdkEdge = 2;  /* NORTH_EAST */
    else if (edge == 6) gdkEdge = 5;  /* SOUTH_WEST */
    else if (edge == 7) gdkEdge = 7;  /* SOUTH_EAST */
    if (!g_wvWindow || gdkEdge < 0) return;
    display = gdk_display_get_default();
    seat = display ? gdk_display_get_default_seat(display) : NULL;
    pointer = seat ? gdk_seat_get_pointer(seat) : NULL;
    if (!pointer) return;
    if (!gdk_device_get_position(pointer, NULL, &x, &y)) return;
    gtk_window_begin_resize_drag((GtkWindow *)g_wvWindow, gdkEdge, 1, x, y, 0);
}

DEVLANG_API void webview_minimize(void) {
    if (g_wvWindow) gtk_window_iconify((GtkWindow *)g_wvWindow);
}

DEVLANG_API void webview_maximize(void) {
    if (g_wvWindow) gtk_window_maximize((GtkWindow *)g_wvWindow);
}

DEVLANG_API void webview_unmaximize(void) {
    if (g_wvWindow) gtk_window_unmaximize((GtkWindow *)g_wvWindow);
}

DEVLANG_API void webview_set_position(int32_t x, int32_t y) {
    if (g_wvWindow) gtk_window_move((GtkWindow *)g_wvWindow, x, y);
}

DEVLANG_API void webview_set_size(int32_t w, int32_t h) {
    if (g_wvWindow) gtk_window_resize((GtkWindow *)g_wvWindow, w, h);
}

DEVLANG_API void webview_set_always_on_top(int32_t on) {
    if (on) g_gtkWindowFlags |= ELIT_WF_ALWAYS_ON_TOP;
    else g_gtkWindowFlags &= ~ELIT_WF_ALWAYS_ON_TOP;
    if (g_wvWindow) gtk_window_set_keep_above((GtkWindow *)g_wvWindow, on ? 1 : 0);
}

DEVLANG_API void webview_eval(const char *js) {
    if (g_wvView && js) {
        webkit_web_view_evaluate_javascript((WebKitWebView *)g_wvView, js, -1,
                                            NULL, NULL, NULL, NULL, NULL);
    }
}

DEVLANG_API void webview_post(const char *json) {
    /* host → page messaging is delivered through evaluateJavaScript on Linux */
    if (g_wvView && json) {
        char script[4200];
        snprintf(script, sizeof(script),
                 "window.dispatchEvent(new MessageEvent('elit-host-message', { data: %s }))",
                 json);
        webkit_web_view_evaluate_javascript((WebKitWebView *)g_wvView, script, -1,
                                            NULL, NULL, NULL, NULL, NULL);
    }
}

DEVLANG_API const char *webview_pop_message(void) {
    static char out[4096];
    out[0] = 0;
    if (g_wvMsgCount > 0) {
        strncpy(out, g_wvMessages[g_wvMsgHead], 4095); /* NUL-guarded below */
        out[4095] = 0;
        g_wvMsgHead = (g_wvMsgHead + 1) % 64;
        g_wvMsgCount -= 1;
    }
    return out;
}

DEVLANG_API void webview_destroy(void) {
    g_wvShouldClose = 1;
    if (g_wvWindow) {
        gtk_widget_destroy(g_wvWindow);
        g_wvWindow = NULL;
        g_wvView = NULL;
    }
}

DEVLANG_API void webview_set_loader(const char *path) {
    (void)path; /* WebKitGTK is a system library — no loader to locate */
}


/* Unsupported platform: no exports are defined, so the runtime reports
   the first missing FFI symbol as a clear error. */


#else
/* Unsupported platform: no exports — the runtime reports the first missing FFI symbol. */
#endif /* platform selection */