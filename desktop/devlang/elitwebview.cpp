// elitwebview.cpp — WebView2 hosting for the elit DevLang desktop shell.
//
// Compiled as C++ (WebView2.h uses C++ interface declarations); all DevLang
// exports are extern "C". The WebView2Loader.dll is resolved at runtime via
// LoadLibrary, and the arch-specific loader DLL is copied beside the
// executable by the build pipeline (arm64 on ARM64 hosts, x64 elsewhere).
//
// Exports (extern "C"):
//   webview_create(title, w, h, url)  — window + async WebView2 environment
//   webview_ready()                   — 1 once the controller is bound
//   webview_should_close()            — 1 once close was requested
//   webview_pump()                    — drain the message queue + yield
//   webview_navigate(url)             — Navigate (queued until ready)
//   webview_resize(w, h)              — controller put_Bounds
//   webview_eval(js)                  — ExecuteScript (fire-and-forget)
//   webview_post(json)                — PostWebMessageAsJson
//   webview_pop_message()             — pop one WebMessageReceived JSON (or "")
//   webview_set_title(title)          — window title
//   webview_destroy()                 — close window, release controller

#include <windows.h>
#include <string>
#include <deque>

#include "WebView2.h"

#define DEVLANG_API extern "C" __declspec(dllexport)

static HWND g_hwnd = NULL;
static int g_width = 0;
static int g_height = 0;
static BOOL g_ready = FALSE;
static BOOL g_shouldClose = FALSE;
static std::wstring g_pendingUrl;
static std::deque<std::string> g_messages;
static ICoreWebView2Environment* g_env = NULL;
static ICoreWebView2Controller* g_controller = NULL;
static ICoreWebView2* g_webview = NULL;

static std::wstring utf8_to_wide(const char* text) {
    if (!text) return std::wstring();
    int count = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    std::wstring wide;
    if (count > 0) {
        wide.resize(static_cast<size_t>(count));
        MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), count);
        while (!wide.empty() && wide.back() == L'\0') wide.pop_back();
    }
    return wide;
}

static std::string wide_to_utf8(const std::wstring& wide) {
    if (wide.empty()) return std::string();
    int count = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
                                    NULL, 0, NULL, NULL);
    std::string out;
    if (count > 0) {
        out.resize(static_cast<size_t>(count));
        WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
                            out.data(), count, NULL, NULL);
        while (!out.empty() && out.back() == '\0') out.pop_back();
    }
    return out;
}

static void apply_bounds() {
    if (g_controller) {
        RECT bounds = { 0, 0, g_width, g_height };
        g_controller->put_Bounds(bounds);
    }
}

/* ---- COM handlers (process-lifetime singletons) ---- */

class WebMessageHandler final
    : public ICoreWebView2WebMessageReceivedEventHandler {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown ||
            riid == IID_ICoreWebView2WebMessageReceivedEventHandler) {
            *out = static_cast<ICoreWebView2WebMessageReceivedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *out = NULL;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(
        ICoreWebView2* /* sender */,
        ICoreWebView2WebMessageReceivedEventArgs* args) override {
        LPWSTR raw = NULL;
        if (SUCCEEDED(args->get_WebMessageAsJson(&raw)) && raw) {
            g_messages.push_back(wide_to_utf8(raw));
            CoTaskMemFree(raw);
        }
        return S_OK;
    }
};

class ControllerHandler final
    : public ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown ||
            riid == IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler) {
            *out = static_cast<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler*>(this);
            AddRef();
            return S_OK;
        }
        *out = NULL;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result,
        ICoreWebView2Controller* controller) override {
        if (FAILED(result) || !controller) {
            g_shouldClose = TRUE;
            return S_OK;
        }
        g_controller = controller;
        apply_bounds();
        controller->put_IsVisible(TRUE);
        ICoreWebView2* webview = NULL;
        if (SUCCEEDED(controller->get_CoreWebView2(&webview)) && webview) {
            g_webview = webview;
            EventRegistrationToken token;
            webview->add_WebMessageReceived(new WebMessageHandler(), &token);
            if (!g_pendingUrl.empty()) {
                webview->Navigate(g_pendingUrl.c_str());
                g_pendingUrl.clear();
            }
            g_ready = TRUE;
        }
        return S_OK;
    }
};

class EnvironmentHandler final
    : public ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown ||
            riid == IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler) {
            *out = static_cast<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*>(this);
            AddRef();
            return S_OK;
        }
        *out = NULL;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result,
        ICoreWebView2Environment* environment) override {
        if (FAILED(result) || !environment) {
            MessageBoxW(g_hwnd,
                L"WebView2 environment creation failed.\n"
                L"Install the Evergreen WebView2 Runtime and try again.",
                L"elit desktop", MB_ICONERROR);
            g_shouldClose = TRUE;
            return S_OK;
        }
        g_env = environment;
        environment->CreateCoreWebView2Controller(g_hwnd, new ControllerHandler());
        return S_OK;
    }
};

typedef HRESULT (CALLBACK* CreateEnvWithOptionsFn)(
    PCWSTR browserExecutableFolder, PCWSTR userDataFolder,
    ICoreWebView2EnvironmentOptions* environmentOptions,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler* handler);

static CreateEnvWithOptionsFn load_webview2_loader() {
    HMODULE loader = LoadLibraryW(L"WebView2Loader.dll");
    if (!loader) {
        loader = LoadLibraryW(L"WebView2Loader_ARM64.dll");
    }
    if (!loader) {
        return NULL;
    }
    return reinterpret_cast<CreateEnvWithOptionsFn>(
        reinterpret_cast<void (*)()>(
            GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions")));
}

static LRESULT CALLBACK shell_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CLOSE:
            g_shouldClose = TRUE;
            return 0;
        case WM_DESTROY:
            g_shouldClose = TRUE;
            PostQuitMessage(0);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                g_width = LOWORD(lp);
                g_height = HIWORD(lp);
                apply_bounds();
            }
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

extern "C" {

DEVLANG_API int32_t webview_create(const char* title, int32_t w, int32_t h, const char* url) {
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = shell_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"ElitDesktopShell";
    if (!RegisterClassExW(&wc)) return 0;

    RECT rect;
    rect.left = 0; rect.top = 0; rect.right = w; rect.bottom = h;
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);

    std::wstring titleW = utf8_to_wide(title);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, titleW.c_str(),
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
        rect.right - rect.left, rect.bottom - rect.top,
        NULL, NULL, wc.hInstance, NULL);
    if (!g_hwnd) return 0;

    g_width = w;
    g_height = h;
    if (url && url[0]) {
        g_pendingUrl = utf8_to_wide(url);
    }
    ShowWindow(g_hwnd, SW_SHOW);

    auto loader = load_webview2_loader();
    if (!loader) {
        MessageBoxW(g_hwnd, L"WebView2Loader.dll was not found next to the executable.",
                    L"elit desktop", MB_ICONERROR);
        g_shouldClose = TRUE;
        return 1;
    }

    wchar_t userData[MAX_PATH + 32];
    ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\elit-webview2", userData, MAX_PATH + 32);
    CreateDirectoryW(userData, NULL);

    auto handler = new EnvironmentHandler();
    HRESULT hr = loader(NULL, userData, NULL, handler);
    if (FAILED(hr)) {
        g_shouldClose = TRUE;
        return 1;
    }
    return 1;
}

DEVLANG_API int32_t webview_ready(void) { return g_ready ? 1 : 0; }

int32_t webview_width(void) { return g_width; }

int32_t webview_height(void) { return g_height; }

DEVLANG_API int32_t webview_should_close(void) { return g_shouldClose ? 1 : 0; }

DEVLANG_API void webview_pump(void) {
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            g_shouldClose = TRUE;
            return;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    Sleep(1);
}

DEVLANG_API void webview_navigate(const char* url) {
    std::wstring wide = utf8_to_wide(url);
    if (g_ready && g_webview) {
        g_webview->Navigate(wide.c_str());
    } else {
        g_pendingUrl = wide;
    }
}

DEVLANG_API void webview_resize(int32_t w, int32_t h) {
    g_width = w;
    g_height = h;
    apply_bounds();
}

DEVLANG_API void webview_eval(const char* js) {
    if (!g_webview) return;
    std::wstring wide = utf8_to_wide(js);
    g_webview->ExecuteScript(wide.c_str(), NULL);
}

DEVLANG_API void webview_post(const char* json) {
    if (!g_webview) return;
    std::wstring wide = utf8_to_wide(json);
    g_webview->PostWebMessageAsJson(wide.c_str());
}

DEVLANG_API const char* webview_pop_message(void) {
    static std::string current;
    if (g_messages.empty()) {
        return "";
    }
    current = g_messages.front();
    g_messages.pop_front();
    return current.c_str();
}

DEVLANG_API void webview_set_title(const char* title) {
    std::wstring wide = utf8_to_wide(title);
    if (g_hwnd) SetWindowTextW(g_hwnd, wide.c_str());
}

DEVLANG_API void webview_destroy(void) {
    if (g_controller) {
        g_controller->Close();
        g_controller = NULL;
    }
    if (g_hwnd) {
        DestroyWindow(g_hwnd);
        g_hwnd = NULL;
    }
    g_shouldClose = 1;
}

} /* extern "C" */
