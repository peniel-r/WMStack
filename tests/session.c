// Session restore with real windows, on a desktop of its own that is never shown, with its own %APPDATA%.
// Nothing appears on screen and nothing takes the focus. Only the virtual desktop API is faked, so that a
// second virtual desktop can be tested; zones, the journal and session.toml are real.
//
// A restart of WMStack is played as main.c does it: saved, then either quit (every window shown again)
// or killed (hidden windows stay hidden and the journal is left), then started again.
#include "../src/zones.h"
static BOOL observe_show(HWND hwnd, int cmd);
#define ShowWindow observe_show
#include "../src/zones.c"
#undef ShowWindow
#include "../src/desktops.h"
#include "../src/session.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL line %d: %s (Win32 %lu)\n", __LINE__, #expr, GetLastError()); \
        exit(1); \
    } \
} while (0)

static const GUID DESKTOP_A = { 0x11111111, 0x1111, 0x1111, { 1, 1, 1, 1, 1, 1, 1, 1 } };
static const GUID DESKTOP_B = { 0x22222222, 0x2222, 0x2222, { 2, 2, 2, 2, 2, 2, 2, 2 } };
static const GUID DESKTOP_C = { 0x33333333, 0x3333, 0x3333, { 3, 3, 3, 3, 3, 3, 3, 3 } };
static const wchar_t *const WINDOW_CLASS = L"WMStackSessionTest";
static const wchar_t *const OTHER_CLASS  = L"WMStackSessionTestOther";

static WMStackConfig test_config;
static wchar_t       temp_appdata[MAX_PATH];

const WMStackConfig *config_get(void) {
    return &test_config;
}

// ---------------------------------------------------------------- Faked virtual desktops

typedef struct {
    HWND hwnd;
    GUID owner;
} Owner;

static Owner g_owners[64];
static size_t g_owner_count;
static GUID g_current = DESKTOP_A;
static bool g_no_answer; // As while Windows signs out

static const GUID *owner_of(HWND hwnd) {
    for (size_t i = 0; i < g_owner_count; i++) {
        if (g_owners[i].hwnd == hwnd) {
            return &g_owners[i].owner;
        }
    }
    return &DESKTOP_A;
}

bool desktops_init(void) { return true; }
void desktops_shutdown(void) {}
bool desktops_move_internal_window([[maybe_unused]] HWND hwnd, [[maybe_unused]] const GUID *id) { return true; }
bool desktops_watch([[maybe_unused]] HWND notify, [[maybe_unused]] UINT msg) { return false; }
void desktops_unwatch(void) {}

bool desktops_get_current_id(GUID *out) {
    *out = g_current;
    return true;
}

bool desktops_get_window_id(HWND hwnd, GUID *out) {
    if (g_no_answer || !IsWindow(hwnd)) {
        return false;
    }
    *out = *owner_of(hwnd);
    return true;
}

bool desktops_is_window_current(HWND hwnd) {
    return IsWindow(hwnd) && memcmp(owner_of(hwnd), &g_current, sizeof(GUID)) == 0;
}

void hooks_begin_work(void) {}
void hooks_end_work(void) {}
bool hooks_is_busy(void) { return false; }

// ---------------------------------------------------------------- The journal before every hide

static bool   g_watch_hides;
static size_t g_unjournaled_hides;

static BOOL observe_show(HWND hwnd, int cmd) {
    if (g_watch_hides && cmd == SW_HIDE && IsWindowVisible(hwnd)) {
        static JournalEntry on_disk[MAX_HIDDEN];
        size_t count = journal_read(HIDDEN_JOURNAL, on_disk);
        bool   found = false;
        for (size_t i = 0; i < count; i++) {
            found |= on_disk[i].hwnd == (uint64_t)(uintptr_t)hwnd;
        }
        g_unjournaled_hides += !found;
    }
    return ShowWindow(hwnd, cmd);
}

// ---------------------------------------------------------------- Files

static void session_file(wchar_t out[static MAX_PATH]) {
    CHECK(session_path(out, MAX_PATH));
}

static void delete_files(void) {
    const wchar_t *names[] = { L"hidden-windows.bin.tmp", L"hidden-windows.bin", L"title-bars.bin", L"state.toml",
                               L"session.toml", L"session.toml.tmp" };
    wchar_t path[MAX_PATH + 64];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        swprintf(path, MAX_PATH + 64, L"%ls\\wmstack\\%ls", temp_appdata, names[i]);
        DeleteFileW(path);
    }
}

static void cleanup(void) {
    zones_shutdown();
    delete_files();
    wchar_t path[MAX_PATH + 64];
    swprintf(path, MAX_PATH + 64, L"%ls\\wmstack", temp_appdata);
    RemoveDirectoryW(path);
    RemoveDirectoryW(temp_appdata);
}

static void isolate_files(void) {
    wchar_t temp[MAX_PATH];
    CHECK(GetTempPathW(MAX_PATH, temp) > 0 && GetTempFileNameW(temp, L"wss", 0, temp_appdata) != 0);
    CHECK(DeleteFileW(temp_appdata) && CreateDirectoryW(temp_appdata, nullptr));
    CHECK(SetEnvironmentVariableW(L"APPDATA", temp_appdata));
}

static size_t read_file(char *out, size_t cap) {
    wchar_t path[MAX_PATH];
    session_file(path);
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(f != INVALID_HANDLE_VALUE);
    DWORD bytes = 0;
    CHECK(ReadFile(f, out, (DWORD)cap, &bytes, nullptr));
    CloseHandle(f);
    return bytes;
}

static void write_file_bytes(const char *text, size_t len) {
    wchar_t path[MAX_PATH];
    session_file(path);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    CHECK(f != INVALID_HANDLE_VALUE);
    DWORD written = 0;
    CHECK(len == 0 || (WriteFile(f, text, (DWORD)len, &written, nullptr) && written == len));
    CloseHandle(f);
}

static char    g_text[SESSION_MAX_FILE_BYTES];
static Session g_edit;

// Reads the file into g_edit, to be changed and written back with rewrite()
static Session *edit_file(void) {
    size_t len = read_file(g_text, sizeof(g_text));
    CHECK(session_parse(g_text, len, &g_edit));
    return &g_edit;
}

static void rewrite(void) {
    size_t len = session_format(&g_edit, g_text, sizeof(g_text));
    CHECK(len > 0);
    write_file_bytes(g_text, len);
}

// ---------------------------------------------------------------- Windows

static HWND create_window(const wchar_t *class_name, const wchar_t *title, const GUID *owner) {
    HWND hwnd = CreateWindowExW(0, class_name, title, WS_OVERLAPPEDWINDOW, 100, 100, 500, 400, nullptr, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    CHECK(hwnd != nullptr && g_owner_count < sizeof(g_owners) / sizeof(g_owners[0]));
    g_owners[g_owner_count++] = (Owner){ .hwnd = hwnd, .owner = owner != nullptr ? *owner : DESKTOP_A };
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    return hwnd;
}

static HWND window(void) {
    return create_window(WINDOW_CLASS, L"WMStack session test", nullptr);
}

static void pump(void) {
    MSG msg; // Or Windows thinks that the windows do not respond
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        DispatchMessageW(&msg);
    }
}

static void destroy_all(void) {
    for (size_t i = 0; i < g_owner_count; i++) {
        if (IsWindow(g_owners[i].hwnd)) {
            DestroyWindow(g_owners[i].hwnd);
        }
    }
    g_owner_count = 0;
    pump();
}

static MonitorZones *primary(void) {
    return zones_get_monitor(MonitorFromPoint((POINT){}, MONITOR_DEFAULTTOPRIMARY));
}

static void set_aumid(HWND hwnd, const wchar_t *aumid) {
    IPropertyStore *store = nullptr;
    CHECK(SUCCEEDED(SHGetPropertyStoreForWindow(hwnd, &IID_IPropertyStore, (void **)&store)));
    static const PROPERTYKEY AUMID_KEY = {
        { 0x9F4C2855, 0x9F79, 0x4B39, { 0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3 } }, 5
    };
    PROPVARIANT value = { .vt = VT_LPWSTR };
    value.pwszVal = (wchar_t *)aumid; // Copied by the store
    CHECK(SUCCEEDED(store->lpVtbl->SetValue(store, &AUMID_KEY, &value)));
    store->lpVtbl->Commit(store);
    store->lpVtbl->Release(store);
}

// ---------------------------------------------------------------- Starting and stopping

static void start(void) {
    zones_recover_orphaned_windows();
    zones_init();
    session_load();
    g_watch_hides = true;
    zones_apply_config(&test_config, true);
    g_watch_hides = false;
    pump();
}

static void begin(bool virtual_desktops, RestoreSession mode) {
    zones_shutdown();
    destroy_all();
    delete_files();
    test_config = (WMStackConfig){
        .auto_arrange = true, .auto_tile_new = true, .resize_step = 0.05, .virtual_desktops = virtual_desktops,
        .restore_session = mode, .restore_session_wait_s = 120,
    };
    strcpy(test_config.default_layout, "split_50_50");
    g_current = DESKTOP_A;
    start();
}

static void quit_and_start(void) {
    CHECK(session_save_now());
    zones_shutdown(); // Shows every window, as quitting does
    pump();
    start();
}

// As from Task Manager: nothing is restored, the hidden windows and the journal stay
static void kill_and_start(void) {
    CHECK(session_save_now());
    journal_save();
    while (g_desktops != nullptr) {
        DesktopState *next = g_desktops->next;
        free(g_desktops);
        g_desktops = next;
    }
    g_active_desktop = nullptr;
    g_desktop_ready  = false;
    memset(g_monitors, 0, sizeof(g_monitors));
    g_monitor_count    = 0;
    g_has_selection    = false;
    g_away_count       = 0;
    g_win_state_count  = 0;
    g_hidden_count     = 0;
    g_bare_count       = 0;
    g_hide_queue_count = 0;
    g_offer            = nullptr;
    start();
}

// ---------------------------------------------------------------- What has to be true

typedef struct {
    size_t   workspace;
    size_t   zone;
    size_t   position;
    bool     active;
    bool     floating;
    bool     detached;
    int      title_bar;
} Place;

static Session g_before, g_after;

static const SessionWindow *find_saved(const Session *s, HWND hwnd) {
    for (size_t i = 0; i < s->window_count; i++) {
        if (s->windows[i].hwnd == (uint64_t)(uintptr_t)hwnd) {
            return &s->windows[i];
        }
    }
    return nullptr;
}

static Place place_in(const Session *s, HWND hwnd) {
    const SessionWindow *w = find_saved(s, hwnd);
    CHECK(w != nullptr);
    return (Place){ w->workspace, w->zone, w->position, w->active, w->floating, w->detached, (int)w->title_bar };
}

static bool same_place(Place a, Place b) {
    return a.workspace == b.workspace && a.zone == b.zone && a.position == b.position && a.active == b.active &&
           a.floating == b.floating && a.detached == b.detached && a.title_bar == b.title_bar;
}

static void check_same_as_before(void) {
    CHECK(zones_session_capture(&g_after, false));
    CHECK(g_after.window_count == g_before.window_count);
    for (size_t i = 0; i < g_before.window_count; i++) {
        HWND hwnd = (HWND)(uintptr_t)g_before.windows[i].hwnd;
        Place a = place_in(&g_before, hwnd), b = place_in(&g_after, hwnd);
        if (!same_place(a, b)) {
            fprintf(stderr, "window %zu was ws %zu zone %zu pos %zu active %d float %d, is ws %zu zone %zu pos %zu "
                            "active %d float %d\n", i, a.workspace, a.zone, a.position, a.active, a.floating,
                    b.workspace, b.zone, b.position, b.active, b.floating);
        }
        CHECK(same_place(a, b));
    }
    CHECK(g_after.monitor_count == g_before.monitor_count);
    for (size_t i = 0; i < g_before.monitor_count; i++) {
        CHECK(g_after.monitors[i].workspace == g_before.monitors[i].workspace);
        CHECK(g_after.monitors[i].selected == g_before.monitors[i].selected);
        CHECK(!g_before.monitors[i].selected || g_after.monitors[i].selected_zone == g_before.monitors[i].selected_zone);
    }
    CHECK(g_after.workspace_count == g_before.workspace_count);
    for (size_t i = 0; i < g_before.workspace_count; i++) {
        const SessionWorkspace *a = &g_before.workspaces[i], *b = &g_after.workspaces[i];
        CHECK(a->workspace == b->workspace && strcmp(a->layout, b->layout) == 0 && a->zone_count == b->zone_count);
        for (size_t z = 0; a->has_rects && z < a->zone_count; z++) {
            CHECK(fabs(a->rects[z].x - b->rects[z].x) < 1e-6 && fabs(a->rects[z].w - b->rects[z].w) < 1e-6 &&
                  fabs(a->rects[z].y - b->rects[z].y) < 1e-6 && fabs(a->rects[z].h - b->rects[z].h) < 1e-6);
        }
        if (a->workspace != g_before.monitors[a->monitor].workspace) {
            CHECK(a->focused == b->focused && a->selected_zone == b->selected_zone);
        }
    }
}

// No window is left hidden that is not waiting in a stack or on another workspace
static void check_nothing_stranded(void) {
    pump();
    for (size_t i = 0; i < g_owner_count; i++) {
        HWND hwnd = g_owners[i].hwnd;
        if (!IsWindow(hwnd) || IsWindowVisible(hwnd)) {
            continue;
        }
        const ZoneStack *z = find_stack(g_monitors, g_monitor_count, hwnd, nullptr, nullptr);
        const WindowState *st = find_window_state(hwnd);
        bool waits = find_away(hwnd) != nullptr || (z != nullptr && z->windows[z->active_idx] != hwnd) ||
                     (st != nullptr && st->detached);
        if (!waits) {
            fprintf(stderr, "window %zu is hidden and nowhere\n", i);
        }
        CHECK(waits);
    }
    for (size_t m = 0; m < g_monitor_count; m++) {
        for (size_t z = 0; g_monitors[m].connected && z < g_monitors[m].zone_count; z++) {
            const ZoneStack *zs = &g_monitors[m].zones[z];
            CHECK(zs->count == 0 || (zs->active_idx < zs->count && IsWindowVisible(zs->windows[zs->active_idx])));
        }
    }
}

static bool tiled_at(HWND hwnd, size_t zone, size_t position) {
    HMONITOR at = nullptr;
    size_t z = 0, p = 0;
    return zones_find_window(hwnd, &at, &z, &p) && z == zone && p == position;
}

// ---------------------------------------------------------------- Cases

// Stacks, their order and front windows, a float, a title bar, a minimized window, a second workspace
static HWND g_w[12];

static void build_scene(void) {
    MonitorZones *mon = primary();
    CHECK(mon != nullptr);
    zones_set_layout(mon->handle, LAYOUT_COLUMNS_3);
    for (size_t i = 0; i < 6; i++) {
        g_w[i] = window();
    }
    zones_add_window(mon->handle, 0, g_w[0]);
    zones_add_window(mon->handle, 0, g_w[1]);
    zones_add_window(mon->handle, 0, g_w[2]); // Zone 1: three, the last in front
    zones_add_window(mon->handle, 1, g_w[3]);
    zones_add_window(mon->handle, 2, g_w[4]);
    zones_add_window(mon->handle, 2, g_w[5]);
    CHECK(zones_activate_window(g_w[1])); // The middle one in front
    CHECK(zones_toggle_title_bar(g_w[3]) == nullptr);

    g_w[6] = window(); // Floats
    zones_on_window_shown(g_w[6]);
    zones_toggle_float(g_w[6]);
    CHECK(zones_is_floating(g_w[6]));

    g_w[7] = window(); // Minimized out of its zone
    zones_add_window(mon->handle, 1, g_w[7]);
    ShowWindow(g_w[7], SW_SHOWMINNOACTIVE);
    zones_process_minimized();
    CHECK(find_window_state(g_w[7])->detached);

    CHECK(zones_show_workspace(mon->handle, 1) == nullptr);
    zones_set_layout(mon->handle, LAYOUT_GRID_2X2);
    for (size_t i = 8; i < 11; i++) {
        g_w[i] = window();
    }
    zones_add_window(mon->handle, 3, g_w[8]);
    zones_add_window(mon->handle, 3, g_w[9]);
    zones_add_window(mon->handle, 1, g_w[10]);
    zones_set_selected_zone(mon->handle, 3);
    CHECK(zones_show_workspace(mon->handle, 0) == nullptr);
    zones_set_selected_zone(mon->handle, 2);
    pump();
    check_nothing_stranded();
}

static void test_round_trip(void) {
    begin(false, RESTORE_SESSION_RUNNING);
    build_scene();
    CHECK(zones_session_capture(&g_before, false));
    CHECK(g_before.window_count == 11);

    quit_and_start();
    CHECK(g_unjournaled_hides == 0);
    CHECK(zones_session_restored() == 11);
    check_same_as_before();
    check_nothing_stranded();
    CHECK(title_bar_is_hidden(g_w[3]));
    CHECK(primary()->workspace == 0 && primary()->layout == LAYOUT_COLUMNS_3);
    CHECK(primary()->workspaces[1].layout == LAYOUT_GRID_2X2);
    for (size_t i = 8; i < 11; i++) {
        CHECK(find_away(g_w[i]) != nullptr && !IsWindowVisible(g_w[i]));
    }

    // Its app shows the minimized window again: back to the zone it left
    ShowWindow(g_w[7], SW_SHOWNOACTIVATE);
    zones_on_window_restored(g_w[7]);
    HMONITOR at = nullptr;
    size_t zone = 0;
    CHECK(zones_find_window(g_w[7], &at, &zone, nullptr) && zone == 1);
    ShowWindow(g_w[7], SW_SHOWMINNOACTIVE);
    zones_process_minimized();

    // Killed instead of quit: the windows were still hidden, the journal shows them, the session places them
    CHECK(zones_session_capture(&g_before, false));
    kill_and_start();
    CHECK(g_unjournaled_hides == 0);
    check_same_as_before();
    check_nothing_stranded();

    // The workspace that was not shown still works
    CHECK(zones_show_workspace(primary()->handle, 1) == nullptr);
    CHECK(tiled_at(g_w[10], 1, 0) && IsWindowVisible(g_w[10]));
    CHECK(tiled_at(g_w[8], 3, 0) && tiled_at(g_w[9], 3, 1) && IsWindowVisible(g_w[9]) && !IsWindowVisible(g_w[8]));
    CHECK(zones_show_workspace(primary()->handle, 0) == nullptr);
    check_nothing_stranded();
    puts("PASS round trip after quitting and after a kill");
}

static void test_reused_handle(void) {
    begin(false, RESTORE_SESSION_RUNNING);
    build_scene();
    CHECK(session_save_now());
    Session *s = edit_file();
    SessionWindow *changed = (SessionWindow *)find_saved(s, g_w[4]);
    changed->pid += 1; // Another process has that handle now
    SessionWindow *other = (SessionWindow *)find_saved(s, g_w[5]);
    wcscpy(other->class_name, L"SomethingElse");
    rewrite();
    zones_shutdown();
    start();
    CHECK(zones_session_restored() == 9);
    check_nothing_stranded();
    CHECK(zones_find_window(g_w[4], nullptr, nullptr, nullptr) && zones_find_window(g_w[5], nullptr, nullptr, nullptr));
    puts("PASS a reused handle is not restored");
}

static void test_fallbacks(void) {
    begin(false, RESTORE_SESSION_RUNNING);
    build_scene();
    CHECK(session_save_now());
    Session *s = edit_file();
    for (size_t i = 0; i < s->workspace_count; i++) {
        if (s->workspaces[i].workspace == 1) {
            strcpy(s->workspaces[i].layout, "Removed since"); // Falls back to the default, 50/50
        }
    }
    rewrite();
    zones_shutdown();
    start();
    CHECK(primary()->workspaces[1].layout == LAYOUT_SPLIT_50_50);
    const AwayWindow *a = find_away(g_w[8]);
    CHECK(a != nullptr && a->zone == 1); // Zone 4 of the grid is past the end: the last one
    CHECK(zones_show_workspace(primary()->handle, 1) == nullptr);
    check_nothing_stranded();
    CHECK(zones_find_window(g_w[8], nullptr, nullptr, nullptr) && zones_find_window(g_w[10], nullptr, nullptr, nullptr));
    CHECK(zones_show_workspace(primary()->handle, 0) == nullptr);

    // A monitor it does not know: everything is arranged as without a session
    CHECK(session_save_now());
    s = edit_file();
    wcscpy(s->monitors[0].monitor_id, L"\\\\?\\DISPLAY#Gone");
    wcscpy(s->monitors[0].device_name, L"\\\\.\\DISPLAY99");
    rewrite();
    zones_shutdown();
    start();
    CHECK(zones_session_restored() == 0);
    check_nothing_stranded();

    // A desktop it does not know
    begin(true, RESTORE_SESSION_RUNNING);
    build_scene();
    CHECK(session_save_now());
    s = edit_file();
    s->monitors[0].desktop = DESKTOP_C;
    rewrite();
    zones_shutdown();
    start();
    CHECK(zones_session_restored() == 0);
    check_nothing_stranded();
    puts("PASS removed layout, zone past the end, unknown monitor and desktop");
}

static void test_dynamic(void) {
    begin(false, RESTORE_SESSION_RUNNING);
    MonitorZones *mon = primary();
    zones_set_layout(mon->handle, LAYOUT_BSP);
    HWND d[4] = {};
    for (size_t i = 0; i < 4; i++) {
        d[i] = window();
        zones_on_window_shown(d[i]);
    }
    zones_resize_zone(mon->handle, 1, 0, true); // Sizes of its own
    CHECK(zones_session_capture(&g_before, false));
    quit_and_start();
    check_same_as_before();
    check_nothing_stranded();

    // One saved window has been closed meanwhile: its zone closes, the others fill the screen
    CHECK(session_save_now());
    zones_shutdown();
    DestroyWindow(d[3]);
    pump();
    start();
    CHECK(mon->zone_count == 3 && zones_session_restored() == 3);
    double area = 0.0;
    for (size_t z = 0; z < mon->zone_count; z++) {
        area += mon->zones[z].rect.w * mon->zones[z].rect.h;
        CHECK(mon->zones[z].count == 1);
    }
    CHECK(fabs(area - 1.0) < 1e-6);

    // Zones that no longer tile: the windows join one after the other
    CHECK(session_save_now());
    Session *s = edit_file();
    s->workspaces[0].rects[0] = (SessionRect){ 0.0, 0.0, 0.8, 0.8 }; // Overlaps the others
    rewrite();
    zones_shutdown();
    start();
    CHECK(mon->layout == LAYOUT_BSP && mon->zone_count == 3);
    for (size_t i = 0; i < 3; i++) {
        CHECK(zones_find_window(d[i], nullptr, nullptr, nullptr));
    }
    check_nothing_stranded();
    puts("PASS dynamic layouts: sizes, a closed window, zones that no longer tile");
}

static void test_damaged_files(void) {
    static char big[SESSION_MAX_FILE_BYTES + 16];
    begin(false, RESTORE_SESSION_RUNNING);
    build_scene();
    CHECK(session_save_now());
    size_t len = read_file(g_text, sizeof(g_text));
    static char good[SESSION_MAX_FILE_BYTES];
    memcpy(good, g_text, len);

    const char *wrong_version = "version = 2\nmonitor_count = 0\nworkspace_count = 0\nwindow_count = 0\n";
    for (int variant = 0; variant < 5; variant++) {
        if (variant == 0) {
            write_file_bytes("", 0);
        } else if (variant == 1) {
            write_file_bytes(good, len / 2); // Cut short
        } else if (variant == 2) {
            size_t cut = (size_t)(strstr(good, "\n[[windows]]") - good); // At a table: still parses
            CHECK(cut > 0 && cut < len);
            write_file_bytes(good, cut);
        } else if (variant == 3) {
            memset(big, '#', sizeof(big));
            write_file_bytes(big, sizeof(big));
        } else {
            write_file_bytes(wrong_version, strlen(wrong_version));
        }
        zones_shutdown();
        zones_recover_orphaned_windows();
        zones_init();
        CHECK(!session_load());
        zones_apply_config(&test_config, true);
        CHECK(zones_session_restored() == 0);
        check_nothing_stranded();
        for (size_t i = 0; i < 6; i++) {
            CHECK(zones_find_window(g_w[i], nullptr, nullptr, nullptr)); // Arranged as before 0.6.0
        }
    }
    puts("PASS an empty, cut, oversized or other version of session.toml is ignored");
}

static void test_second_desktop(void) {
    begin(true, RESTORE_SESSION_RUNNING);
    MonitorZones *mon = primary();
    HWND a = window();
    HWND b[3] = {};
    for (size_t i = 0; i < 3; i++) {
        b[i] = create_window(WINDOW_CLASS, L"On B", &DESKTOP_B);
    }
    zones_arrange_existing_windows(nullptr);
    CHECK(zones_find_window(a, nullptr, nullptr, nullptr));

    g_current = DESKTOP_B;
    CHECK(zones_sync_virtual_desktop());
    mon = primary();
    zones_set_layout(mon->handle, LAYOUT_COLUMNS_3);
    zones_add_window(mon->handle, 2, b[0]);
    zones_add_window(mon->handle, 2, b[1]);
    zones_add_window(mon->handle, 0, b[2]);
    CHECK(tiled_at(b[0], 2, 0) && tiled_at(b[1], 2, 1));
    g_current = DESKTOP_A;
    CHECK(zones_sync_virtual_desktop());

    kill_and_start();
    for (size_t i = 0; i < 3; i++) { // Not before its desktop is shown
        CHECK(find_stack(g_monitors, g_monitor_count, b[i], nullptr, nullptr) == nullptr && IsWindowVisible(b[i]));
    }
    CHECK(zones_find_window(a, nullptr, nullptr, nullptr));
    g_current = DESKTOP_B;
    CHECK(zones_sync_virtual_desktop());
    CHECK(primary()->layout == LAYOUT_COLUMNS_3);
    CHECK(tiled_at(b[0], 2, 0) && tiled_at(b[1], 2, 1) && tiled_at(b[2], 0, 0));
    CHECK(IsWindowVisible(b[1]) && !IsWindowVisible(b[0]));
    check_nothing_stranded();
    g_current = DESKTOP_A;
    CHECK(zones_sync_virtual_desktop());
    puts("PASS a second desktop is put back on the first switch to it, not before");
}

static void test_reopened(void) {
    begin(false, RESTORE_SESSION_REOPENED);
    MonitorZones *mon = primary();
    zones_set_layout(mon->handle, LAYOUT_COLUMNS_3);
    HWND doc_a = create_window(OTHER_CLASS, L"Doc A - Editor", nullptr);
    HWND doc_b = create_window(OTHER_CLASS, L"Doc B - Editor", nullptr);
    HWND same1 = create_window(WINDOW_CLASS, L"Same", nullptr);
    HWND same2 = create_window(WINDOW_CLASS, L"Same", nullptr);
    zones_add_window(mon->handle, 0, doc_a);
    zones_add_window(mon->handle, 1, doc_b);
    zones_add_window(mon->handle, 2, same1);
    zones_add_window(mon->handle, 0, same2);
    CHECK(session_save_now());
    char *text = g_text;
    size_t len = read_file(text, sizeof(g_text));
    text[len]  = '\0';
    CHECK(strstr(text, "Doc A - Editor") != nullptr); // Titles only with "reopened"

    // Signed out: the apps are gone, then open their windows again in another order
    zones_shutdown();
    destroy_all();
    start();
    CHECK(zones_session_restored() == 0);
    HWND new_b = create_window(OTHER_CLASS, L"Doc B - Editor", nullptr);
    zones_on_window_shown(new_b);
    HWND new_a = create_window(OTHER_CLASS, L"Doc A", nullptr); // Its title has changed a little
    zones_on_window_shown(new_a);
    HWND new_s1 = create_window(WINDOW_CLASS, L"Same", nullptr);
    zones_on_window_shown(new_s1);
    HWND new_s2 = create_window(WINDOW_CLASS, L"Same", nullptr);
    zones_on_window_shown(new_s2);
    CHECK(tiled_at(new_b, 1, 0) && tiled_at(new_a, 0, 0));
    HMONITOR at = nullptr;
    size_t z1 = 0, z2 = 0;
    CHECK(zones_find_window(new_s1, &at, &z1, nullptr) && zones_find_window(new_s2, &at, &z2, nullptr));
    CHECK(z1 == 0 && z2 == 2); // Alike windows by the order they were saved in: zone 1 came first
    check_nothing_stranded();

    // Two UWP apps: same process, class and title, told apart by their AUMID
    zones_set_layout(mon->handle, LAYOUT_COLUMNS_3);
    destroy_all();
    zones_shutdown();
    start();
    HWND one = create_window(OTHER_CLASS, L"App", nullptr), two = create_window(OTHER_CLASS, L"App", nullptr);
    set_aumid(one, L"WMStack.Test.One");
    set_aumid(two, L"WMStack.Test.Two");
    zones_add_window(mon->handle, 0, one);
    zones_add_window(mon->handle, 2, two);
    CHECK(session_save_now());
    zones_shutdown();
    destroy_all();
    start();
    HWND new_two = create_window(OTHER_CLASS, L"App", nullptr);
    set_aumid(new_two, L"WMStack.Test.Two");
    zones_on_window_shown(new_two);
    CHECK(tiled_at(new_two, 2, 0));

    // After restore_session_wait, a window is placed as any new one
    g_offer_until = 0;
    HWND late = create_window(OTHER_CLASS, L"App", nullptr);
    set_aumid(late, L"WMStack.Test.One");
    zones_on_window_shown(late);
    for (size_t i = 0; g_offer != nullptr && i < g_offer->window_count; i++) {
        CHECK(g_offer_state[i] != OFFER_REOPEN);
    }
    CHECK(zones_find_window(late, nullptr, nullptr, nullptr));
    check_nothing_stranded();

    // Without "reopened", no titles on disk
    test_config.restore_session = RESTORE_SESSION_RUNNING;
    CHECK(session_save_now());
    len       = read_file(text, sizeof(g_text));
    text[len] = '\0';
    CHECK(strstr(text, "title =") == nullptr && strstr(text, "aumid =") == nullptr);
    puts("PASS reopened windows: by title, by saved order, by AUMID, and not after the wait");
}

// While Windows signs out it does not say which desktop a window is on
static void test_sign_out(void) {
    begin(true, RESTORE_SESSION_RUNNING);
    build_scene();
    CHECK(zones_session_capture(&g_before, false));
    CHECK(place_in(&g_before, g_w[6]).floating);
    g_no_answer = true;
    check_same_as_before();
    g_no_answer = false;
    puts("PASS signing out loses no window, floating ones included");
}

// main.c writes the session before it restores every window, which empties the workspaces
static void test_save_on_quit(void) {
    begin(false, RESTORE_SESSION_RUNNING);
    build_scene();
    session_finish();
    zones_shutdown();
    Session *s = edit_file();
    size_t away = 0;
    for (size_t i = 0; i < s->window_count; i++) {
        away += s->windows[i].workspace == 1;
    }
    CHECK(away == 3);
    CHECK(!session_save_now()); // Nothing is written after the last save
    puts("PASS the save on quit still has the workspaces");
}

int main(void) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wchar_t name[64];
    swprintf(name, 64, L"WMStackSessionTest%lu", GetCurrentProcessId());
    HDESK desktop = CreateDesktopW(name, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    CHECK(desktop != nullptr && SetThreadDesktop(desktop)); // Before COM, which opens a window of its own
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
    isolate_files();
    CHECK(atexit(cleanup) == 0);
    WNDCLASSW wc = { .lpfnWndProc = DefWindowProcW, .hInstance = GetModuleHandleW(nullptr), .lpszClassName = WINDOW_CLASS };
    CHECK(RegisterClassW(&wc) != 0);
    wc.lpszClassName = OTHER_CLASS;
    CHECK(RegisterClassW(&wc) != 0);

    test_round_trip();
    test_reused_handle();
    test_fallbacks();
    test_dynamic();
    test_damaged_files();
    test_second_desktop();
    test_reopened();
    test_sign_out();
    test_save_on_quit(); // Last: no save is written after it
    puts("PASS all session checks");
    return 0;
}
