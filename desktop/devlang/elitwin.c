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
#include <stdint.h>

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
        : (HBRUSH)GetStockObject(NULL_PEN);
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
        : (HBRUSH)GetStockObject(NULL_PEN);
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
