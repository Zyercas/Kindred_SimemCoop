#include "notice.h"

#include <windows.h>

#include <mutex>

#include "log.h"

namespace kindred::notice {

namespace {

constexpr wchar_t kClass[] = L"KindredNotice";
constexpr UINT_PTR kTimer = 1;
constexpr UINT kTickMs = 200;
constexpr int kShowTicks = 6000 / kTickMs;  // counted only while the player can see the message

std::mutex g_mutex;
std::wstring g_text;            // guarded by g_mutex
bool g_threadStarted = false;   // guarded by g_mutex
HWND g_window = nullptr;        // guarded by g_mutex

std::wstring Text() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_text;
}

HFONT Font(int gameHeight) {
    return CreateFontW(-(gameHeight / 36 < 16 ? 16 : gameHeight / 36), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

// Window thread only.
HFONT g_font = nullptr;
int g_ticksLeft = 0;

// Puts the window near the top of the game's window, sized to the text.
void Place(HWND window, HWND gameWindow) {
    RECT area{};
    POINT origin{};
    if (!GetClientRect(gameWindow, &area) || !ClientToScreen(gameWindow, &origin) || area.right < 320 || area.bottom < 200) return;
    if (g_font) DeleteObject(g_font);
    g_font = Font(area.bottom);
    const std::wstring text = Text();
    RECT box{0, 0, area.right * 6 / 10, 0};
    if (HDC dc = GetDC(window)) {
        const HGDIOBJ old = SelectObject(dc, g_font);
        DrawTextW(dc, text.c_str(), -1, &box, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
        SelectObject(dc, old);
        ReleaseDC(window, dc);
    }
    const int w = box.right - box.left + 48, h = box.bottom - box.top + 24;
    SetWindowPos(window, HWND_TOPMOST, origin.x + (area.right - w) / 2, origin.y + area.bottom / 8, w, h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(window, nullptr, TRUE);
}

void Paint(HWND window) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(window, &ps);
    if (!dc) return;
    RECT r;
    GetClientRect(window, &r);
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    const HGDIOBJ old = SelectObject(dc, g_font ? g_font : GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(235, 225, 200));
    InflateRect(&r, -24, -12);
    DrawTextW(dc, Text().c_str(), -1, &r, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, old);
    EndPaint(window, &ps);
}

// Shown only while the game is the foreground window, so it never covers other programs.
void Tick(HWND window) {
    if (g_ticksLeft <= 0) {
        KillTimer(window, kTimer);
        ShowWindow(window, SW_HIDE);
        return;
    }
    const HWND front = GetForegroundWindow();
    DWORD pid = 0;
    GetWindowThreadProcessId(front, &pid);
    if (!front || pid != GetCurrentProcessId()) {
        ShowWindow(window, SW_HIDE);
        return;
    }
    if (!IsWindowVisible(window)) Place(window, front);
    if (IsWindowVisible(window)) --g_ticksLeft;
}

LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
        case WM_APP:  // new text
            SetWindowTextW(window, Text().c_str());
            ShowWindow(window, SW_HIDE);
            g_ticksLeft = kShowTicks;
            SetTimer(window, kTimer, kTickMs, nullptr);
            Tick(window);
            return 0;
        case WM_TIMER: Tick(window); return 0;
        case WM_PAINT: Paint(window); return 0;
        case WM_NCHITTEST: return HTTRANSPARENT;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_CLOSE: return 0;
        default: return DefWindowProcW(window, message, wp, lp);
    }
}

DWORD WINAPI Thread(LPVOID) {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&Proc), &self);
    WNDCLASSW wc{};
    wc.lpfnWndProc = &Proc;
    wc.hInstance = self;
    wc.lpszClassName = kClass;
    RegisterClassW(&wc);
    const HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                        kClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, self, nullptr);
    if (!window) {
        KLOG_ERROR("notice: no window (error %lu); messages are only in this log", GetLastError());
        return 0;
    }
    SetLayeredWindowAttributes(window, 0, 220, LWA_ALPHA);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_window = window;
    }
    PostMessageW(window, WM_APP, 0, 0);  // the text that started this thread
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    return 0;
}

}  // namespace

void Show(const std::string& text) {
    KLOG_INFO("notice: %s", text.c_str());
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &wide[0], n);
    std::lock_guard<std::mutex> lock(g_mutex);
    g_text = wide;
    if (g_window) {
        PostMessageW(g_window, WM_APP, 0, 0);
    } else if (!g_threadStarted) {
        if (HANDLE t = CreateThread(nullptr, 0, &Thread, nullptr, 0, nullptr)) {
            g_threadStarted = true;
            CloseHandle(t);
        }
    }
}

void Refused(const std::string& text) {
    MessageBeep(MB_ICONHAND);
    Show(text);
}

}  // namespace kindred::notice
