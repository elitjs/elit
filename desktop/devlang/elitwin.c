/*
 * elitwin.c — Win32 immediate-mode shim for the elit desktop DevLang renderer.
 *
 * Evolution of the Phase 1 PoC (DevLang examples/win32): adds per-size font
 * caching, text measurement, a C-owned text-edit buffer (WM_CHAR/Backspace are
 * handled natively so DevLang only ever sees complete strings), cursors and
 * window titles. All window/input state stays on the C side — no managed
 * pointers cross the FFI boundary.
 *
 * Build (adjacent prebuilt DLL takes precedence over automatic preparation):
 *   clang -shared -O2 -o elitwin.dll elitwin.c -luser32 -lgdi32
 */

#include <windows.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "ole32.lib")
#include <stdint.h>
#include <string.h>
#include <objbase.h>
#include <stdio.h>
#include <stdarg.h>

#ifdef _WIN32
#define DEVLANG_API __declspec(dllexport)
#else
#define DEVLANG_API
#endif

#define ELIT_EDIT_CAPACITY 8192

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

    rect.left = 0;
    rect.top = 0;
    rect.right = w;
    rect.bottom = h;
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX), FALSE);

    titleChars = utf8_to_utf16(title ? title : "", &titleW);
    if (titleChars <= 0) return 0;

    g_hwnd = CreateWindowExW(
        0, wc.lpszClassName, titleW,
        WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX),
        CW_USEDEFAULT, CW_USEDEFAULT,
        rect.right - rect.left, rect.bottom - rect.top,
        NULL, NULL, wc.hInstance, NULL);
    HeapFree(GetProcessHeap(), 0, titleW);
    if (!g_hwnd) return 0;

    g_width = w;
    g_height = h;
    ShowWindow(g_hwnd, SW_SHOW);
    ensure_backbuffer(w, h);
    return 1;
}

DEVLANG_API void win_destroy(void) {
    int i;
    if (g_hwnd) {
        DestroyWindow(g_hwnd);
        g_hwnd = NULL;
    }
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
DEVLANG_API int32_t win_mouse_down(void) { return g_mouseDown ? 1 : 0; }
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
    bounds.left = 0;
    bounds.top = 0;
    bounds.right = g_wvWidth;
    bounds.bottom = g_wvHeight;
    vt->put_Bounds(controller, bounds);
    vt->put_IsVisible(controller, 1);
    if (vt->get_CoreWebView2(controller, &webview) == S_OK && webview) {
        g_wv2 = webview;
        wv = *(Wv2Vtbl **)webview;
        if (g_wvInitScript) {
            wv->AddScriptToExecuteOnDocumentCreated(webview, g_wvInitScript, NULL);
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

static LRESULT CALLBACK shell_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CLOSE:
            g_wvShouldClose = 1;
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            g_wvShouldClose = 1;
            PostQuitMessage(0);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED && g_wv2Ctrl) {
                Wv2CtrlVtbl *vt = *(Wv2CtrlVtbl **)g_wv2Ctrl;
                RECT bounds;
                bounds.left = 0;
                bounds.top = 0;
                bounds.right = LOWORD(lp);
                bounds.bottom = HIWORD(lp);
                g_wvWidth = LOWORD(lp);
                g_wvHeight = HIWORD(lp);
                vt->put_Bounds(g_wv2Ctrl, bounds);
            }
            return 0;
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
                wv->AddScriptToExecuteOnDocumentCreated(g_wv2, g_wvInitScript, NULL);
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
    HMODULE loader;
    HRESULT hrInit;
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
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);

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
    titleChars = utf8_to_utf16(params->title ? params->title : "", &titleW);
    if (titleChars <= 0) {
        g_wvShouldClose = 1;
        return 0;
    }

    g_wvHwnd = CreateWindowExW(0, wc.lpszClassName, titleW,
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
        rect.right - rect.left, rect.bottom - rect.top,
        NULL, NULL, wc.hInstance, NULL);
    HeapFree(GetProcessHeap(), 0, titleW);
    if (!g_wvHwnd) {
        g_wvShouldClose = 1;
        return 0;
    }

    g_wvWidth = params->width;
    g_wvHeight = params->height;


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
            Sleep(1);
        }
    }
    /* ShowWindow(g_wvHwnd, SW_SHOW); */

    while (!g_wvShouldClose) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { g_wvShouldClose = 1; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (g_wvShouldClose) break;
        shell_drain_tasks();
        Sleep(8);
    }

    if (g_wv2Ctrl) {
        Wv2CtrlVtbl *vt = *(Wv2CtrlVtbl **)g_wv2Ctrl;
        vt->Close(g_wv2Ctrl);
    }
    if (g_wvHwnd) {
        DestroyWindow(g_wvHwnd);
        g_wvHwnd = NULL;
    }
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
        shell_msg_lock(); shell_msg_unlock();
        shell_task_lock(); shell_task_unlock();
        g_wvThread = CreateThread(NULL, 0, shell_webview_thread, &params, 0, NULL);
        if (!g_wvThread) {
            if (titleCopy) HeapFree(GetProcessHeap(), 0, titleCopy);
            g_wvShouldClose = 1;
            return 0;
        }

        /* Wait (without pumping — none of our messages belong to this thread)
           until the controller settles so createWindow behaves synchronously.
           params stays alive on this frame until the worker consumed it. */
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
    {
        HWND target = g_wvHwnd;
        if (target) {
            MoveWindow(target, 0, 0, w, h, TRUE);
        }
    }
}

DEVLANG_API void webview_set_title(const char *title) {
    shell_push_task(WV_TASK_SET_TITLE, title, 0, 0);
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
}
