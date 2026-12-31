// End-to-end checks of the real wmstack.exe: recovery after it is killed or crashes, and monitors
// with different scaling, including one that is unplugged.
//
//   live_app <wmstack.exe> recovery
//   live_app <wmstack.exe> displays     Turns one monitor off for a few seconds and moves the mouse
//   live_app <wmstack.exe> tiling       Moves the mouse
//   live_app <wmstack.exe> session      Quits, kills and starts WMStack again; closes and reopens windows
//
// WMStack runs with its own config and %APPDATA% and only tiles the windows of this test.
#include "../src/ipc.h"

#include <dwmapi.h>
#include <math.h>
#include <shellscalingapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const wchar_t *OWNER_CLASS = L"WMStackLiveTestOwner";
constexpr UINT  WM_TEST_HANG = WM_APP + 1; // wparam: milliseconds without answering messages
constexpr UINT  WM_TEST_LEAST = WM_APP + 2; // wparam: smallest width that the windows allow from now on
constexpr DWORD HANG_MS      = 9000;
constexpr size_t MAX_OWNERS  = 8;

static const char *TEST_CONFIG =
    "[general]\n"
    "default_layout = \"split_50_50\"\n"
    "auto_arrange = false\n" // Never touch the user's own windows
    "auto_tile_new = false\n"
    "remember_layouts = false\n"
    "animations = false\n"
    "drag_modifier = \"ctrl\"\n" // PowerToys FancyZones reacts to Shift by default
    "[spacing]\n"
    "zone_gap_px = 0\n"
    "[selection_border]\n"
    "enabled = false\n"
    "[[rules]]\n"
    "class = \"WMStackLiveTestOwner\"\n"
    "zone = 1\n"
    "[keybindings]\n"
    "send_to_next_monitor = \"Ctrl+F13\"\n"
    "send_to_prev_monitor = \"Ctrl+F14\"\n"
    "toggle_always_on_top = \"Ctrl+F15\"\n"
    "toggle_maximize = \"Ctrl+F16\"\n"
    "minimize_window = \"Ctrl+F17\"\n"
    "close_window = \"Ctrl+F18\"\n"
    "toggle_title_bar = \"Ctrl+F19\"\n"
    "workspace_1 = \"Ctrl+F20\"\n"
    "workspace_2 = \"Ctrl+F21\"\n"
    "send_to_workspace_2 = \"Ctrl+F22\"\n"
    "last_workspace = \"Ctrl+F23\"\n";

typedef struct {
    BOOL  arranging, dock_moving, snap_sizing;
} Snap;

typedef struct {
    HANDLE process;
    size_t count;
    HWND   hwnd[4];
} Owner;

static wchar_t g_app_path[MAX_PATH];
static wchar_t g_dir[MAX_PATH], g_config[MAX_PATH], g_journal[MAX_PATH], g_bars[MAX_PATH], g_session[MAX_PATH];
static HANDLE  g_app;
static Owner   g_owners[MAX_OWNERS];
static size_t  g_owner_count;
static Snap    g_snap;
static bool    g_snap_saved, g_mouse_down, g_modifier_down;
static int     g_failures;

static DISPLAYCONFIG_PATH_INFO g_paths[16];
static DISPLAYCONFIG_MODE_INFO g_modes[32];
static UINT32 g_path_count, g_mode_count;
static bool   g_detached;

#define REQUIRE(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "ABORT line %d: %s (Win32 %lu)\n", __LINE__, #expr, GetLastError()); \
        exit(1); \
    } \
} while (0)

static bool report(bool ok, const char *what) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    g_failures += !ok;
    return ok;
}

static void settle(DWORD ms) {
    for (ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end;) {
        MSG msg = {};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            DispatchMessageW(&msg);
        }
        Sleep(10);
    }
}

#define WAIT_MS(expr, ms) ({ \
    ULONGLONG end_ = GetTickCount64() + (ms); \
    bool ok_ = false; \
    while (!(ok_ = (expr)) && GetTickCount64() < end_) settle(20); \
    ok_; \
})
#define WAIT(expr) WAIT_MS(expr, 5000)

// ---------------------------------------------------------------- Windows of another program

static LRESULT CALLBACK owner_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_TEST_HANG) {
        Sleep((DWORD)wparam);
        return 0;
    }
    static LONG least = 0;
    if (msg == WM_TEST_LEAST) {
        least = (LONG)wparam;
        return 0;
    }
    if (msg == WM_GETMINMAXINFO && least > 0) {
        ((MINMAXINFO *)lparam)->ptMinTrackSize.x = least;
        return 0;
    }
    if (msg == WM_DPICHANGED) { // As Windows asks of every per-monitor DPI aware app
        const RECT *rc = (const RECT *)lparam;
        SetWindowPos(hwnd, nullptr, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static void owner_title(wchar_t *out, size_t cap, const char *name, size_t i) {
    swprintf(out, cap, L"wmstack-live-%hs-%zu", name, i);
}

static int owner_main(char *argv[]) {
    WNDCLASSW wc = { .lpfnWndProc = owner_proc, .hInstance = GetModuleHandleW(nullptr),
                     .hbrBackground = (HBRUSH)(COLOR_WINDOW + 1), .lpszClassName = OWNER_CLASS };
    RegisterClassW(&wc);
    int count = atoi(argv[3]), x = atoi(argv[4]), y = atoi(argv[5]);
    for (int i = 0; i < count; i++) {
        wchar_t title[64] = {};
        owner_title(title, 64, argv[2], (size_t)i);
        CreateWindowExW(0, OWNER_CLASS, title, WS_OVERLAPPEDWINDOW | WS_VISIBLE, x + 40 * i, y + 40 * i, 500, 350,
                        nullptr, nullptr, wc.hInstance, nullptr);
    }
    UINT_PTR expiry = SetTimer(nullptr, 0, 120000, nullptr); // Never outlive a crashed test for long
    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0 &&
           !(msg.message == WM_TIMER && msg.hwnd == nullptr && msg.wParam == expiry)) {
        DispatchMessageW(&msg);
    }
    return 0;
}

static HANDLE launch(wchar_t *cmd) {
    STARTUPINFOW si = { .cb = sizeof(si) };
    PROCESS_INFORMATION pi = {};
    REQUIRE(CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi));
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static Owner *start_owner(const char *name, size_t count, int x, int y) {
    REQUIRE(g_owner_count < MAX_OWNERS && count <= 4);
    wchar_t self[MAX_PATH] = {}, cmd[MAX_PATH + 80] = {};
    REQUIRE(GetModuleFileNameW(nullptr, self, MAX_PATH) > 0);
    swprintf(cmd, MAX_PATH + 80, L"\"%ls\" owner %hs %zu %d %d", self, name, count, x, y);
    Owner *owner   = &g_owners[g_owner_count++];
    owner->process = launch(cmd);
    owner->count   = count;
    for (size_t i = 0; i < count; i++) {
        wchar_t title[64] = {};
        owner_title(title, 64, name, i);
        REQUIRE(WAIT((owner->hwnd[i] = FindWindowW(OWNER_CLASS, title)) != nullptr));
    }
    return owner;
}

static void stop_owners(void) {
    for (size_t i = 0; i < g_owner_count; i++) {
        TerminateProcess(g_owners[i].process, 0);
        WaitForSingleObject(g_owners[i].process, 2000);
        CloseHandle(g_owners[i].process);
    }
    g_owner_count = 0;
}

static size_t visible(const Owner *owner) {
    size_t n = 0;
    for (size_t i = 0; i < owner->count; i++) {
        n += IsWindowVisible(owner->hwnd[i]) != 0;
    }
    return n;
}

// ---------------------------------------------------------------- WMStack

static bool wmstack_running(void) {
    HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\WMStackSingleInstanceMutex");
    if (mutex != nullptr) {
        CloseHandle(mutex);
    }
    return mutex != nullptr;
}

static bool send(const char *cmd, const char *arg, HWND hwnd, char *reply, size_t cap) {
    wchar_t name[64] = {};
    ipc_get_pipe_name(name, 64);
    char   payload[512] = {};
    size_t pos = (size_t)snprintf(payload, sizeof(payload), "{\"cmd\":\"%s\",\"arg\":", cmd);
    pos = ipc_json_append_escaped(payload, sizeof(payload), pos, arg);
    if (hwnd != nullptr) {
        pos += (size_t)snprintf(payload + pos, sizeof(payload) - pos, ",\"window\":%u", (unsigned)(uintptr_t)hwnd);
    }
    snprintf(payload + pos, sizeof(payload) - pos, "}\n");

    AllowSetForegroundWindow(ASFW_ANY);
    HANDLE pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    for (int i = 0; i < 20 && pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY; i++) { // Others use it too, such as status bars
        WaitNamedPipeW(name, 100);
        pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD  done  = 0;
    size_t total = 0;
    bool   ok    = WriteFile(pipe, payload, (DWORD)strlen(payload), &done, nullptr) != 0;
    while (ok && total + 1 < cap && memchr(reply, '\n', total) == nullptr &&
           ReadFile(pipe, reply + total, (DWORD)(cap - 1 - total), &done, nullptr) && done > 0) {
        total += done;
    }
    reply[total] = '\0';
    CloseHandle(pipe);
    return total > 0;
}

static bool command(const char *cmd, const char *arg) {
    char reply[8192] = {};
    return send(cmd, arg, nullptr, reply, sizeof(reply)) && strstr(reply, "\"ok\":true") != nullptr;
}

static bool moves(const char *cmd, const char *arg, HWND hwnd) {
    char reply[8192] = {};
    return send(cmd, arg, hwnd, reply, sizeof(reply)) && strstr(reply, "\"moved\":true") != nullptr;
}

static bool caption(HWND hwnd) {
    return (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION;
}

static bool hide_title_bar(HWND hwnd) {
    char reply[8192] = {};
    return caption(hwnd) && send("title_bar", "", hwnd, reply, sizeof(reply)) &&
           strstr(reply, "\"ok\":true") != nullptr && !caption(hwnd);
}

static bool all_captions(const Owner *owner) {
    size_t n = 0;
    for (size_t i = 0; i < owner->count; i++) {
        n += caption(owner->hwnd[i]);
    }
    return n == owner->count;
}

static bool answers(void) {
    char reply[8192] = {};
    return send("query", "", nullptr, reply, sizeof(reply)) && strstr(reply, "\"monitors\"") != nullptr;
}

// Zones on `device`, or 0 if WMStack does not list it
static size_t zone_count(const char *device) {
    char reply[8192] = {}, key[128] = {};
    ipc_json_append_escaped(key, sizeof(key), 0, device);
    if (!send("query", "", nullptr, reply, sizeof(reply))) {
        return 0;
    }
    const char *p = strstr(reply, key);
    const char *next = p != nullptr ? strstr(p + 1, "{\"device\"") : nullptr;
    size_t n = 0;
    while (p != nullptr && (p = strstr(p, "{\"count\"")) != nullptr && (next == nullptr || p < next)) {
        n++;
        p++;
    }
    return n;
}

static void start_app(void) {
    wchar_t cmd[2 * MAX_PATH + 32] = {};
    swprintf(cmd, 2 * MAX_PATH + 32, L"\"%ls\" --config \"%ls\"", g_app_path, g_config);
    g_app = launch(cmd);
}

static bool app_exited(DWORD ms) {
    if (WaitForSingleObject(g_app, ms) != WAIT_OBJECT_0) {
        return false;
    }
    CloseHandle(g_app);
    g_app = nullptr;
    return true;
}

static void kill_app(void) { // As from Task Manager
    REQUIRE(TerminateProcess(g_app, 1));
    REQUIRE(app_exited(5000));
}

static Snap read_snap(void) {
    Snap s = {};
    SystemParametersInfoW(SPI_GETWINARRANGING, 0, &s.arranging, 0);
    SystemParametersInfoW(SPI_GETDOCKMOVING, 0, &s.dock_moving, 0);
    SystemParametersInfoW(SPI_GETSNAPSIZING, 0, &s.snap_sizing, 0);
    return s;
}

static bool snap_is_original(void) {
    Snap s = read_snap();
    return s.arranging == g_snap.arranging && s.dock_moving == g_snap.dock_moving &&
           s.snap_sizing == g_snap.snap_sizing;
}

static void restore_snap(void) {
    if (g_snap_saved && !snap_is_original()) {
        SystemParametersInfoW(SPI_SETWINARRANGING, (UINT)g_snap.arranging, nullptr, 0);
        SystemParametersInfoW(SPI_SETDOCKMOVING, (UINT)g_snap.dock_moving, nullptr, 0);
        SystemParametersInfoW(SPI_SETSNAPSIZING, (UINT)g_snap.snap_sizing, nullptr, 0);
    }
}

static bool file_exists(const wchar_t *path) {
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

// TEST_CONFIG with `general` added to its [general] table, such as a restore_session line
static void write_config(const char *general) {
    const char *rest = strstr(TEST_CONFIG, "[general]\n");
    REQUIRE(rest != nullptr);
    rest += strlen("[general]\n");
    char text[4096] = {};
    snprintf(text, sizeof(text), "[general]\n%s%s", general, rest);
    HANDLE f = CreateFileW(g_config, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    REQUIRE(f != INVALID_HANDLE_VALUE);
    REQUIRE(WriteFile(f, text, (DWORD)strlen(text), &written, nullptr));
    CloseHandle(f);
}

// Where WMStack says a window is, from `query`
typedef struct {
    int  workspace;
    int  zone;
    bool hidden;
    bool floating;
} Place;

static char g_query[256 * 1024];

static bool read_places(HWND *windows, size_t count, Place *out) {
    if (!send("query", "", nullptr, g_query, sizeof(g_query))) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        char key[48] = {};
        snprintf(key, sizeof(key), "{\"id\":%u,", (unsigned)(uintptr_t)windows[i]);
        const char *p   = strstr(g_query, key);
        const char *end = p != nullptr ? strstr(p, "\"title_bar_hidden\"") : nullptr;
        const char *w = p != nullptr ? strstr(p, "\"workspace\":") : nullptr, *z = p != nullptr ? strstr(p, "\"zone\":") : nullptr;
        const char *h = p != nullptr ? strstr(p, "\"hidden\":") : nullptr, *f = p != nullptr ? strstr(p, "\"floating\":") : nullptr;
        if (end == nullptr || w == nullptr || z == nullptr || h == nullptr || f == nullptr || w > end || z > end ||
            h > end || f > end) {
            return false;
        }
        out[i] = (Place){ atoi(w + 12), atoi(z + 7), strncmp(h + 9, "true", 4) == 0, strncmp(f + 11, "true", 4) == 0 };
    }
    return true;
}

static bool places_are(HWND *windows, size_t count, const Place *want) {
    Place now[16] = {};
    if (count > 16 || !read_places(windows, count, now)) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        if (now[i].workspace != want[i].workspace || now[i].zone != want[i].zone || now[i].hidden != want[i].hidden ||
            now[i].floating != want[i].floating) {
            return false;
        }
    }
    return true;
}

static void show_places(HWND *windows, size_t count, const Place *want) {
    Place now[16] = {};
    if (count <= 16 && read_places(windows, count, now)) {
        for (size_t i = 0; i < count; i++) {
            printf("INFO window %zu: workspace %d zone %d hidden %d floating %d, wanted %d %d %d %d\n", i, now[i].workspace,
                   now[i].zone, now[i].hidden, now[i].floating, want[i].workspace, want[i].zone, want[i].hidden,
                   want[i].floating);
        }
    }
}

static bool check_places(HWND *windows, size_t count, const Place *want, const char *what) {
    bool ok = report(WAIT(places_are(windows, count, want)), what);
    if (!ok) {
        show_places(windows, count, want);
    }
    return ok;
}

// session.toml is written about 2 s after the last change
static void wait_for_session_save(void) {
    REQUIRE(WAIT(file_exists(g_session)));
    settle(2600);
}

// ---------------------------------------------------------------- Recovery

static void test_killed(void) {
    start_app();
    REQUIRE(WAIT(answers()));
    Owner *a = start_owner("a", 3, 200, 200);
    REQUIRE(WAIT(visible(a) == 1 && file_exists(g_journal)));
    REQUIRE(hide_title_bar(a->hwnd[0]) && hide_title_bar(a->hwnd[2])); // One hidden in the stack, one not

    kill_app();
    settle(200);
    report(!all_captions(a) && file_exists(g_bars), "and two without a title bar, with a journal too");
    report(visible(a) == 1 && file_exists(g_journal), "killing WMStack leaves two windows hidden and a journal");

    start_app();
    report(WAIT(visible(a) == 3), "the next start shows them again");
    REQUIRE(WAIT(answers()));
    report(WAIT(!file_exists(g_journal)), "and removes the journal");
    report(WAIT(all_captions(a) && !file_exists(g_bars)), "their title bars are back as well");
    report(command("quit", "") && app_exited(5000), "WMStack quits");
    report(WAIT(snap_is_original()), "quitting after a kill and restart turns Windows Snap back on");
    restore_snap();
    stop_owners();
}

static void test_killed_with_hung_app(void) {
    start_app();
    REQUIRE(WAIT(answers()));
    Owner *hung = start_owner("hung", 1, 200, 200);
    settle(400); // Tiled first, so it is also recovered first
    Owner *b = start_owner("b", 2, 200, 200);
    REQUIRE(WAIT(visible(hung) == 0 && visible(b) == 1));

    REQUIRE(hide_title_bar(hung->hwnd[0]) && hide_title_bar(b->hwnd[0]));

    PostMessageW(hung->hwnd[0], WM_TEST_HANG, HANG_MS, 0);
    ULONGLONG hung_until = GetTickCount64() + HANG_MS;
    settle(100);
    kill_app();
    start_app();
    bool shown = WAIT_MS(visible(b) == 2, 3000);
    bool alive = WAIT_MS(answers(), 1500);
    bool in_time = GetTickCount64() < hung_until;
    report(all_captions(b) && in_time, "their title bars are back while an app does not respond");
    report(shown && in_time, "an app that does not respond does not hold up the other windows");
    report(alive && in_time, "or the start of WMStack");
    report(WAIT_MS(visible(hung) == 1, HANG_MS + 3000), "its own window comes back once it responds");
    report(WAIT(all_captions(hung) && !file_exists(g_bars)), "and so does its title bar");
    REQUIRE(WAIT(answers()));

    // The same when quitting: the hidden window belongs to an app that does not respond
    Owner *c = start_owner("c", 1, 200, 200);
    Owner *d = start_owner("d", 1, 200, 200);
    REQUIRE(WAIT(visible(c) + visible(d) == 1));
    Owner *hidden = visible(c) == 0 ? c : d;
    PostMessageW(hidden->hwnd[0], WM_TEST_HANG, 6000, 0);
    settle(100);
    report(command("quit", "") && app_exited(3000), "nor does it hold up quitting");
    report(WAIT_MS(visible(hidden) == 1, 9000), "and its window is shown once it responds");
    if (g_app != nullptr) {
        REQUIRE(app_exited(10000));
    }
    restore_snap();
    stop_owners();
}

static bool all_hidden(const Owner *owner) {
    return visible(owner) == 0;
}

// With restore_session, the windows that the next start shows go back into their stack as well
static void test_killed_puts_back(void) {
    DeleteFileW(g_session);
    write_config("restore_session = \"running\"\n");
    start_app();
    REQUIRE(WAIT(answers()));
    Owner *a = start_owner("rk", 3, 200, 200);
    REQUIRE(WAIT(visible(a) == 1));
    Place before[4] = {};
    REQUIRE(read_places(a->hwnd, 3, before));
    wait_for_session_save();
    kill_app();
    settle(200);
    REQUIRE(visible(a) == 1 && file_exists(g_journal));
    start_app();
    REQUIRE(WAIT(answers()));
    check_places(a->hwnd, 3, before, "after a kill, the next start shows the hidden windows and puts them back in their stack");
    report(visible(a) == 1, "with one of them in front");
    report(command("quit", "") && app_exited(5000), "WMStack quits");
    restore_snap();
    stop_owners();
    write_config("");
}

// Every window is hidden, some on a workspace that is not shown and the rest in a stack
static void test_workspaces_recover(void) {
    start_app();
    REQUIRE(WAIT(answers()));
    Owner *a = start_owner("ws", 3, 200, 200);
    REQUIRE(WAIT(visible(a) == 1));
    report(command("workspace", "primary:2") && WAIT(all_hidden(a)), "switching hides every window of the workspace");
    Owner *b = start_owner("two", 2, 200, 200);
    REQUIRE(WAIT(visible(b) == 1));
    report(command("workspace", "primary:3") && WAIT(all_hidden(a) && all_hidden(b)), "on a third one as well");
    kill_app();
    settle(200);
    report(all_hidden(a) && all_hidden(b) && file_exists(g_journal), "killing WMStack leaves five windows hidden");
    start_app();
    report(WAIT(visible(a) == 3 && visible(b) == 2), "the next start shows the windows of all workspaces");
    REQUIRE(WAIT(answers()));
    report(WAIT(!file_exists(g_journal)), "and removes the journal");
    stop_owners();

    a = start_owner("ws2", 2, 200, 200);
    REQUIRE(WAIT(visible(a) == 1));
    REQUIRE(command("workspace", "primary:2") && WAIT(all_hidden(a)));
    HANDLE thread = CreateRemoteThread(g_app, nullptr, 0, (LPTHREAD_START_ROUTINE)(uintptr_t)0x10, nullptr, 0, nullptr);
    REQUIRE(thread != nullptr);
    CloseHandle(thread);
    report(WAIT_MS(visible(a) == 2, 8000), "a crash shows the windows of other workspaces");
    if (!app_exited(3000)) {
        kill_app();
    }
    restore_snap();
    stop_owners();

    start_app();
    REQUIRE(WAIT(answers()));
    Owner *hung = start_owner("wshung", 1, 200, 200);
    REQUIRE(WAIT(visible(hung) == 1));
    settle(400);
    b = start_owner("ws3", 1, 200, 200);
    REQUIRE(WAIT(visible(b) == 1 && all_hidden(hung)));
    PostMessageW(hung->hwnd[0], WM_TEST_HANG, 6000, 0);
    settle(100);
    ULONGLONG start = GetTickCount64();
    report(command("workspace", "primary:2") && WAIT_MS(all_hidden(b), 3000) && GetTickCount64() - start < 3000,
           "an app that does not respond does not hold up switching");
    report(command("quit", "") && app_exited(5000), "nor quitting");
    report(WAIT_MS(visible(b) == 1 && visible(hung) == 1, 9000), "and every window is shown");
    if (g_app != nullptr) {
        REQUIRE(app_exited(10000));
    }
    restore_snap();
    stop_owners();
}

static void test_crash(void) {
    start_app();
    REQUIRE(WAIT(answers()));
    Owner *a = start_owner("crash", 3, 200, 200);
    REQUIRE(WAIT(visible(a) == 1));
    REQUIRE(hide_title_bar(a->hwnd[0]) && hide_title_bar(a->hwnd[2]));
    // An access violation: a thread of WMStack that starts at an address without code
    HANDLE thread = CreateRemoteThread(g_app, nullptr, 0, (LPTHREAD_START_ROUTINE)(uintptr_t)0x10, nullptr, 0, nullptr);
    REQUIRE(thread != nullptr);
    CloseHandle(thread);
    report(WAIT_MS(visible(a) == 3, 8000), "a crash shows the hidden windows without a restart");
    report(WAIT(all_captions(a) && !file_exists(g_bars)), "and brings the title bars back");
    report(WAIT(snap_is_original()), "and turns Windows Snap back on");
    if (!app_exited(3000)) {
        kill_app(); // Held by Windows Error Reporting
    }
    restore_snap();
    stop_owners();
}

// ---------------------------------------------------------------- Session restore

// WMStack tiles a new window a moment after it opens; before that it can neither be moved nor float
static bool all_tiled(Owner *owner) {
    Place now[4] = {};
    bool  ok = read_places(owner->hwnd, owner->count, now);
    for (size_t i = 0; ok && i < owner->count; i++) {
        ok = now[i].zone == 1;
    }
    return ok;
}

// Stacks in two zones, a window on another workspace and a floating one
static size_t build_session(Owner **out_a, Owner **out_b, Owner **out_c, HWND *windows) {
    Owner *a = start_owner("sa", 3, 200, 200); // The rule puts them in zone 1
    REQUIRE(WAIT(all_tiled(a) && visible(a) == 1));
    REQUIRE(moves("snap", "2", a->hwnd[0]));
    Owner *b = start_owner("sb", 2, 260, 260);
    REQUIRE(WAIT(all_tiled(b) && visible(b) == 1));
    REQUIRE(moves("send_to_workspace", "2", b->hwnd[1]) && WAIT(!IsWindowVisible(b->hwnd[1]))); // The front one
    Owner *c = start_owner("sc", 1, 320, 320);
    REQUIRE(WAIT(all_tiled(c)));
    char reply[8192] = {};
    REQUIRE(send("float", "", c->hwnd[0], reply, sizeof(reply)) && strstr(reply, "\"ok\":true") != nullptr);
    *out_a = a;
    *out_b = b;
    *out_c = c;
    HWND all[] = { a->hwnd[0], a->hwnd[1], a->hwnd[2], b->hwnd[0], b->hwnd[1], c->hwnd[0] };
    memcpy(windows, all, sizeof(all));
    return sizeof(all) / sizeof(all[0]);
}

static void test_session(void) {
    DeleteFileW(g_session);
    write_config("restore_session = \"running\"\n");
    start_app();
    REQUIRE(WAIT(answers()));
    Owner *a = nullptr, *b = nullptr, *c = nullptr;
    HWND   windows[8] = {};
    size_t count = build_session(&a, &b, &c, windows);
    Place  before[8] = {};
    REQUIRE(read_places(windows, count, before));
    REQUIRE(before[4].workspace == 2 && before[5].floating);
    wait_for_session_save();

    report(command("quit", "") && app_exited(5000), "WMStack quits");
    report(WAIT(IsWindowVisible(b->hwnd[1])), "quitting shows the window of the other workspace");
    start_app();
    REQUIRE(WAIT(answers()));
    check_places(windows, count, before, "after quitting and starting again, every window is in its zone, stack and workspace");

    kill_app();
    settle(200);
    start_app();
    REQUIRE(WAIT(answers()));
    check_places(windows, count, before, "the same after WMStack was ended in Task Manager, from the last save");
    report(command("workspace", "primary:2") && WAIT(IsWindowVisible(b->hwnd[1])), "the other workspace shows its window");
    REQUIRE(command("workspace", "primary:1") && WAIT(!IsWindowVisible(b->hwnd[1])));

    report(command("session", "forget") && WAIT(!file_exists(g_session)), "session forget deletes session.toml");
    report(command("quit", "") && app_exited(5000) && !file_exists(g_session), "and quitting does not write it again");
    restore_snap();
    stop_owners();

    // The apps are gone and open their windows again, as after a sign-out
    write_config("restore_session = \"reopened\"\nrestore_session_wait = 6\n");
    start_app();
    REQUIRE(WAIT(answers()));
    count = build_session(&a, &b, &c, windows);
    REQUIRE(read_places(windows, count, before));
    report(command("session", "save") && file_exists(g_session), "session save writes session.toml");
    report(command("quit", "") && app_exited(5000), "WMStack quits");
    restore_snap();
    stop_owners();
    start_app();
    REQUIRE(WAIT(answers()));
    Owner *a2 = start_owner("sa", 3, 600, 200);
    Place placed[3] = {}; // The last window to open is in front, so one program after the other
    REQUIRE(WAIT(read_places(a2->hwnd, 3, placed) && placed[0].zone > 0 && placed[1].zone > 0 && placed[2].zone > 0));
    Owner *b2 = start_owner("sb", 2, 660, 260);
    HWND again[] = { a2->hwnd[0], a2->hwnd[1], a2->hwnd[2], b2->hwnd[0], b2->hwnd[1] };
    check_places(again, 5, before, "reopened windows go back to their zones and workspace, told apart by their titles");
    settle(6500); // restore_session_wait; the floating window's place is still waiting
    Owner *late = start_owner("late", 1, 700, 300);
    Place tiled[1] = { { 1, 1, false, false } };
    check_places(late->hwnd, 1, tiled, "a window opened after the wait is tiled as any new one");
    report(command("quit", "") && app_exited(5000), "WMStack quits");
    restore_snap();
    stop_owners();
    write_config("");
}

// ---------------------------------------------------------------- Several monitors

typedef struct {
    HMONITOR handle;
    RECT     work;
    UINT     dpi;
    bool     primary;
    char     device[64];
} Screen;

typedef struct {
    Screen at[8];
    size_t count;
} Screens;

static BOOL CALLBACK add_screen(HMONITOR hmon, [[maybe_unused]] HDC dc, [[maybe_unused]] LPRECT rc, LPARAM lparam) {
    Screens *s = (Screens *)lparam;
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    if (s->count < 8 && GetMonitorInfoW(hmon, (MONITORINFO *)&mi)) {
        Screen *m = &s->at[s->count++];
        UINT dpi_y = 0;
        *m = (Screen){ .handle = hmon, .work = mi.rcWork, .primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0 };
        GetDpiForMonitor(hmon, MDT_EFFECTIVE_DPI, &m->dpi, &dpi_y);
        WideCharToMultiByte(CP_UTF8, 0, mi.szDevice, -1, m->device, sizeof(m->device), nullptr, nullptr);
    }
    return TRUE;
}

static Screens get_screens(void) {
    Screens s = {};
    EnumDisplayMonitors(nullptr, nullptr, add_screen, (LPARAM)&s);
    return s;
}

// After a monitor was turned on, a status bar takes a second to reserve its space again
static void wait_for_steady_screens(void) {
    Screens   last  = get_screens();
    ULONGLONG since = GetTickCount64(), end = since + 15000;
    while (GetTickCount64() - since < 1500 && GetTickCount64() < end) {
        settle(50);
        Screens now  = get_screens();
        bool    same = now.count == last.count;
        for (size_t i = 0; same && i < now.count; i++) {
            same = EqualRect(&now.at[i].work, &last.at[i].work);
        }
        if (!same) {
            last  = now;
            since = GetTickCount64();
        }
    }
}

static bool find_screens(Screen *primary, Screen *other) {
    Screens s = get_screens();
    bool have_primary = false, have_other = false;
    for (size_t i = 0; i < s.count; i++) {
        if (s.at[i].primary) {
            *primary     = s.at[i];
            have_primary = true;
        } else {
            *other     = s.at[i];
            have_other = true;
        }
    }
    return have_primary && have_other;
}

// The visible frame fills x0..x1 (fractions of the width) of the work area
static bool fits(HWND hwnd, const Screen *m, double x0, double x1) {
    RECT rc = {};
    double w = (double)(m->work.right - m->work.left);
    LONG left = m->work.left + (LONG)llround(w * x0), right = m->work.left + (LONG)llround(w * x1);
    return IsWindowVisible(hwnd) &&
           SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc))) &&
           labs(rc.left - left) <= 2 && labs(rc.right - right) <= 2 &&
           labs(rc.top - m->work.top) <= 2 && labs(rc.bottom - m->work.bottom) <= 2;
}

static bool fits_zone(HWND hwnd, const Screen *m, int zone) { // Of the 50/50 split, from 1
    return fits(hwnd, m, (zone - 1) * 0.5, zone * 0.5);
}

static void show_misfit(HWND hwnd, const Screen *m) {
    RECT rc = {};
    DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc));
    printf("     frame %ld,%ld,%ld,%ld visible=%d; work area %ld,%ld,%ld,%ld at %u DPI\n", rc.left, rc.top, rc.right,
           rc.bottom, IsWindowVisible(hwnd), m->work.left, m->work.top, m->work.right, m->work.bottom, m->dpi);
}

static void key(WORD vk, bool down) {
    INPUT in = { .type = INPUT_KEYBOARD, .ki = { .wVk = vk, .dwFlags = down ? 0 : KEYEVENTF_KEYUP } };
    SendInput(1, &in, sizeof(in));
    if (vk == VK_CONTROL) {
        g_modifier_down = down;
    }
}

static void button(bool down) {
    INPUT in = { .type = INPUT_MOUSE, .mi = { .dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP } };
    SendInput(1, &in, sizeof(in));
    g_mouse_down = down;
}

static void move_mouse(LONG x, LONG y) {
    double vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    double vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    INPUT in = { .type = INPUT_MOUSE,
                 .mi = { .dx = (LONG)ceil((x - vx) * 65536.0 / vw), .dy = (LONG)ceil((y - vy) * 65536.0 / vh),
                         .dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK } };
    SendInput(1, &in, sizeof(in));
}

static bool focus(HWND hwnd) {
    key(0xFF, true); // Windows gives the focus only to the process that had the last input
    key(0xFF, false);
    SetForegroundWindow(hwnd);
    return WAIT(GetForegroundWindow() == hwnd);
}

static POINT zone_center(const Screen *m, int zone) {
    LONG w = m->work.right - m->work.left;
    return (POINT){ m->work.left + w * (2 * zone - 1) / 4, (m->work.top + m->work.bottom) / 2 };
}

static bool snap_to(HWND hwnd, const Screen *m, int zone) {
    char arg[8] = {};
    snprintf(arg, sizeof(arg), "%d", zone);
    return focus(hwnd) && command("snap", arg) && WAIT(fits_zone(hwnd, m, zone));
}

static void modifier_drag(HWND hwnd, POINT to) {
    REQUIRE(focus(hwnd));
    RECT rc = {};
    REQUIRE(SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc))));
    POINT from = { (rc.left + rc.right) / 2, rc.top + MulDiv(14, (int)GetDpiForWindow(hwnd), 96) };
    move_mouse(from.x, from.y);
    settle(80);
    button(true);
    settle(80);
    key(VK_CONTROL, true);
    for (int i = 1; i <= 25; i++) {
        move_mouse(from.x + (to.x - from.x) * i / 25, from.y + (to.y - from.y) * i / 25);
        settle(15);
    }
    settle(100);
    button(false);
    settle(150);
    key(VK_CONTROL, false);
}

static bool check_fit(HWND hwnd, const Screen *m, int zone, const char *what) {
    bool ok = report(WAIT(fits_zone(hwnd, m, zone)), what);
    if (!ok) {
        show_misfit(hwnd, m);
    }
    return ok;
}

static void test_moving_between(const Screen *p, const Screen *s, HWND pw, HWND sw) {
    bool right = s->work.left >= p->work.right, left = s->work.right <= p->work.left;
    if (!right && !left) {
        puts("SKIP swap: the monitors are not side by side");
    } else {
        int  p_zone = right ? 2 : 1, s_zone = right ? 1 : 2; // The two that meet
        REQUIRE(snap_to(pw, p, p_zone) && snap_to(sw, s, s_zone));
        report(command("swap", right ? "left" : "right"), "swap across monitors is accepted");
        check_fit(sw, p, p_zone, "a window swapped to the primary monitor fits its zone");
        check_fit(pw, s, s_zone, "and the other one fits at the other scaling");
        command("swap", right ? "right" : "left");
        check_fit(pw, p, p_zone, "swapping back fits too (primary)");
        check_fit(sw, s, s_zone, "swapping back fits too (other)");
    }

    modifier_drag(pw, zone_center(s, 2));
    check_fit(pw, s, 2, "a window dragged to the other monitor fits its zone");
    modifier_drag(pw, zone_center(p, 1));
    check_fit(pw, p, 1, "and fits after it is dragged back");
}

static RECT frame_of(HWND hwnd) {
    RECT rc = {};
    DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc));
    return rc;
}

static bool inside(RECT rc, const Screen *m) {
    return rc.left >= m->work.left - 2 && rc.top >= m->work.top - 2 && rc.right <= m->work.right + 2 &&
           rc.bottom <= m->work.bottom + 2;
}

// Expects `pw` in zone 1 of the primary monitor
static void test_sending(const Screen *p, const Screen *s, HWND pw) {
    report(moves("send_to_monitor", s->device, pw), "a tiled window can be sent to a monitor by its name");
    if (!report(WAIT(fits_zone(pw, s, 1) || fits_zone(pw, s, 2)), "and fits a zone there")) {
        show_misfit(pw, s);
    }
    report(!moves("send_to_monitor", s->device, pw), "sending it where it is moves nothing");
    report(moves("send_to_next_monitor", "", pw) && WAIT(fits_zone(pw, p, 1) || fits_zone(pw, p, 2)),
           "the next monitor after the last is the first");

    REQUIRE(focus(pw) && command("float", ""));
    settle(200);
    SetWindowPos(pw, nullptr, p->work.right - 620, p->work.bottom - 420, 600, 400, SWP_NOZORDER | SWP_NOACTIVATE);
    settle(100);
    RECT before = frame_of(pw);
    report(moves("send_to_monitor", "secondary", pw), "a floating window can be sent too");
    settle(200);
    RECT   there = frame_of(pw);
    double scale = (double)s->dpi / p->dpi;
    bool ok = report(inside(there, s) && fabs((there.right - there.left) - (before.right - before.left) * scale) < 40 &&
                     there.right > (s->work.left + s->work.right) / 2 && there.bottom > (s->work.top + s->work.bottom) / 2,
                     "it keeps its size in the other scaling, and its corner");
    if (!ok) {
        show_misfit(pw, s);
    }
    PostMessageW(pw, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
    REQUIRE(WAIT(IsZoomed(pw)));
    report(moves("send_to_monitor", "primary", pw) && WAIT(IsZoomed(pw)) &&
           MonitorFromWindow(pw, MONITOR_DEFAULTTONEAREST) == p->handle, "a maximized one arrives maximized");
    PostMessageW(pw, WM_SYSCOMMAND, SC_RESTORE, 0);
    REQUIRE(WAIT(!IsZoomed(pw)));
    settle(200);
    RECT back = frame_of(pw);
    ok = report(inside(back, p) && labs((back.right - back.left) - (before.right - before.left)) < 40,
                "and has its old size once it is restored");
    if (!ok) {
        show_misfit(pw, p);
    }
    REQUIRE(focus(pw) && command("float", ""));
    REQUIRE(snap_to(pw, p, 1));
}

static bool shortcut(HWND hwnd, WORD vk) {
    REQUIRE(focus(hwnd));
    key(VK_CONTROL, true);
    key(vk, true);
    key(vk, false);
    key(VK_CONTROL, false);
    return true;
}

static bool fits_any(HWND hwnd, const Screen *m) {
    return fits_zone(hwnd, m, 1) || fits_zone(hwnd, m, 2);
}

// Expects `hwnd` tiled on the primary monitor and `sw` on the other one, and leaves them there
static void test_workspaces(const Screen *p, const Screen *s, HWND hwnd, HWND sw) {
    REQUIRE(WAIT(IsWindowVisible(sw)));
    report(shortcut(hwnd, VK_F21) && WAIT(!IsWindowVisible(hwnd)), "shortcut: another workspace");
    report(IsWindowVisible(sw), "the other monitor keeps its own");
    key(VK_CONTROL, true); // The empty workspace, and so the desktop, has the focus
    key(VK_F23, true);
    key(VK_F23, false);
    key(VK_CONTROL, false);
    report(WAIT(fits_any(hwnd, p) && GetForegroundWindow() == hwnd), "shortcut: back, with the window in focus");
    report(shortcut(hwnd, VK_F22) && WAIT(!IsWindowVisible(hwnd)), "shortcut: send to a workspace");
    ULONGLONG hidden_at = GetTickCount64();
    bool      left      = WAIT(GetForegroundWindow() != hwnd);
    wchar_t   name[64]  = {};
    GetClassNameW(GetForegroundWindow(), name, 64);
    printf("INFO the focus went to %ls %llu ms after the window was hidden\n", name, GetTickCount64() - hidden_at);
    report(left, "which takes the focus from it");
    report(command("workspace", "primary:2") && WAIT(fits_any(hwnd, p)), "where it fits its zone");
    report(shortcut(hwnd, VK_F20) && WAIT(!IsWindowVisible(hwnd)), "shortcut: the first workspace");
    char reply[8192] = {};
    REQUIRE(send("send_to_workspace", "1", hwnd, reply, sizeof(reply)) && WAIT(fits_any(hwnd, p)));
    char arg[96] = {};
    snprintf(arg, sizeof(arg), "%s:2", s->device);
    report(command("workspace", arg) && WAIT(!IsWindowVisible(sw)) && IsWindowVisible(hwnd),
           "a monitor chosen by name switches alone");
    snprintf(arg, sizeof(arg), "%s:1", s->device);
    report(command("workspace", arg) && WAIT(fits_any(sw, s)), "and back, at the other scaling");
}

// Expects `hwnd` tiled on the primary monitor, and closes it
static void test_shortcuts(const Screen *p, const Screen *s, HWND hwnd) {
    report(shortcut(hwnd, VK_F13) && WAIT(fits_any(hwnd, s)), "shortcut: send to the next monitor");
    report(shortcut(hwnd, VK_F14) && WAIT(fits_any(hwnd, p)), "shortcut: send to the previous monitor");
    report(shortcut(hwnd, VK_F15) && WAIT((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0),
           "shortcut: always on top");
    report(shortcut(hwnd, VK_F16) && WAIT(IsZoomed(hwnd)), "shortcut: maximize");
    report(shortcut(hwnd, VK_F16) && WAIT(fits_any(hwnd, p)), "shortcut: back to the zone");
    report(shortcut(hwnd, VK_F17) && WAIT(IsIconic(hwnd)), "shortcut: minimize");
    PostMessageW(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
    REQUIRE(WAIT(fits_any(hwnd, p)));
    report(shortcut(hwnd, VK_F18) && WAIT(!IsWindow(hwnd)), "shortcut: close");
}

// Expects `hwnd` tiled on the primary monitor, and leaves it there
static void test_title_bar(const Screen *p, const Screen *s, HWND hwnd) {
    report(shortcut(hwnd, VK_F19) && WAIT(!caption(hwnd) && fits_any(hwnd, p)), "shortcut: hide the title bar");
    bool ok = report(moves("send_to_monitor", s->device, hwnd) && WAIT(fits_any(hwnd, s)) && !caption(hwnd),
                     "a window without a title bar fits at the other scaling");
    if (!ok) {
        show_misfit(hwnd, s);
    }
    POINT at = {};
    ClientToScreen(hwnd, &at);
    printf("INFO %ld pixels above the content at %u DPI\n", at.y - frame_of(hwnd).top, s->dpi);
    report(shortcut(hwnd, VK_F19) && WAIT(caption(hwnd) && fits_any(hwnd, s)), "shortcut: show it there");
    report(shortcut(hwnd, VK_F19) && WAIT(!caption(hwnd) && fits_any(hwnd, s)), "and hide it there");
    ok = report(moves("send_to_monitor", p->device, hwnd) && WAIT(fits_any(hwnd, p)) && !caption(hwnd), "back again");
    if (!ok) {
        show_misfit(hwnd, p);
    }
    report(shortcut(hwnd, VK_F19) && WAIT(caption(hwnd) && fits_any(hwnd, p)), "and with its title bar");
}

static void test_editor(const Screen *s, HWND sw) {
    REQUIRE(snap_to(sw, s, 1));
    report(command("edit_layout", ""), "the layout editor opens");
    HWND editor = nullptr;
    if (!report(WAIT((editor = FindWindowW(L"WMStackLayoutEditorClass", nullptr)) != nullptr &&
                     GetForegroundWindow() == editor), "it has the focus")) {
        return;
    }
    RECT rc = {};
    GetWindowRect(editor, &rc);
    report(EqualRect(&rc, &s->work), "it covers the work area of the monitor of the focused window");
    POINT at = zone_center(s, 1);
    move_mouse(at.x, at.y);
    settle(80);
    button(true);
    settle(50);
    button(false);
    settle(100);
    key(VK_RETURN, true);
    key(VK_RETURN, false);
    report(WAIT(zone_count(s->device) == 3), "splitting a zone and saving gives that monitor three zones");
    bool ok = report(WAIT(fits(sw, s, 0, 0.25) || fits(sw, s, 0.25, 0.5) || fits(sw, s, 0.5, 1)),
                     "the window fits its new zone");
    if (!ok) {
        show_misfit(sw, s);
    }
    REQUIRE(focus(sw) && command("layout", "split_50_50"));
    REQUIRE(WAIT(zone_count(s->device) == 2));
}

static bool read_displays(void) {
    g_path_count = 16;
    g_mode_count = 32;
    return QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &g_path_count, g_paths, &g_mode_count, g_modes, nullptr) ==
           ERROR_SUCCESS;
}

// Neither call saves the arrangement, so Windows keeps the user's own
static bool only_primary(void) {
    for (UINT32 i = 0; i < g_path_count; i++) {
        const DISPLAYCONFIG_MODE_INFO *mode = &g_modes[g_paths[i].sourceInfo.modeInfoIdx];
        if (mode->sourceMode.position.x == 0 && mode->sourceMode.position.y == 0) {
            DISPLAYCONFIG_PATH_INFO path = g_paths[i];
            g_detached = true;
            return SetDisplayConfig(1, &path, g_mode_count, g_modes,
                                    SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES) == ERROR_SUCCESS;
        }
    }
    return false;
}

static bool all_displays(void) {
    LONG err = SetDisplayConfig(g_path_count, g_paths, g_mode_count, g_modes,
                                SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    if (err != ERROR_SUCCESS) { // The arrangement Windows has stored for these monitors
        err = SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_TOPOLOGY_EXTEND);
    }
    g_detached = err != ERROR_SUCCESS;
    return !g_detached;
}

static void test_unplug(const Screen *p, const Screen *s, const Owner *own) {
    HWND a = own->hwnd[0], b = own->hwnd[1];
    if (visible(own) == 1) { // Take the front one out of the stack, so both can be reached
        REQUIRE(snap_to(IsWindowVisible(a) ? a : b, s, 2) && WAIT(visible(own) == 2));
    }
    REQUIRE(snap_to(a, s, 1) && snap_to(b, s, 1));
    REQUIRE(WAIT(!IsWindowVisible(a) && IsWindowVisible(b)));

    REQUIRE(read_displays());
    size_t before = get_screens().count;
    REQUIRE(only_primary());
    REQUIRE(WAIT_MS(get_screens().count == 1, 10000));
    report(WAIT(visible(own) == 2), "turning a monitor off shows every window of its stacks");
    report(WAIT(zone_count(s->device) == 0 && zone_count(p->device) == 2), "WMStack no longer lists it");
    report(WAIT(MonitorFromWindow(a, MONITOR_DEFAULTTONULL) != nullptr &&
                MonitorFromWindow(b, MONITOR_DEFAULTTONULL) != nullptr), "its windows are on a visible monitor");
    settle(1000);

    REQUIRE(all_displays());
    REQUIRE(WAIT_MS(get_screens().count == before, 15000));
    Screen p2 = {}, s2 = {};
    REQUIRE(WAIT(find_screens(&p2, &s2) && EqualRect(&s2.work, &s->work)));
    report(WAIT(visible(own) == 1), "turning it on again restores the stack");
    check_fit(b, &s2, 1, "with the same window in front, in its zone");
    settle(1500); // Windows also moves windows back to a monitor that returns; they must not disagree
    check_fit(b, &s2, 1, "where it stays");
    focus(b);
    command("cycle", "next");
    check_fit(a, &s2, 1, "cycling shows the other one in the same zone");
}

// Killed with a stack on the other monitor, which is off when WMStack starts again: nothing stays hidden
static void test_restart_unplugged(const Screen *s) {
    DeleteFileW(g_session);
    write_config("restore_session = \"running\"\n");
    start_app();
    REQUIRE(WAIT(answers()));
    Owner *own = start_owner("su", 2, s->work.left + 100, s->work.top + 100);
    REQUIRE(WAIT(visible(own) == 1));
    REQUIRE(command("session", "save"));
    kill_app();
    REQUIRE(read_displays());
    size_t before = get_screens().count;
    REQUIRE(only_primary());
    REQUIRE(WAIT_MS(get_screens().count == 1, 10000));
    start_app();
    REQUIRE(WAIT(answers()));
    report(WAIT(visible(own) == 2), "starting again without the monitor of a saved stack leaves none of its windows hidden");
    report(command("quit", "") && app_exited(5000), "WMStack quits");
    REQUIRE(all_displays());
    REQUIRE(WAIT_MS(get_screens().count == before, 15000));
    restore_snap();
    stop_owners();
    write_config("");
}

static void test_displays(void) {
    wait_for_steady_screens();
    Screen p = {}, s = {};
    if (!find_screens(&p, &s)) {
        puts("SKIP displays: only one monitor");
        return;
    }
    printf("INFO %s at %u DPI and %s at %u DPI\n", p.device, p.dpi, s.device, s.dpi);
    if (p.dpi == s.dpi) {
        puts("SKIP different scaling: both monitors use the same");
    }
    start_app();
    REQUIRE(WAIT(answers()));
    Owner *po = start_owner("p", 1, p.work.left + 100, p.work.top + 100);
    Owner *so = start_owner("s", 2, s.work.left + 100, s.work.top + 100);
    check_fit(po->hwnd[0], &p, 1, "a new window on the primary monitor fits its zone");
    REQUIRE(WAIT(visible(so) == 1));
    HWND top = IsWindowVisible(so->hwnd[0]) ? so->hwnd[0] : so->hwnd[1];
    check_fit(top, &s, 1, "and so does one on the other monitor");

    test_moving_between(&p, &s, po->hwnd[0], top);
    test_sending(&p, &s, po->hwnd[0]);
    test_editor(&s, top);
    test_unplug(&p, &s, so);
    Owner *last = start_owner("keys", 1, p.work.left + 100, p.work.top + 100);
    REQUIRE(WAIT(fits_any(last->hwnd[0], &p)));
    HWND front = IsWindowVisible(so->hwnd[0]) ? so->hwnd[0] : so->hwnd[1];
    test_workspaces(&p, &s, last->hwnd[0], front);
    test_title_bar(&p, &s, last->hwnd[0]);
    test_shortcuts(&p, &s, last->hwnd[0]);

    report(command("quit", "") && app_exited(5000), "WMStack quits");
    stop_owners();
    test_restart_unplugged(&s);
}

// ---------------------------------------------------------------- Dynamic layouts

static bool fills(HWND hwnd, const Screen *m, double x, double y, double w, double h) {
    RECT   rc = {};
    double all_w = m->work.right - m->work.left, all_h = m->work.bottom - m->work.top;
    return IsWindowVisible(hwnd) &&
           SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc))) &&
           fabs(rc.left - m->work.left - all_w * x) <= 2.0 && fabs(rc.right - m->work.left - all_w * (x + w)) <= 2.0 &&
           fabs(rc.top - m->work.top - all_h * y) <= 2.0 && fabs(rc.bottom - m->work.top - all_h * (y + h)) <= 2.0;
}

static bool check_fill(HWND hwnd, const Screen *m, double x, double y, double w, double h, const char *what) {
    bool ok = report(WAIT(fills(hwnd, m, x, y, w, h)), what);
    if (!ok) {
        show_misfit(hwnd, m);
    }
    return ok;
}

static void drag_edge(LONG x, LONG y, LONG to_x) {
    move_mouse(x, y);
    settle(80);
    button(true);
    settle(80);
    for (int i = 1; i <= 20; i++) {
        move_mouse(x + (to_x - x) * i / 20, y);
        settle(15);
    }
    settle(100);
    button(false);
    settle(200);
}

static void test_dynamic_on(const Screen *m, const char *name) {
    printf("INFO %s at %u DPI\n", m->device, m->dpi);
    Owner *o = start_owner(name, 1, m->work.left + 100, m->work.top + 100);
    HWND   a = o->hwnd[0];
    REQUIRE(WAIT(fits_any(a, m)) && focus(a) && command("layout", "bsp"));
    check_fill(a, m, 0, 0, 1, 1, "bsp: one window has the whole monitor");
    char more[32] = {};
    snprintf(more, sizeof(more), "%s-more", name);
    Owner *two = start_owner(more, 2, m->work.left + 200, m->work.top + 200);
    HWND   b = two->hwnd[0], c = two->hwnd[1];
    check_fill(a, m, 0, 0, 0.5, 1, "a second one gets half of it");
    check_fill(b, m, 0.5, 0, 0.5, 0.5, "a third one half of the second");
    check_fill(c, m, 0.5, 0.5, 0.5, 0.5, "and fits as well");

    PostMessageW(b, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    check_fill(c, m, 0.5, 0, 0.5, 1, "the neighbor fills the space of a minimized window");
    PostMessageW(b, WM_SYSCOMMAND, SC_RESTORE, 0);
    check_fill(b, m, 0.5, 0, 0.5, 0.5, "which returns to its place");
    check_fill(c, m, 0.5, 0.5, 0.5, 0.5, "and the neighbor makes room again");
    PostMessageW(b, WM_CLOSE, 0, 0);
    check_fill(c, m, 0.5, 0, 0.5, 1, "the neighbor fills the space of a closed window");

    REQUIRE(focus(a));
    LONG w = m->work.right - m->work.left, middle = (m->work.top + m->work.bottom) / 2;
    LONG edge = frame_of(a).right;
    LONG grip = edge - 2; // Where it can be grabbed depends on the scaling
    while (grip < edge + 12 && SendMessageW(a, WM_NCHITTEST, 0, MAKELPARAM(grip, middle)) != HTRIGHT) {
        grip++;
    }
    drag_edge(grip, middle, grip + w / 5);
    report(WAIT(labs(frame_of(a).right - edge - w / 5) <= 12 && labs(frame_of(c).left - frame_of(a).right) <= 3),
           "dragging an edge resizes both windows");
    double at = (double)(frame_of(a).right - m->work.left) / w;
    modifier_drag(a, (POINT){ m->work.left + w * 9 / 10, middle });
    check_fill(a, m, at, 0, 1 - at, 1, "a window dropped on another one takes its place");
    check_fill(c, m, 0, 0, at, 1, "and the other one goes where it was");

    REQUIRE(focus(c) && command("layout", "master_stack"));
    report(WAIT((fills(a, m, 0, 0, 0.6, 1) && fills(c, m, 0.6, 0, 0.4, 1)) ||
                (fills(c, m, 0, 0, 0.6, 1) && fills(a, m, 0.6, 0, 0.4, 1))), "master-stack: a main window and one beside it");
    HWND side = frame_of(a).left > frame_of(c).left ? a : c, front = side == a ? c : a;
    SendMessageW(side, WM_TEST_LEAST, (WPARAM)(w * 6 / 10), 0);
    settle(1200); // The last answer is used for a second
    PostMessageW(front, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    check_fill(side, m, 0, 0, 1, 1, "the last window has the whole monitor");
    PostMessageW(front, WM_SYSCOMMAND, SC_RESTORE, 0);
    report(WAIT(frame_of(side).right >= m->work.right - 2 && frame_of(side).right <= m->work.right + 2 &&
                labs(frame_of(front).right - frame_of(side).left) <= 3 && frame_of(front).right - frame_of(front).left > w / 4),
           "the minimum size of a window is respected, without overlap");
    SendMessageW(side, WM_TEST_LEAST, 0, 0);
    command("layout", "split_50_50");
    report(WAIT(fits_any(a, m) && fits_any(c, m)), "and back to a fixed layout");
    stop_owners();
    settle(300);
}

static void test_dynamic(void) {
    wait_for_steady_screens();
    start_app();
    REQUIRE(WAIT(answers()));
    Screen p = {}, s = {};
    bool two = find_screens(&p, &s);
    if (!two) {
        p = get_screens().at[0];
    }
    test_dynamic_on(&p, "p");
    if (two) {
        test_dynamic_on(&s, "s");
    } else {
        puts("SKIP the second monitor: there is only one");
    }
    report(command("quit", "") && app_exited(5000), "WMStack quits");
}

// ----------------------------------------------------------------

static void cleanup(void) {
    if (g_mouse_down) button(false);
    if (g_modifier_down) key(VK_CONTROL, false);
    if (g_detached) all_displays();
    if (g_app != nullptr && !(command("quit", "") && app_exited(3000))) {
        TerminateProcess(g_app, 1);
        app_exited(3000);
    }
    stop_owners();
    restore_snap();
    if (g_dir[0] != L'\0') {
        const wchar_t *files[] = { L"\\wmstack\\hidden-windows.bin", L"\\wmstack\\hidden-windows.bin.tmp",
                                   L"\\wmstack\\title-bars.bin", L"\\wmstack\\title-bars.bin.tmp",
                                   L"\\wmstack\\state.toml", L"\\wmstack\\session.toml", L"\\wmstack\\session.toml.tmp",
                                   L"\\wmstack", L"\\test.toml", L"" };
        for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
            wchar_t path[MAX_PATH] = {};
            swprintf(path, MAX_PATH, L"%ls%ls", g_dir, files[i]);
            if (!DeleteFileW(path)) {
                RemoveDirectoryW(path);
            }
        }
    }
}

static void prepare(const char *app) {
    wchar_t rel[MAX_PATH] = {}, temp[MAX_PATH] = {};
    MultiByteToWideChar(CP_UTF8, 0, app, -1, rel, MAX_PATH - 1);
    REQUIRE(GetFullPathNameW(rel, MAX_PATH, g_app_path, nullptr) > 0 && file_exists(g_app_path));

    g_snap       = read_snap();
    g_snap_saved = true;
    REQUIRE(g_snap.arranging); // Otherwise nothing could be said about restoring it
    REQUIRE(GetTempPathW(MAX_PATH, temp) > 0 && GetTempFileNameW(temp, L"wml", 0, g_dir) != 0);
    REQUIRE(DeleteFileW(g_dir) && CreateDirectoryW(g_dir, nullptr));
    REQUIRE(SetEnvironmentVariableW(L"APPDATA", g_dir));
    swprintf(g_config, MAX_PATH, L"%ls\\test.toml", g_dir);
    swprintf(g_journal, MAX_PATH, L"%ls\\wmstack\\hidden-windows.bin", g_dir);
    swprintf(g_bars, MAX_PATH, L"%ls\\wmstack\\title-bars.bin", g_dir);
    swprintf(g_session, MAX_PATH, L"%ls\\wmstack\\session.toml", g_dir);
    write_config("");
}

int main(int argc, char *argv[]) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc == 6 && strcmp(argv[1], "owner") == 0) {
        return owner_main(argv);
    }
    if (argc != 3 || (strcmp(argv[2], "recovery") != 0 && strcmp(argv[2], "displays") != 0 &&
                      strcmp(argv[2], "tiling") != 0 && strcmp(argv[2], "session") != 0)) {
        fputs("Usage: live_app <wmstack.exe> recovery|displays|tiling|session\n", stderr);
        return 2;
    }
    if (wmstack_running()) {
        fputs("WMStack is running. Quit it first.\n", stderr);
        return 2;
    }
    REQUIRE(atexit(cleanup) == 0);
    prepare(argv[1]);
    if (strcmp(argv[2], "recovery") == 0) {
        test_killed();
        test_crash();
        test_killed_with_hung_app();
        test_workspaces_recover();
        test_killed_puts_back();
    } else if (strcmp(argv[2], "session") == 0) {
        test_session();
    } else if (strcmp(argv[2], "tiling") == 0) {
        test_dynamic();
    } else {
        test_displays();
    }
    printf("%s: %d failed\n", argv[2], g_failures);
    return g_failures == 0 ? 0 : 1;
}
