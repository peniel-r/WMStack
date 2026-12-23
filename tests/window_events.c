// Live test of the real event path: another process minimizes, hides and maximizes its windows,
// because the hooks ignore windows of their own process.
#include "../src/config.h"
#include "../src/hooks.h"
#include "../src/overlay.h"
#include "../src/zones.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const wchar_t *CHILD_CLASS = L"WMStackEventTestChild";
constexpr UINT WM_TEST_SHOW = WM_APP + 1; // wparam: SW_* command

static HANDLE g_child = nullptr;

static void stop_child(void) {
    if (g_child != nullptr) {
        TerminateProcess(g_child, 0);
        CloseHandle(g_child);
        g_child = nullptr;
    }
}

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL line %d: %s (Win32 %lu)\n", __LINE__, #expr, GetLastError()); \
        exit(1); \
    } \
} while (0)

#define WAIT_FOR(expr) do { \
    ULONGLONG deadline_ = GetTickCount64() + 3000; \
    while (!(expr)) { \
        CHECK(GetTickCount64() < deadline_ && #expr); \
        pump(); \
    } \
} while (0)

static void pump(void) {
    MSG msg = {};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
}

static void settle(DWORD ms) {
    for (ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end;) {
        pump();
    }
}

static LRESULT CALLBACK child_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_TEST_SHOW) {
        ShowWindow(hwnd, (int)wparam);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static int child_main(void) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc = { .lpfnWndProc = child_proc, .hInstance = GetModuleHandleW(nullptr),
                     .hbrBackground = (HBRUSH)(COLOR_WINDOW + 1), .lpszClassName = CHILD_CLASS };
    RegisterClassW(&wc);
    const wchar_t *titles[] = { L"wmstack-event-under", L"wmstack-event-top" };
    for (size_t i = 0; i < 2; i++) {
        CreateWindowExW(0, CHILD_CLASS, titles[i], WS_OVERLAPPEDWINDOW | WS_VISIBLE, 200, 200, 500, 350,
                        nullptr, nullptr, wc.hInstance, nullptr);
    }
    UINT_PTR expiry = SetTimer(nullptr, 0, 60000, nullptr); // Never outlive a crashed parent for long
    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0 &&
           !(msg.message == WM_TIMER && msg.hwnd == nullptr && msg.wParam == expiry)) {
        DispatchMessageW(&msg);
    }
    return 0;
}

static HWND find_child(const wchar_t *title) {
    HWND hwnd = nullptr;
    WAIT_FOR((hwnd = FindWindowW(CHILD_CLASS, title)) != nullptr && IsWindowVisible(hwnd));
    return hwnd;
}

static bool tiled(HWND hwnd) {
    return zones_find_window(hwnd, nullptr, nullptr, nullptr);
}

static bool border_visible(void) {
    HWND border = nullptr;
    while ((border = FindWindowExW(nullptr, border, L"WMStackSelectionBorderClass", nullptr)) != nullptr) {
        DWORD pid = 0;
        GetWindowThreadProcessId(border, &pid);
        if (pid == GetCurrentProcessId()) {
            return IsWindowVisible(border) != 0;
        }
    }
    return false;
}

static void focus(HWND hwnd) {
    HWND  fg  = GetForegroundWindow();
    DWORD tid = (fg != nullptr) ? GetWindowThreadProcessId(fg, nullptr) : 0;
    bool attached = tid != 0 && tid != GetCurrentThreadId() && AttachThreadInput(GetCurrentThreadId(), tid, TRUE);
    SetForegroundWindow(hwnd);
    if (attached) {
        AttachThreadInput(GetCurrentThreadId(), tid, FALSE);
    }
    WAIT_FOR(GetForegroundWindow() == hwnd);
}

int main(int argc, char *argv[]) {
    if (argc > 1 && strcmp(argv[1], "child") == 0) {
        return child_main();
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    static WMStackConfig cfg = {};
    config_set_defaults(&cfg);
    cfg.virtual_desktops = false;
    cfg.auto_arrange     = false; // Never touch the user's own windows
    cfg.auto_tile_new    = false;
    cfg.remember_layouts = false;
    memset(cfg.keybindings, 0, sizeof(cfg.keybindings));
    config_set_current(&cfg);

    zones_init();
    CHECK(overlay_init(GetModuleHandleW(nullptr)));
    zones_apply_config(&cfg, true);
    CHECK(atexit(stop_child) == 0);
    CHECK(atexit(restore_all_windows) == 0);
    CHECK(hooks_init(false, VK_SHIFT));

    wchar_t exe[MAX_PATH] = {}, cmd[MAX_PATH + 16] = {};
    CHECK(GetModuleFileNameW(nullptr, exe, MAX_PATH) > 0);
    swprintf(cmd, MAX_PATH + 16, L"\"%ls\" child", exe);
    STARTUPINFOW si = { .cb = sizeof(si) };
    PROCESS_INFORMATION pi = {};
    CHECK(CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi));
    CloseHandle(pi.hThread);
    g_child = pi.hProcess;

    HWND under = find_child(L"wmstack-event-under");
    HWND top   = find_child(L"wmstack-event-top");
    HMONITOR hmon = MonitorFromPoint((POINT){}, MONITOR_DEFAULTTOPRIMARY);
    zones_set_layout(hmon, LAYOUT_SPLIT_50_50);
    zones_add_window(hmon, 0, under);
    zones_add_window(hmon, 0, top);
    CHECK(!IsWindowVisible(under) && IsWindowVisible(top));
    settle(300); // The hide event of WMStack's own SW_HIDE must not detach anything
    CHECK(tiled(under) && tiled(top) && !IsWindowVisible(under));
    puts("PASS WMStack's own hiding is not mistaken for the app's");

    PostMessageW(top, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    WAIT_FOR(!tiled(top) && IsWindowVisible(under));
    PostMessageW(top, WM_SYSCOMMAND, SC_RESTORE, 0);
    WAIT_FOR(tiled(top) && !IsWindowVisible(under));
    puts("PASS minimize reveals the next window and restore returns to the stack");

    PostMessageW(top, WM_TEST_SHOW, SW_HIDE, 0);
    WAIT_FOR(!tiled(top) && IsWindowVisible(under));
    PostMessageW(top, WM_TEST_SHOW, SW_SHOW, 0);
    WAIT_FOR(tiled(top) && !IsWindowVisible(under));
    puts("PASS closing to the tray reveals the next window and reopening returns to the stack");

    focus(top);
    WAIT_FOR(border_visible());
    PostMessageW(top, WM_TEST_SHOW, SW_MAXIMIZE, 0);
    WAIT_FOR(!border_visible());
    PostMessageW(top, WM_TEST_SHOW, SW_RESTORE, 0);
    WAIT_FOR(border_visible());
    zones_toggle_fullscreen(top);
    WAIT_FOR(!border_visible());
    zones_toggle_fullscreen(top);
    WAIT_FOR(border_visible());
    puts("PASS the border hides while its window is maximized or fullscreen");

    hooks_shutdown();
    overlay_shutdown();
    zones_shutdown();
    puts("PASS all live window event tests");
    return 0;
}