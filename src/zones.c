#include "zones.h"
#include "desktops.h"
#include "hooks.h"
#include "motion.h"
#include "tiles.h"

#include <ctype.h>
#include <dwmapi.h>
#include <objbase.h>
#include <propsys.h>
#include <shellapi.h>
#include <math.h>
#include <shellscalingapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

typedef struct {
    wchar_t name[64];
    size_t  zone_count;
    Zone    zones[MAX_ZONES_PER_LAYOUT];
} LayoutPreset;

static LayoutPreset g_layouts[MAX_LAYOUTS] = {};
static size_t       g_layout_count         = 0;
static LayoutId     g_default_layout       = LAYOUT_SPLIT_50_50;

constexpr size_t MAX_WINDOW_STATES = 256;

typedef enum : int {
    TITLE_BAR_UNDECIDED, // The config has not been asked yet
    TITLE_BAR_SHOW,
    TITLE_BAR_HIDE,      // While the window is tiled
} TitleBarChoice;

typedef struct {
    HWND     hwnd;
    RECT     original_rect;
    bool     has_original_rect;
    bool     is_floating;
    bool     is_fullscreen;
    RECT     pre_fullscreen_rect;
    bool     has_pre_fullscreen_rect;
    HMONITOR last_hmon;
    size_t   last_zone_idx;
    bool     has_last_zone;
    GUID     last_desktop_id;
    bool     has_last_desktop;
    size_t   last_workspace;
    bool     detached;          // Left its zone by being minimized or hidden; returns there when shown
    bool     minimized_in_zone; // Minimized together with others (Show Desktop); still in its stack
    bool     made_topmost;      // By zones_toggle_always_on_top
    TitleBarChoice title_bar;
    bool      title_bar_fixed;  // Chosen with the shortcut or by the app, so the config no longer matters
    ULONGLONG maximizing_until; // Told to maximize, which it may not have done yet
    // For dynamic layouts
    Zone      last_rect;        // Of the zone it goes back to
    Zone      last_space;       // What that zone was cut from
    bool      last_alone;       // It had that zone to itself
    bool      crowded;          // Stacked only because there was no room for another zone
    TileSize  least;            // The smallest size its app allows, in inches
    ULONGLONG least_tick;
    UINT      least_dpi;
} WindowState;

static WindowState g_win_states[MAX_WINDOW_STATES] = {};
static size_t      g_win_state_count               = 0;

static WindowState *find_window_state(HWND hwnd) {
    if (hwnd == nullptr) {
        return nullptr;
    }
    for (size_t i = 0; i < g_win_state_count; i++) {
        if (g_win_states[i].hwnd == hwnd) {
            return &g_win_states[i];
        }
    }
    return nullptr;
}

static WindowState *get_or_create_window_state(HWND hwnd) {
    WindowState *existing = find_window_state(hwnd);
    if (existing != nullptr) {
        return existing;
    }
    if (hwnd == nullptr) {
        return nullptr;
    }

    // Prune dead HWNDs before appending
    for (size_t i = 0; i < g_win_state_count;) {
        if (!IsWindow(g_win_states[i].hwnd)) {
            g_win_states[i] = g_win_states[--g_win_state_count];
        } else {
            i++;
        }
    }

    if (g_win_state_count >= MAX_WINDOW_STATES) {
        return nullptr;
    }
    WindowState *st = &g_win_states[g_win_state_count++];
    *st             = (WindowState){ .hwnd = hwnd };
    return st;
}

static void remove_window_state(HWND hwnd) {
    if (hwnd == nullptr) {
        return;
    }
    for (size_t i = 0; i < g_win_state_count; i++) {
        if (g_win_states[i].hwnd == hwnd) {
            g_win_states[i] = g_win_states[--g_win_state_count];
            return;
        }
    }
}

static bool is_window_floating(HWND hwnd) {
    WindowState *st = find_window_state(hwnd);
    return (st != nullptr && st->is_floating);
}

// Remember where a window was before it was tiled, so floating it can put it back
static WindowState *remember_original_rect(HWND hwnd) {
    WindowState *st = get_or_create_window_state(hwnd);
    if (st != nullptr && !st->has_original_rect) {
        st->has_original_rect = GetWindowRect(hwnd, &st->original_rect) != 0;
    }
    return st;
}

static void init_builtin_layouts(LONG uniwindow_pad) {
    g_layout_count = LAYOUT_BUILTIN_COUNT;

    g_layouts[LAYOUT_SPLIT_50_50] = (LayoutPreset){
        .name       = L"50/50 Split",
        .zone_count = 2,
        .zones      = {
            { .x = 0.0, .y = 0.0, .w = 0.5, .h = 1.0, .padding_px = 0 },
            { .x = 0.5, .y = 0.0, .w = 0.5, .h = 1.0, .padding_px = 0 },
        },
    };
    g_layouts[LAYOUT_COLUMNS_3] = (LayoutPreset){
        .name       = L"3-Column",
        .zone_count = 3,
        .zones      = {
            { .x = 0.0,       .y = 0.0, .w = 1.0 / 3.0, .h = 1.0, .padding_px = 0 },
            { .x = 1.0 / 3.0, .y = 0.0, .w = 1.0 / 3.0, .h = 1.0, .padding_px = 0 },
            { .x = 2.0 / 3.0, .y = 0.0, .w = 1.0 / 3.0, .h = 1.0, .padding_px = 0 },
        },
    };
    g_layouts[LAYOUT_MAIN_60_40_STACK] = (LayoutPreset){
        .name       = L"60/40 Main + Stacked Side",
        .zone_count = 3,
        .zones      = {
            { .x = 0.0, .y = 0.0, .w = 0.6, .h = 1.0, .padding_px = 0 },
            { .x = 0.6, .y = 0.0, .w = 0.4, .h = 0.5, .padding_px = 0 },
            { .x = 0.6, .y = 0.5, .w = 0.4, .h = 0.5, .padding_px = 0 },
        },
    };
    g_layouts[LAYOUT_GRID_2X2] = (LayoutPreset){
        .name       = L"2x2 Grid",
        .zone_count = 4,
        .zones      = {
            { .x = 0.0, .y = 0.0, .w = 0.5, .h = 0.5, .padding_px = 0 },
            { .x = 0.5, .y = 0.0, .w = 0.5, .h = 0.5, .padding_px = 0 },
            { .x = 0.0, .y = 0.5, .w = 0.5, .h = 0.5, .padding_px = 0 },
            { .x = 0.5, .y = 0.5, .w = 0.5, .h = 0.5, .padding_px = 0 },
        },
    };
    g_layouts[LAYOUT_UNIWINDOW] = (LayoutPreset){
        .name       = L"Uniwindow",
        .zone_count = 1,
        .zones      = {
            { .x = 0.0, .y = 0.0, .w = 1.0, .h = 1.0, .padding_px = uniwindow_pad },
        },
    };

    // Only for their pictures and the share of the main zone: the real zones depend on the windows
    g_layouts[LAYOUT_MASTER_STACK] = (LayoutPreset){ .name = L"Master-Stack", .zone_count = 4 };
    tiles_main_stack(g_layouts[LAYOUT_MASTER_STACK].zones, 4, 0.6);
    g_layouts[LAYOUT_BSP] = (LayoutPreset){
        .name       = L"BSP",
        .zone_count = 4,
        .zones      = {
            { .x = 0.0,  .y = 0.0, .w = 0.5,  .h = 1.0 },
            { .x = 0.5,  .y = 0.0, .w = 0.5,  .h = 0.5 },
            { .x = 0.5,  .y = 0.5, .w = 0.25, .h = 0.5 },
            { .x = 0.75, .y = 0.5, .w = 0.25, .h = 0.5 },
        },
    };
}

static bool ascii_ieq(const char *a, const char *b) {
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

static bool try_resolve_layout_by_name(const char *name, LayoutId *out_layout) {
    if (name == nullptr || name[0] == '\0') {
        return false;
    }

    if (ascii_ieq(name, "split_50_50") || ascii_ieq(name, "50/50") || ascii_ieq(name, "50/50 Split")) {
        *out_layout = LAYOUT_SPLIT_50_50;
        return true;
    }
    if (ascii_ieq(name, "columns_3") || ascii_ieq(name, "3-column") || ascii_ieq(name, "3_column")) {
        *out_layout = LAYOUT_COLUMNS_3;
        return true;
    }
    if (ascii_ieq(name, "main_60_40") || ascii_ieq(name, "60/40") || ascii_ieq(name, "60/40 Main + Stacked Side")) {
        *out_layout = LAYOUT_MAIN_60_40_STACK;
        return true;
    }
    if (ascii_ieq(name, "grid_2x2") || ascii_ieq(name, "2x2") || ascii_ieq(name, "2x2 Grid")) {
        *out_layout = LAYOUT_GRID_2X2;
        return true;
    }
    if (ascii_ieq(name, "uniwindow")) {
        *out_layout = LAYOUT_UNIWINDOW;
        return true;
    }

    wchar_t wide[64] = {};
    MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, 64);
    wide[63] = L'\0';

    // Custom layouts first: one may have been called BSP before WMStack had a layout of that name
    for (size_t n = 0; n < g_layout_count; n++) {
        size_t i = (n + LAYOUT_BUILTIN_COUNT) % g_layout_count;
        if (_wcsicmp(g_layouts[i].name, wide) == 0) {
            *out_layout = (LayoutId)i;
            return true;
        }
    }
    if (ascii_ieq(name, "master_stack")) {
        *out_layout = LAYOUT_MASTER_STACK;
        return true;
    }

    return false;
}

static LayoutId resolve_layout_by_name(const char *name) {
    LayoutId out = LAYOUT_SPLIT_50_50;
    try_resolve_layout_by_name(name, &out);
    return out;
}

constexpr size_t MAX_INTERNAL_WINDOWS = 32;

static MonitorZones g_monitors[MAX_MONITORS]            = {};
static size_t       g_monitor_count                     = 0;
static HWND         g_internal_hwnds[MAX_INTERNAL_WINDOWS] = {};
static size_t       g_internal_count                    = 0;
static HMONITOR     g_selected_hmon                     = nullptr;
static size_t       g_selected_zone_idx                 = 0;
static bool         g_has_selection                     = false;

// The active arrays stay in place for callers; snapshots are copied only on a switch.
typedef struct DesktopState {
    GUID id;
    MonitorZones monitors[MAX_MONITORS];
    size_t monitor_count;
    HMONITOR selected_hmon;
    size_t selected_zone_idx;
    bool has_selection;
    struct DesktopState *next;
} DesktopState;

static DesktopState *g_desktops = nullptr;
static DesktopState *g_active_desktop = nullptr;
static bool g_desktop_ready = false;
static bool g_virtual_desktops = true;
static ULONGLONG g_last_desktop_reconcile = 0;

static bool hidden_on_active_desktop(HWND hwnd);
static bool just_shown_on_active_desktop(HWND hwnd);
static ZoneStack *find_stack(MonitorZones *monitors, size_t count, HWND hwnd, size_t *out_mon, size_t *out_zone);
static bool remove_window_from_all_zones_ex(HWND hwnd, bool focus_replacement);
static void settle_tiles(void);
static UINT monitor_dpi(HMONITOR hmon);
static double tiles_aspect(const MonitorZones *mon);
static size_t restore_session_here(LayoutId targets[static MAX_MONITORS], bool has_target[static MAX_MONITORS],
                                   HMONITOR *selected_hmon, size_t *selected_zone);
static bool reopen_from_session(HWND hwnd, bool *stacked);

// The session that session.c offered (see "Session restore" further down)
typedef enum : uint8_t {
    OFFER_WAITING = 0, // Its desktop has not been shown yet
    OFFER_USED,
    OFFER_REOPEN,      // Not found; an app may open it again
    OFFER_DROPPED,
} OfferState;

static const Session *g_offer = nullptr;
static OfferState     g_offer_state[SESSION_MAX_WINDOWS];
static bool           g_offer_monitor_done[SESSION_MAX_MONITORS];
static ULONGLONG      g_offer_until      = 0; // Reopened windows are matched until then
static size_t         g_session_restored = 0;

bool zones_layout_is_dynamic(LayoutId layout) {
    return layout == LAYOUT_MASTER_STACK || layout == LAYOUT_BSP;
}

static GUID active_desktop_id(void) {
    return g_active_desktop != nullptr ? g_active_desktop->id : (GUID){};
}

// Where a window goes back to
static void remember_place(WindowState *st, const MonitorZones *mon, size_t zone_idx) {
    st->last_hmon        = mon->handle;
    st->last_zone_idx    = zone_idx;
    st->has_last_zone    = true;
    st->has_last_desktop = g_active_desktop != nullptr;
    st->last_desktop_id  = active_desktop_id();
    st->last_workspace   = mon->workspace;
    st->last_rect        = mon->zones[zone_idx].rect;
    st->last_alone       = mon->zones[zone_idx].count <= 1;
    if (mon->layout == LAYOUT_BSP) {
        Zone rects[MAX_ZONES_PER_LAYOUT] = {};
        for (size_t i = 0; i < mon->zone_count; i++) {
            rects[i] = mon->zones[i].rect;
        }
        st->last_space = tiles_bounds(rects, tiles_family(rects, mon->zone_count, zone_idx, tiles_aspect(mon)));
    }
}

// The monitor of that place, or nullptr if the place is not on screen now
static MonitorZones *remembered_monitor(const WindowState *st) {
    GUID desktop = active_desktop_id();
    if (!st->has_last_zone ||
        (g_virtual_desktops &&
         (!st->has_last_desktop || memcmp(&st->last_desktop_id, &desktop, sizeof(GUID)) != 0))) {
        return nullptr;
    }
    MonitorZones *mon = zones_get_monitor(st->last_hmon);
    bool there = mon != nullptr && mon->workspace == st->last_workspace &&
                 (st->last_zone_idx < mon->zone_count || zones_layout_is_dynamic(mon->layout));
    return there ? mon : nullptr;
}

// The windows of the workspaces that are not shown, in the order of their stacks. They are hidden like
// the inactive windows of a stack, and in the same journal.
constexpr size_t MAX_AWAY = 1024;
constexpr size_t NO_ZONE  = SIZE_MAX;

typedef struct {
    HWND   hwnd;
    GUID   desktop;
    size_t slot;      // Of its monitor in g_monitors
    size_t workspace;
    size_t zone;      // NO_ZONE if it is not tiled
    bool   active;    // In front of its stack
    bool   parked;    // Visible elsewhere, because its monitor is unplugged; goes back when that returns
    bool   hide_next; // By hide_away_windows()
} AwayWindow;

static AwayWindow g_away[MAX_AWAY] = {};
static size_t     g_away_count     = 0;

static AwayWindow *find_away(HWND hwnd) {
    for (size_t i = 0; i < g_away_count; i++) {
        if (g_away[i].hwnd == hwnd && !g_away[i].parked) {
            return &g_away[i];
        }
    }
    return nullptr;
}

static bool is_owned_by(HWND hwnd, HWND owner) {
    while (hwnd != nullptr && (hwnd = GetWindow(hwnd, GW_OWNER)) != owner) {}
    return hwnd != nullptr;
}

// Of a dialog or tool window, the window on another workspace that it belongs to
static AwayWindow *find_away_owner(HWND hwnd) {
    AwayWindow *away = nullptr;
    while (away == nullptr && (hwnd = GetWindow(hwnd, GW_OWNER)) != nullptr) {
        away = find_away(hwnd);
    }
    return away;
}

static bool is_away_from(const AwayWindow *a, const MonitorZones *mon) {
    GUID desktop = active_desktop_id();
    return a->slot == (size_t)(mon - g_monitors) && memcmp(&a->desktop, &desktop, sizeof(GUID)) == 0;
}

static void drop_away(size_t i) {
    memmove(&g_away[i], &g_away[i + 1], (--g_away_count - i) * sizeof(g_away[0]));
}

static void forget_away(HWND hwnd) {
    for (size_t i = g_away_count; i-- > 0;) {
        if (g_away[i].hwnd == hwnd) {
            drop_away(i);
        }
    }
}

static void put_away(HWND hwnd, const MonitorZones *mon, size_t workspace, size_t zone, bool active) {
    if (g_away_count < MAX_AWAY) {
        g_away[g_away_count++] = (AwayWindow){
            .hwnd = hwnd, .desktop = active_desktop_id(), .slot = (size_t)(mon - g_monitors),
            .workspace = workspace, .zone = zone, .active = active, .hide_next = true,
        };
    }
}

static bool window_on_active_desktop(HWND hwnd) {
    if (!g_virtual_desktops) {
        return true;
    }
    if (!g_desktop_ready || g_active_desktop == nullptr) {
        return false;
    }
    GUID id = {};
    if (desktops_get_window_id(hwnd, &id)) {
        return memcmp(&id, &g_active_desktop->id, sizeof(id)) == 0 &&
               (!IsWindowVisible(hwnd) || desktops_is_window_current(hwnd));
    }
    // SW_HIDE can remove the shell's desktop view. Use ownership recorded before
    // WMStack hid this exact window; a successfully queried different GUID still wins.
    return hidden_on_active_desktop(hwnd) || just_shown_on_active_desktop(hwnd);
}

static bool window_is_cloaked(HWND hwnd) {
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
           cloaked != 0;
}

static bool stack_focus(HWND hwnd) {
    return window_on_active_desktop(hwnd) && SetForegroundWindow(hwnd) != 0;
}

// ---------------------------------------------------------------------------
// Hidden-window journal
//
// Stacked windows are hidden with SW_HIDE, which also removes them from the taskbar and
// Alt+Tab. The crash handlers show them again, but nothing runs if WMStack is killed
// (Task Manager, power loss). Every window WMStack hides is therefore recorded in
// %APPDATA%\wmstack\hidden-windows.bin, and the next run shows any that are still hidden.
// ---------------------------------------------------------------------------

constexpr size_t   MAX_HIDDEN        = 1024;
constexpr uint32_t JOURNAL_MAGIC     = 0x48534D57u; // 'WMSH'
constexpr uint32_t JOURNAL_VERSION   = 1;
constexpr size_t   JOURNAL_CLASS_LEN = 64;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t count;
    uint32_t reserved;
} JournalHeader;

typedef struct {
    uint64_t hwnd;
    uint32_t pid;
    uint32_t reserved;
    wchar_t  class_name[JOURNAL_CLASS_LEN];
} JournalEntry;

static JournalEntry g_hidden[MAX_HIDDEN] = {};
static size_t       g_hidden_count       = 0;
static GUID         g_hidden_desktops[MAX_HIDDEN] = {};

// Windows without their title bar have a journal of their own, title-bars.bin, because the one above
// is only about windows that are not visible
static JournalEntry g_bare[MAX_HIDDEN] = {};
static size_t       g_bare_count       = 0;

// Shown again by zones_recover_orphaned_windows() at the start. The shell may not know their desktop for a
// moment, so session restore needs to know that they were hidden by WMStack.
static JournalEntry g_recovered[MAX_HIDDEN] = {};
static size_t       g_recovered_count       = 0;

static bool update_title_bar(HWND hwnd);

// Windows WMStack has just shown again. The shell may still answer from their old desktop view
// for a moment, then know nothing until it has built the new one.
constexpr size_t    MAX_JUST_SHOWN      = 16;
constexpr ULONGLONG JUST_SHOWN_GRACE_MS = 2000;
typedef struct {
    HWND      hwnd;
    DWORD     pid;
    GUID      desktop;
    ULONGLONG until;
} JustShown;

static JustShown g_just_shown[MAX_JUST_SHOWN] = {};
static size_t    g_just_shown_next            = 0;

static void remember_just_shown(HWND hwnd, GUID desktop) {
    size_t slot = g_just_shown_next;
    for (size_t i = 0; i < MAX_JUST_SHOWN; i++) {
        if (g_just_shown[i].hwnd == hwnd) {
            slot = i;
        }
    }
    if (slot == g_just_shown_next) {
        g_just_shown_next = (g_just_shown_next + 1) % MAX_JUST_SHOWN;
    }
    g_just_shown[slot] = (JustShown){ .hwnd = hwnd, .desktop = desktop, .until = GetTickCount64() + JUST_SHOWN_GRACE_MS };
    GetWindowThreadProcessId(hwnd, &g_just_shown[slot].pid);
}

static bool just_shown_on_active_desktop(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    for (size_t i = 0; i < MAX_JUST_SHOWN; i++) {
        const JustShown *s = &g_just_shown[i];
        if (s->hwnd == hwnd && s->pid == pid && GetTickCount64() < s->until && IsWindowVisible(hwnd)) {
            return memcmp(&s->desktop, &g_active_desktop->id, sizeof(GUID)) == 0;
        }
    }
    return false;
}

static bool hidden_on_active_desktop(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    for (size_t i = 0; i < g_hidden_count; i++) {
        JournalEntry *entry = &g_hidden[i];
        if (entry->hwnd == (uint64_t)(uintptr_t)hwnd && entry->pid == pid && IsWindow(hwnd) &&
            memcmp(&g_hidden_desktops[i], &g_active_desktop->id, sizeof(GUID)) == 0) {
            wchar_t cls[JOURNAL_CLASS_LEN] = {};
            GetClassNameW(hwnd, cls, (int)JOURNAL_CLASS_LEN);
            return wcscmp(cls, entry->class_name) == 0;
        }
    }
    return false;
}

static bool appdata_wmstack_path(const wchar_t *filename, wchar_t *out, size_t cap, bool create_dir) {
    wchar_t appdata[MAX_PATH] = {};
    DWORD len = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return false;
    }
    if (create_dir) {
        wchar_t dir[MAX_PATH] = {};
        if (swprintf(dir, MAX_PATH, L"%ls\\wmstack", appdata) < 0) {
            return false;
        }
        CreateDirectoryW(dir, nullptr); // Fails harmlessly if it already exists
    }
    return swprintf(out, cap, L"%ls\\wmstack\\%ls", appdata, filename) > 0;
}

static const wchar_t *const HIDDEN_JOURNAL = L"hidden-windows.bin";
static const wchar_t *const BARE_JOURNAL   = L"title-bars.bin";

constexpr size_t MAX_SAVED_MONITOR_LAYOUTS = 128; // One per monitor and workspace

typedef struct {
    wchar_t monitor_id[256];
    char    layout_name[64];
} SavedMonitorLayout;

constexpr size_t MAX_SAVED_ZONE_OVERRIDES = 128;

typedef struct {
    wchar_t monitor_id[256];
    char    layout_name[64];
    size_t  zone_count;
    Zone    zones[MAX_ZONES_PER_LAYOUT];
} SavedZoneOverride;

static SavedMonitorLayout g_saved_layouts[MAX_SAVED_MONITOR_LAYOUTS]   = {};
static size_t             g_saved_layout_count                         = 0;
static SavedZoneOverride  g_saved_overrides[MAX_SAVED_ZONE_OVERRIDES]  = {};
static size_t             g_saved_override_count                       = 0;
static bool               g_saved_layouts_loaded                       = false;

static bool parse_quoted_toml_str(const char **cursor, const char *end, char *out, size_t cap) {
    const char *p = *cursor;
    if (p >= end || *p != '"' || out == nullptr || cap == 0) {
        return false;
    }
    p++;
    size_t used = 0;
    while (p < end && *p != '"') {
        char ch = *p++;
        if (ch == '\\') {
            if (p >= end) {
                return false;
            }
            ch = *p++;
        }
        if (used + 1 < cap) {
            out[used++] = ch;
        }
    }
    if (p >= end || *p != '"') {
        return false;
    }
    out[used] = '\0';
    *cursor   = p + 1;
    return true;
}

static void state_load_layouts(void) {
    if (g_saved_layouts_loaded) {
        return;
    }
    g_saved_layouts_loaded = true;
    g_saved_layout_count   = 0;
    g_saved_override_count = 0;

    wchar_t path[MAX_PATH] = {};
    if (!appdata_wmstack_path(L"state.toml", path, MAX_PATH, false)) {
        return;
    }

    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        return;
    }

    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(f, &size) || size.QuadPart <= 0 || size.QuadPart > 65536) {
        CloseHandle(f);
        return;
    }

    size_t len = (size_t)size.QuadPart;
    char *buf  = (char *)malloc(len + 1);
    if (buf == nullptr) {
        CloseHandle(f);
        return;
    }

    DWORD bytes = 0;
    BOOL ok     = ReadFile(f, buf, (DWORD)len, &bytes, nullptr);
    CloseHandle(f);
    if (!ok || bytes == 0) {
        free(buf);
        return;
    }
    buf[bytes] = '\0';

    enum { SEC_NONE = 0, SEC_LAYOUTS = 1, SEC_OVERRIDES = 2 } section = SEC_NONE;
    const char *p   = buf;
    const char *end = buf + bytes;
    while (p < end) {
        const char *line_end = p;
        while (line_end < end && *line_end != '\n' && *line_end != '\r') {
            line_end++;
        }

        const char *cur = p;
        while (cur < line_end && (*cur == ' ' || *cur == '\t')) {
            cur++;
        }

        if (cur < line_end && *cur != '#') {
            if (*cur == '[') {
                constexpr size_t HDR1_LEN = sizeof("[monitor_layouts]") - 1;
                constexpr size_t HDR2_LEN = sizeof("[zone_overrides]") - 1;
                if ((size_t)(line_end - cur) >= HDR1_LEN &&
                    strncmp(cur, "[monitor_layouts]", HDR1_LEN) == 0) {
                    const char *tail = cur + HDR1_LEN;
                    while (tail < line_end && (*tail == ' ' || *tail == '\t')) tail++;
                    section = (tail == line_end || *tail == '#') ? SEC_LAYOUTS : SEC_NONE;
                } else if ((size_t)(line_end - cur) >= HDR2_LEN &&
                           strncmp(cur, "[zone_overrides]", HDR2_LEN) == 0) {
                    const char *tail = cur + HDR2_LEN;
                    while (tail < line_end && (*tail == ' ' || *tail == '\t')) tail++;
                    section = (tail == line_end || *tail == '#') ? SEC_OVERRIDES : SEC_NONE;
                } else {
                    section = SEC_NONE;
                }
            } else if (section == SEC_LAYOUTS && g_saved_layout_count < MAX_SAVED_MONITOR_LAYOUTS) {
                char key_utf8[512] = {};
                char val_utf8[64]  = {};
                if (parse_quoted_toml_str(&cur, line_end, key_utf8, sizeof(key_utf8))) {
                    while (cur < line_end && (*cur == ' ' || *cur == '\t')) cur++;
                    if (cur < line_end && *cur == '=') {
                        cur++;
                        while (cur < line_end && (*cur == ' ' || *cur == '\t')) cur++;
                        if (parse_quoted_toml_str(&cur, line_end, val_utf8, sizeof(val_utf8)) &&
                            key_utf8[0] != '\0' && val_utf8[0] != '\0') {
                            SavedMonitorLayout *entry = &g_saved_layouts[g_saved_layout_count++];
                            MultiByteToWideChar(CP_UTF8, 0, key_utf8, -1, entry->monitor_id, 256);
                            entry->monitor_id[255] = L'\0';
                            snprintf(entry->layout_name, sizeof(entry->layout_name), "%s", val_utf8);
                        }
                    }
                }
            } else if (section == SEC_OVERRIDES && g_saved_override_count < MAX_SAVED_ZONE_OVERRIDES) {
                char key_utf8[512] = {};
                char val_utf8[512] = {};
                if (parse_quoted_toml_str(&cur, line_end, key_utf8, sizeof(key_utf8))) {
                    while (cur < line_end && (*cur == ' ' || *cur == '\t')) cur++;
                    if (cur < line_end && *cur == '=') {
                        cur++;
                        while (cur < line_end && (*cur == ' ' || *cur == '\t')) cur++;
                        if (parse_quoted_toml_str(&cur, line_end, val_utf8, sizeof(val_utf8))) {
                            char *sep = strrchr(key_utf8, '|');
                            if (sep != nullptr && sep != key_utf8 && sep[1] != '\0') {
                                *sep = '\0';
                                SavedZoneOverride ov = {};
                                MultiByteToWideChar(CP_UTF8, 0, key_utf8, -1, ov.monitor_id, 256);
                                ov.monitor_id[255] = L'\0';
                                snprintf(ov.layout_name, sizeof(ov.layout_name), "%s", sep + 1);
                                const char *vp = val_utf8;
                                while (*vp != '\0' && ov.zone_count < MAX_ZONES_PER_LAYOUT) {
                                    double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
                                    int consumed = 0;
                                    if (sscanf(vp, "%lf,%lf,%lf,%lf%n", &x, &y, &w, &h, &consumed) == 4 &&
                                        consumed > 0 && w >= 0.05 && h >= 0.05) {
                                        ov.zones[ov.zone_count++] = (Zone){
                                            .x = x, .y = y, .w = w, .h = h, .padding_px = 0
                                        };
                                        vp += consumed;
                                        if (*vp == ';') vp++;
                                        else break;
                                    } else {
                                        break;
                                    }
                                }
                                if (ov.zone_count > 0) {
                                    g_saved_overrides[g_saved_override_count++] = ov;
                                }
                            }
                        }
                    }
                }
            }
        }

        p = line_end;
        while (p < end && (*p == '\r' || *p == '\n')) {
            p++;
        }
    }

    free(buf);
}

static void write_toml_escaped_str(HANDLE f, const char *s) {
    DWORD written = 0;
    WriteFile(f, "\"", 1, &written, nullptr);
    for (const char *p = s; *p != '\0'; p++) {
        if (*p == '\\' || *p == '"') {
            char esc[2] = { '\\', *p };
            WriteFile(f, esc, 2, &written, nullptr);
        } else {
            WriteFile(f, p, 1, &written, nullptr);
        }
    }
    WriteFile(f, "\"", 1, &written, nullptr);
}

static void state_save_layouts(void) {
    wchar_t path[MAX_PATH] = {};
    if (!appdata_wmstack_path(L"state.toml", path, MAX_PATH, true)) {
        return;
    }

    wchar_t tmp[MAX_PATH] = {};
    if (swprintf(tmp, MAX_PATH, L"%ls.tmp", path) < 0) {
        return;
    }

    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        return;
    }

    const char *hdr = "# WMStack persistent monitor layout state\n[monitor_layouts]\n";
    DWORD written   = 0;
    WriteFile(f, hdr, (DWORD)strlen(hdr), &written, nullptr);

    for (size_t i = 0; i < g_saved_layout_count; i++) {
        char key_utf8[512] = {};
        WideCharToMultiByte(CP_UTF8, 0, g_saved_layouts[i].monitor_id, -1,
                            key_utf8, sizeof(key_utf8), nullptr, nullptr);
        key_utf8[sizeof(key_utf8) - 1] = '\0';

        write_toml_escaped_str(f, key_utf8);
        WriteFile(f, " = ", 3, &written, nullptr);
        write_toml_escaped_str(f, g_saved_layouts[i].layout_name);
        WriteFile(f, "\n", 1, &written, nullptr);
    }

    if (g_saved_override_count > 0) {
        const char *ohdr = "\n[zone_overrides]\n";
        WriteFile(f, ohdr, (DWORD)strlen(ohdr), &written, nullptr);
        for (size_t i = 0; i < g_saved_override_count; i++) {
            const SavedZoneOverride *ov = &g_saved_overrides[i];
            char mon_utf8[512] = {};
            WideCharToMultiByte(CP_UTF8, 0, ov->monitor_id, -1,
                                mon_utf8, sizeof(mon_utf8), nullptr, nullptr);
            mon_utf8[sizeof(mon_utf8) - 1] = '\0';

            char key_utf8[600] = {};
            snprintf(key_utf8, sizeof(key_utf8), "%s|%s", mon_utf8, ov->layout_name);

            char val_utf8[512] = {};
            size_t pos         = 0;
            for (size_t z = 0; z < ov->zone_count && pos + 48 < sizeof(val_utf8); z++) {
                int n = snprintf(val_utf8 + pos, sizeof(val_utf8) - pos,
                                 "%s%.6f,%.6f,%.6f,%.6f",
                                 z > 0 ? ";" : "",
                                 ov->zones[z].x, ov->zones[z].y,
                                 ov->zones[z].w, ov->zones[z].h);
                if (n > 0) pos += (size_t)n;
            }

            write_toml_escaped_str(f, key_utf8);
            WriteFile(f, " = ", 3, &written, nullptr);
            write_toml_escaped_str(f, val_utf8);
            WriteFile(f, "\n", 1, &written, nullptr);
        }
    }

    CloseHandle(f);
    MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

// The first workspace has the plain name of the monitor, as before there were workspaces
static void saved_layout_key(const wchar_t *monitor, size_t workspace, wchar_t out[static 256]) {
    out[0] = L'\0';
    if (monitor[0] == L'\0' || (workspace == 0 ? swprintf(out, 256, L"%ls", monitor)
                                             : swprintf(out, 256, L"%ls|workspace %zu", monitor, workspace + 1)) < 0) {
        out[0] = L'\0';
    }
}

static bool lookup_saved_layout(const MonitorZones *mon, size_t workspace, LayoutId *out_layout) {
    if (mon == nullptr || out_layout == nullptr) {
        return false;
    }
    state_load_layouts();

    const wchar_t *names[2] = { mon->monitor_id, mon->device_name };
    for (size_t k = 0; k < 2; k++) {
        wchar_t key[256] = {};
        saved_layout_key(names[k], workspace, key);
        for (size_t i = 0; key[0] != L'\0' && i < g_saved_layout_count; i++) {
            if (_wcsicmp(g_saved_layouts[i].monitor_id, key) == 0) {
                return try_resolve_layout_by_name(g_saved_layouts[i].layout_name, out_layout);
            }
        }
    }
    return false;
}

static void record_saved_layout(const MonitorZones *mon, LayoutId layout) {
    if (mon == nullptr) {
        return;
    }
    state_load_layouts();

    wchar_t key[256] = {};
    saved_layout_key(mon->monitor_id[0] != L'\0' ? mon->monitor_id : mon->device_name, mon->workspace, key);
    if (key[0] == L'\0') {
        return;
    }

    const wchar_t *wname = zones_layout_name(layout);
    char utf8_name[64]   = {};
    WideCharToMultiByte(CP_UTF8, 0, wname, -1, utf8_name, sizeof(utf8_name), nullptr, nullptr);
    utf8_name[sizeof(utf8_name) - 1] = '\0';

    for (size_t i = 0; i < g_saved_layout_count; i++) {
        if (_wcsicmp(g_saved_layouts[i].monitor_id, key) == 0) {
            snprintf(g_saved_layouts[i].layout_name, sizeof(g_saved_layouts[i].layout_name), "%s", utf8_name);
            state_save_layouts();
            return;
        }
    }

    if (g_saved_layout_count < MAX_SAVED_MONITOR_LAYOUTS) {
        SavedMonitorLayout *entry = &g_saved_layouts[g_saved_layout_count++];
        wcsncpy(entry->monitor_id, key, 255);
        entry->monitor_id[255] = L'\0';
        snprintf(entry->layout_name, sizeof(entry->layout_name), "%s", utf8_name);
        state_save_layouts();
    }
}

static void get_monitor_storage_key(const wchar_t *sz_device, wchar_t *out_key, size_t out_cap) {
    if (out_key == nullptr || out_cap == 0) {
        return;
    }
    out_key[0] = L'\0';
    if (sz_device == nullptr || sz_device[0] == L'\0') {
        return;
    }

    DISPLAY_DEVICEW dd = {};
    dd.cb = sizeof(dd);
    if (EnumDisplayDevicesW(sz_device, 0, &dd, EDD_GET_DEVICE_INTERFACE_NAME) &&
        dd.DeviceID[0] != L'\0') {
        wcsncpy(out_key, dd.DeviceID, out_cap - 1);
        out_key[out_cap - 1] = L'\0';
        return;
    }

    wcsncpy(out_key, sz_device, out_cap - 1);
    out_key[out_cap - 1] = L'\0';
}

static LayoutId zones_set_layout_ex(HMONITOR hmon, LayoutId next_layout, bool save_state);

// Before a window is hidden the journal must be on disk. Taking windows off it can wait: recovery
// skips windows that are visible, so one write can cover many changes.
constexpr UINT  JOURNAL_DELAY_MS = 400;
static bool     g_journal_dirty  = false;
static UINT_PTR g_journal_timer  = 0;

static JournalEntry journal_entry(HWND hwnd) {
    JournalEntry e = { .hwnd = (uint64_t)(uintptr_t)hwnd };
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    e.pid = pid;
    GetClassNameW(hwnd, e.class_name, (int)JOURNAL_CLASS_LEN);
    return e;
}

// Window handles are recycled: only touch the window if it is still the same one
static bool journal_entry_is_current(const JournalEntry *e) {
    HWND hwnd = (HWND)(uintptr_t)e->hwnd;
    if (!IsWindow(hwnd)) {
        return false;
    }
    JournalEntry now = journal_entry(hwnd);
    return now.pid == e->pid && wcscmp(now.class_name, e->class_name) == 0;
}

static size_t journal_read(const wchar_t *filename, JournalEntry out[static MAX_HIDDEN]) {
    wchar_t path[MAX_PATH] = {};
    if (!appdata_wmstack_path(filename, path, MAX_PATH, false)) {
        return 0;
    }
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        return 0;
    }
    size_t count      = 0;
    JournalHeader hdr = {};
    DWORD bytes       = 0;
    if (ReadFile(f, &hdr, sizeof(hdr), &bytes, nullptr) && bytes == sizeof(hdr) &&
        hdr.magic == JOURNAL_MAGIC && hdr.version == JOURNAL_VERSION && hdr.count <= MAX_HIDDEN) {
        while (count < hdr.count && ReadFile(f, &out[count], sizeof(out[count]), &bytes, nullptr) &&
               bytes == sizeof(out[count])) {
            out[count++].class_name[JOURNAL_CLASS_LEN - 1] = L'\0';
        }
    }
    CloseHandle(f);
    return count;
}

static void journal_write(const wchar_t *filename, const JournalEntry *entries, size_t count) {
    wchar_t path[MAX_PATH] = {};
    if (!appdata_wmstack_path(filename, path, MAX_PATH, count > 0)) {
        return;
    }
    if (count == 0) {
        DeleteFileW(path);
        return;
    }

    // Write to a temp file and rename it over the journal so a crash never leaves a torn file
    wchar_t tmp[MAX_PATH] = {};
    if (swprintf(tmp, MAX_PATH, L"%ls.tmp", path) < 0) {
        return;
    }
    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        return;
    }

    JournalHeader hdr = {
        .magic   = JOURNAL_MAGIC,
        .version = JOURNAL_VERSION,
        .count   = (uint32_t)count,
    };
    DWORD bytes = 0;
    DWORD body  = (DWORD)(count * sizeof(JournalEntry));
    bool ok = WriteFile(f, &hdr, sizeof(hdr), &bytes, nullptr) && bytes == sizeof(hdr) &&
              WriteFile(f, entries, body, &bytes, nullptr) && bytes == body;
    CloseHandle(f);

    // No write-through: window handles do not outlive Windows, only this process
    if (!ok || !MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp);
    }
}

static void journal_save(void) {
    g_journal_dirty = false;
    if (g_journal_timer != 0) {
        KillTimer(nullptr, g_journal_timer);
        g_journal_timer = 0;
    }

    // Drop entries for windows that no longer exist
    size_t write = 0;
    for (size_t i = 0; i < g_hidden_count; i++) {
        if (IsWindow((HWND)(uintptr_t)g_hidden[i].hwnd)) {
            g_hidden_desktops[write] = g_hidden_desktops[i]; // Parallel array
            g_hidden[write++]        = g_hidden[i];
        }
    }
    g_hidden_count = write;
    journal_write(HIDDEN_JOURNAL, g_hidden, g_hidden_count);
}

static VOID CALLBACK journal_timer_proc(
    [[maybe_unused]] HWND hwnd,
    [[maybe_unused]] UINT msg,
    UINT_PTR timer_id,
    [[maybe_unused]] DWORD tick_ms
) {
    KillTimer(nullptr, timer_id);
    if (timer_id == g_journal_timer) {
        g_journal_timer = 0;
        journal_save();
    }
}

static void journal_save_later(void) {
    g_journal_dirty = true;
    if (g_journal_timer == 0) {
        g_journal_timer = SetTimer(nullptr, 0, JOURNAL_DELAY_MS, journal_timer_proc);
        if (g_journal_timer == 0) {
            journal_save();
        }
    }
}

static void hidden_track(HWND hwnd) {
    uint64_t key = (uint64_t)(uintptr_t)hwnd;
    for (size_t i = 0; i < g_hidden_count; i++) {
        if (g_hidden[i].hwnd == key) {
            return;
        }
    }
    if (g_hidden_count >= MAX_HIDDEN) {
        return;
    }

    g_hidden_desktops[g_hidden_count] = g_active_desktop != nullptr ? g_active_desktop->id : (GUID){};
    g_hidden[g_hidden_count++] = journal_entry(hwnd);
    g_journal_dirty = true;
}

static bool hidden_is_tracked(HWND hwnd) {
    for (size_t i = 0; i < g_hidden_count; i++) {
        if (g_hidden[i].hwnd == (uint64_t)(uintptr_t)hwnd) {
            return true;
        }
    }
    return false;
}

static void hidden_untrack(HWND hwnd) {
    GUID id = {};
    // Showing a hidden window does not immediately recreate its shell desktop view.
    // Retain its validated ownership until that view can be queried again. Visible
    // journal entries are harmless: crash recovery already skips visible windows.
    if (g_virtual_desktops && IsWindow(hwnd) && IsWindowVisible(hwnd) &&
        !desktops_get_window_id(hwnd, &id)) {
        return;
    }
    uint64_t key = (uint64_t)(uintptr_t)hwnd;
    for (size_t i = 0; i < g_hidden_count; i++) {
        if (g_hidden[i].hwnd == key) {
            if (IsWindow(hwnd) && IsWindowVisible(hwnd)) {
                remember_just_shown(hwnd, g_hidden_desktops[i]);
            }
            g_hidden[i] = g_hidden[--g_hidden_count];
            g_hidden_desktops[i] = g_hidden_desktops[g_hidden_count];
            journal_save_later();
            return;
        }
    }
}

// While held, windows to hide are only collected, so one journal write covers all of them
static bool   g_hide_held                = false;
static HWND   g_hide_queue[MAX_HIDDEN]   = {};
static size_t g_hide_queue_count         = 0;

static RECT outer_rect_in_zone(HWND hwnd, HMONITOR hmon, RECT target, RECT *out_insets);

static bool is_window_above(HWND upper, HWND lower) {
    for (HWND h = GetWindow(lower, GW_HWNDPREV); h != nullptr; h = GetWindow(h, GW_HWNDPREV)) {
        if (h == upper) {
            return true;
        }
    }
    return false;
}

// stacked_windows = "behind": an inactive window sits right below the active one, in the same place
static void tuck_behind_active(HWND hwnd) {
    size_t mon_idx = 0, zone_idx = 0;
    const ZoneStack *z = find_stack(g_monitors, g_monitor_count, hwnd, &mon_idx, &zone_idx);
    if (z == nullptr || z->windows[z->active_idx] == hwnd || !g_monitors[mon_idx].connected ||
        IsHungAppWindow(hwnd)) {
        return;
    }
    if (!IsWindowVisible(hwnd)) {
        ShowWindow(hwnd, SW_SHOWNA);
        hidden_untrack(hwnd);
    }
    if (IsIconic(hwnd)) {
        return;
    }
    if (IsZoomed(hwnd)) {
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }
    motion_cancel(hwnd);
    update_title_bar(hwnd);

    HWND active = z->windows[z->active_idx];
    RECT insets = {};
    RECT outer  = outer_rect_in_zone(hwnd, g_monitors[mon_idx].handle,
                                     zones_compute_pixel_rect(g_monitors[mon_idx].work_area, z->rect), &insets);
    UINT flags  = SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    HWND after  = active;
    if (!is_window_above(hwnd, active)) {
        flags |= SWP_NOZORDER; // Keeps the Alt+Tab order of the windows further down
    } else if ((GetWindowLongPtrW(active, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0 &&
               (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) {
        after = HWND_TOP; // Directly below an always-on-top window it would become one itself
    }
    SetWindowPos(hwnd, after, outer.left, outer.top, outer.right - outer.left, outer.bottom - outer.top, flags);
}

static void tuck_all_behind(const ZoneStack *z) {
    for (size_t i = 0; config_get()->stack_behind && i < z->count; i++) {
        if (i != z->active_idx && window_on_active_desktop(z->windows[i])) {
            tuck_behind_active(z->windows[i]);
        }
    }
}

static void stack_hide(HWND hwnd) {
    if (hwnd == nullptr || !IsWindow(hwnd) || !window_on_active_desktop(hwnd)) {
        return;
    }
    if (config_get()->stack_behind) {
        tuck_behind_active(hwnd);
        return;
    }
    // Record before hiding so the window is never hidden without a journal entry
    hidden_track(hwnd);
    if (g_hide_held && g_hide_queue_count < MAX_HIDDEN) {
        g_hide_queue[g_hide_queue_count++] = hwnd;
        return;
    }
    if (g_journal_dirty) {
        journal_save();
    }
    ShowWindow(hwnd, SW_HIDE);
}

static void release_held_hides(void) {
    g_hide_held = false;
    if (g_hide_queue_count > 0 && g_journal_dirty) {
        journal_save();
    }
    for (size_t i = 0; i < g_hide_queue_count; i++) {
        HWND hwnd    = g_hide_queue[i];
        ZoneStack *z = find_stack(g_monitors, g_monitor_count, hwnd, nullptr, nullptr);
        if (z != nullptr && z->windows[z->active_idx] == hwnd) {
            hidden_untrack(hwnd); // Became the active window in the meantime
        } else {
            ShowWindow(hwnd, SW_HIDE);
        }
    }
    g_hide_queue_count = 0;
}

static void stack_show(HWND hwnd, int show_cmd) {
    if (hwnd == nullptr || !window_on_active_desktop(hwnd)) {
        return;
    }
    ShowWindow(hwnd, show_cmd);
    hidden_untrack(hwnd);
    if (config_get()->stack_behind) {
        const ZoneStack *z = find_stack(g_monitors, g_monitor_count, hwnd, nullptr, nullptr);
        if (z != nullptr && z->windows[z->active_idx] == hwnd) {
            tuck_all_behind(z);
        }
    }
}

// ShowWindow waits for the app that owns the window. One that does not respond must not hold up the
// others, so its window is shown as soon as it responds again.
static bool responds(HWND hwnd) {
    DWORD_PTR result = 0;
    return SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 250, &result) != 0;
}

static void show_without_waiting(HWND hwnd, int show_cmd) {
    if (responds(hwnd)) {
        ShowWindow(hwnd, show_cmd);
    } else {
        ShowWindowAsync(hwnd, show_cmd);
    }
}

// ---------------------------------------------------------------------------
// Title bars
//
// Removing WS_CAPTION takes the title bar away and keeps the resize frame, and with it the shadow and
// the rounded corners. Only tiled windows lose it, and only where the user asked for it.
// update_title_bar() is the single place that decides; everything else calls it at the right time.
// ---------------------------------------------------------------------------

constexpr ULONGLONG TITLE_BAR_RETRY_MS = 1000;
constexpr ULONGLONG MAXIMIZE_GRACE_MS  = 1000;
static ULONGLONG    g_title_bar_retry   = 0;     // Not before this time: an app did not respond
static bool         g_title_bar_toggled = false; // With the shortcut, for any window

static const ConfigRule *find_matching_rule(HWND hwnd, const WMStackConfig *cfg, bool for_title_bar);

static bool has_caption(HWND hwnd) {
    return (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION;
}

static size_t find_bare(HWND hwnd) { // g_bare_count if it is not one
    size_t i = 0;
    while (i < g_bare_count && g_bare[i].hwnd != (uint64_t)(uintptr_t)hwnd) {
        i++;
    }
    return i;
}

static bool title_bar_is_hidden(HWND hwnd) {
    return find_bare(hwnd) < g_bare_count && !has_caption(hwnd);
}

static void forget_bare(size_t i) {
    if (i >= g_bare_count) {
        return;
    }
    g_bare[i] = g_bare[--g_bare_count];
    journal_write(BARE_JOURNAL, g_bare, g_bare_count);
}

// Apps that draw their own title bar extend their content to the top of the window. Without WS_CAPTION
// they gain no space, and some lose their buttons.
static bool has_standard_title_bar(HWND hwnd) {
    RECT  rc  = {};
    POINT top = {};
    return has_caption(hwnd) && GetWindowRect(hwnd, &rc) && ClientToScreen(hwnd, &top) &&
           top.y - rc.top >= GetSystemMetricsForDpi(SM_CYCAPTION, GetDpiForWindow(hwnd));
}

static bool title_bars_in_use(void) {
    const WMStackConfig *cfg = config_get();
    bool in_use = cfg->hide_title_bars || g_bare_count > 0 || g_title_bar_toggled;
    for (size_t i = 0; !in_use && i < cfg->rule_count; i++) {
        in_use = cfg->rules[i].hide_title_bar;
    }
    return in_use;
}

static bool wants_no_title_bar(HWND hwnd) {
    WindowState *st = get_or_create_window_state(hwnd);
    if (st == nullptr || GetTickCount64() < st->maximizing_until) {
        return false;
    }
    if (st->title_bar == TITLE_BAR_UNDECIDED) { // Once, so that a changing window title does not matter
        const WMStackConfig *cfg = config_get();
        const ConfigRule *rule   = find_matching_rule(hwnd, cfg, true);
        bool hide     = rule != nullptr ? rule->hide_title_bar : cfg->hide_title_bars;
        st->title_bar = hide ? TITLE_BAR_HIDE : TITLE_BAR_SHOW;
    }
    return st->title_bar == TITLE_BAR_HIDE;
}

static bool is_being_dragged(HWND hwnd) {
    GUITHREADINFO info = { .cbSize = sizeof(info) };
    return GetGUIThreadInfo(GetWindowThreadProcessId(hwnd, nullptr), &info) &&
           (info.flags & GUI_INMOVESIZE) != 0 && info.hwndMoveSize == hwnd;
}

static void fix_title_bar_choice(HWND hwnd, TitleBarChoice choice) {
    WindowState *st = get_or_create_window_state(hwnd);
    if (st != nullptr) {
        st->title_bar       = choice;
        st->title_bar_fixed = true;
    }
}

static bool set_title_bar(HWND hwnd, bool show) {
    if (!responds(hwnd)) { // Changing a style waits for the app
        g_title_bar_retry = GetTickCount64() + TITLE_BAR_RETRY_MS;
        return false;
    }
    if (!show) {
        // On disk first, so that the next start can put it back whatever happens
        if (g_bare_count >= MAX_HIDDEN) {
            return false;
        }
        g_bare[g_bare_count++] = journal_entry(hwnd);
        journal_write(BARE_JOURNAL, g_bare, g_bare_count);
    }
    motion_cancel(hwnd);
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    SetWindowLongPtrW(hwnd, GWL_STYLE, show ? style | WS_CAPTION : style & ~(LONG_PTR)WS_CAPTION);
    bool changed = has_caption(hwnd) == show;
    if (changed) {
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER |
                                                SWP_NOACTIVATE | SWP_FRAMECHANGED);
    } else if (!show) {
        fix_title_bar_choice(hwnd, TITLE_BAR_SHOW); // Windows refused, or the app did
    }
    if (show || !changed) {
        forget_bare(find_bare(hwnd));
    }
    return changed;
}

// Gives the window its title bar or takes it away, whichever is right now. Returns true if that changed
// it; its invisible borders are then different too.
static bool update_title_bar(HWND hwnd) {
    if (!title_bars_in_use()) {
        return false;
    }
    size_t i   = find_bare(hwnd);
    bool bare  = i < g_bare_count;
    bool tiled = zones_tracks_window(hwnd);
    if (bare && !journal_entry_is_current(&g_bare[i])) {
        forget_bare(i);
        return false;
    }
    if (bare && has_caption(hwnd)) {
        forget_bare(i);
        fix_title_bar_choice(hwnd, TITLE_BAR_SHOW); // The app put it back. Do not fight over it.
        return false;
    }
    if (tiled && IsIconic(hwnd)) {
        return false; // Until it is restored
    }
    bool hide = tiled && !IsZoomed(hwnd) && wants_no_title_bar(hwnd);
    if (hide == bare || (hide && (!has_standard_title_bar(hwnd) || is_being_dragged(hwnd)))) {
        return false;
    }
    return set_title_bar(hwnd, !hide);
}

static RECT measure_insets(HWND hwnd);

// For a window that stays where it is: its visible frame keeps its place
static bool update_title_bar_in_place(HWND hwnd) {
    RECT frame = {}, insets = {};
    if (motion_get_insets(hwnd, &insets)) {
        return false; // Stopping it would leave it halfway
    }
    const WindowState *st = find_window_state(hwnd);
    bool keep_frame = !IsIconic(hwnd) && !IsZoomed(hwnd) && (st == nullptr || !st->is_fullscreen) &&
                      SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)));
    if (!update_title_bar(hwnd)) {
        return false;
    }
    if (keep_frame) {
        insets = measure_insets(hwnd);
        SetWindowPos(hwnd, nullptr, frame.left - insets.left, frame.top - insets.top,
                     frame.right - frame.left + insets.left + insets.right,
                     frame.bottom - frame.top + insets.top + insets.bottom,
                     SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE);
    }
    return true;
}

bool zones_sync_title_bars(void) {
    if (!g_desktop_ready || !title_bars_in_use() || GetTickCount64() < g_title_bar_retry) {
        return false;
    }
    bool changed = false;
    for (size_t i = g_bare_count; i-- > 0;) { // From the end, because entries can disappear
        if (i < g_bare_count) {
            changed |= update_title_bar_in_place((HWND)(uintptr_t)g_bare[i].hwnd);
        }
    }
    for (size_t m = 0; m < g_monitor_count; m++) {
        for (size_t z_idx = 0; g_monitors[m].connected && z_idx < g_monitors[m].zone_count; z_idx++) {
            const ZoneStack *z = &g_monitors[m].zones[z_idx];
            for (size_t i = 0; i < z->count; i++) {
                HWND hwnd = z->windows[i];
                if (IsWindowVisible(hwnd) && find_bare(hwnd) == g_bare_count && window_on_active_desktop(hwnd)) {
                    changed |= update_title_bar_in_place(hwnd);
                }
            }
        }
    }
    return changed;
}

// Those of apps that do not respond stay in the journal, for the next try or the next start
static void restore_title_bars(void) {
    for (size_t i = g_bare_count; i-- > 0;) {
        HWND hwnd = (HWND)(uintptr_t)g_bare[i].hwnd;
        if (!journal_entry_is_current(&g_bare[i])) {
            forget_bare(i);
            continue;
        }
        WindowState *st = find_window_state(hwnd);
        if (st != nullptr) {
            st->title_bar       = TITLE_BAR_SHOW; // Or it would disappear again right away
            st->title_bar_fixed = false;          // Until the config is reloaded
        }
        set_title_bar(hwnd, true);
    }
}

size_t zones_recover_orphaned_windows(void) {
    size_t restored = 0;
    g_recovered_count = 0;
    size_t count    = journal_read(HIDDEN_JOURNAL, g_hidden);
    for (size_t i = 0; i < count; i++) {
        HWND hwnd = (HWND)(uintptr_t)g_hidden[i].hwnd;
        if (journal_entry_is_current(&g_hidden[i]) && !IsWindowVisible(hwnd)) {
            show_without_waiting(hwnd, SW_SHOWNA);
            g_recovered[g_recovered_count++] = g_hidden[i]; // Kept for the session, not cleared by zones_init()
            restored++;
        }
    }
    journal_write(HIDDEN_JOURNAL, nullptr, 0);

    count = journal_read(BARE_JOURNAL, g_bare);
    for (size_t i = 0; i < count; i++) {
        if (journal_entry_is_current(&g_bare[i]) && !has_caption((HWND)(uintptr_t)g_bare[i].hwnd)) {
            g_bare[g_bare_count++] = g_bare[i];
        }
    }
    journal_write(BARE_JOURNAL, g_bare, g_bare_count);
    restore_title_bars();
    return restored;
}

static void apply_layout_geometry(MonitorZones *mon, LayoutId layout) {
    if (g_layout_count == 0) {
        init_builtin_layouts(UNIWINDOW_PADDING_PX);
    }
    if (layout < 0 || (size_t)layout >= g_layout_count) {
        layout = LAYOUT_SPLIT_50_50;
    }

    const LayoutPreset *preset = &g_layouts[layout];
    mon->layout     = layout;
    mon->zone_count = preset->zone_count;
    if (zones_layout_is_dynamic(layout)) {
        mon->zone_count    = 1; // More come with the windows
        mon->zones[0].rect = (Zone){ .w = 1.0, .h = 1.0 };
        return;
    }

    for (size_t i = 0; i < preset->zone_count; i++) {
        if (mon->has_overrides[layout]) {
            Zone z       = mon->layout_overrides[layout][i];
            z.padding_px = preset->zones[i].padding_px;
            mon->zones[i].rect = z;
        } else {
            mon->zones[i].rect = preset->zones[i];
        }
    }
}

static void prune_dead_windows(MonitorZones *mon, size_t zone_idx, bool reveal_on_active_loss) {
    if (mon == nullptr || zone_idx >= mon->zone_count) {
        return;
    }

    ZoneStack *z = &mon->zones[zone_idx];
    size_t old_active = z->active_idx;
    bool active_died  = false;
    size_t new_active = old_active;
    size_t write      = 0;

    for (size_t i = 0; i < z->count; i++) {
        if (z->windows[i] != nullptr && IsWindow(z->windows[i])) {
            z->windows[write++] = z->windows[i];
        } else {
            if (i == old_active) {
                active_died = true;
            } else if (i < old_active && new_active > 0) {
                new_active--;
            }
        }
    }

    z->count = write;
    if (z->count == 0) {
        z->active_idx = 0;
        return;
    }

    if (new_active >= z->count) {
        new_active = z->count - 1;
    }
    z->active_idx = new_active;

    if (active_died && reveal_on_active_loss) {
        HWND next = z->windows[z->active_idx];
        stack_show(next, SW_SHOW);
        zones_snap_window(next, mon->handle, z->rect);
    }
}

// The slot of a monitor that comes back. Windows may have numbered the displays differently since, so
// the name only counts if no slot has the same ID.
static MonitorZones *find_disconnected_slot(const wchar_t *monitor_id, const wchar_t *device_name) {
    for (size_t i = 0; i < g_monitor_count && monitor_id[0] != L'\0'; i++) {
        if (!g_monitors[i].connected && wcscmp(g_monitors[i].monitor_id, monitor_id) == 0) {
            return &g_monitors[i];
        }
    }
    for (size_t i = 0; i < g_monitor_count; i++) {
        if (!g_monitors[i].connected && wcscmp(g_monitors[i].device_name, device_name) == 0) {
            return &g_monitors[i];
        }
    }
    return nullptr;
}

static BOOL CALLBACK enum_monitors_proc(
    HMONITOR hmon,
    [[maybe_unused]] HDC hdc,
    [[maybe_unused]] LPRECT clip_rect,
    [[maybe_unused]] LPARAM user_data
) {
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hmon, (MONITORINFO *)&mi)) {
        return TRUE;
    }

    // Update existing monitor slot if already tracked
    for (size_t i = 0; i < g_monitor_count; i++) {
        if (g_monitors[i].handle == hmon) {
            if (!EqualRect(&g_monitors[i].work_area, &mi.rcWork) ||
                !EqualRect(&g_monitors[i].monitor_area, &mi.rcMonitor)) {
                g_monitors[i].needs_relayout = true;
            }
            g_monitors[i].monitor_area = mi.rcMonitor;
            g_monitors[i].work_area    = mi.rcWork;
            g_monitors[i].connected    = true;
            wcsncpy(g_monitors[i].device_name, mi.szDevice, CCHDEVICENAME - 1);
            g_monitors[i].device_name[CCHDEVICENAME - 1] = L'\0';
            get_monitor_storage_key(mi.szDevice, g_monitors[i].monitor_id, 256);
            return TRUE;
        }
    }

    // Reuse a disconnected slot if available, otherwise allocate a new slot
    wchar_t mon_id[256] = {};
    get_monitor_storage_key(mi.szDevice, mon_id, 256);

    MonitorZones *slot = find_disconnected_slot(mon_id, mi.szDevice);
    bool newly_allocated = false;
    if (slot == nullptr) {
        if (g_monitor_count >= MAX_MONITORS) {
            return FALSE;
        }
        slot = &g_monitors[g_monitor_count++];
        *slot = (MonitorZones){};
        newly_allocated = true;
    }

    slot->needs_relayout = !newly_allocated;
    slot->handle       = hmon;
    slot->monitor_area = mi.rcMonitor;
    slot->work_area    = mi.rcWork;
    slot->connected    = true;
    wcsncpy(slot->device_name, mi.szDevice, CCHDEVICENAME - 1);
    slot->device_name[CCHDEVICENAME - 1] = L'\0';
    wcsncpy(slot->monitor_id, mon_id, 255);
    slot->monitor_id[255] = L'\0';

    if (newly_allocated) {
        state_load_layouts();
        if (config_get()->remember_layouts) {
            const wchar_t *keys[2] = { slot->monitor_id, slot->device_name };
            for (size_t i = 0; i < g_saved_override_count; i++) {
                const SavedZoneOverride *ov = &g_saved_overrides[i];
                bool mon_match = false;
                for (size_t k = 0; k < 2; k++) {
                    if (keys[k][0] != L'\0' && _wcsicmp(ov->monitor_id, keys[k]) == 0) {
                        mon_match = true;
                        break;
                    }
                }
                LayoutId lid = LAYOUT_SPLIT_50_50;
                if (mon_match && try_resolve_layout_by_name(ov->layout_name, &lid) &&
                    (size_t)lid < g_layout_count &&
                    ov->zone_count == g_layouts[lid].zone_count) {
                    slot->has_overrides[lid] = true;
                    for (size_t z = 0; z < ov->zone_count; z++) {
                        slot->layout_overrides[lid][z] = ov->zones[z];
                    }
                }
            }
        }
        LayoutId initial = g_default_layout;
        LayoutId saved   = g_default_layout;
        if (config_get()->remember_layouts && lookup_saved_layout(slot, 0, &saved)) {
            initial = saved;
        }
        apply_layout_geometry(slot, initial);
    }
    return TRUE;
}

constexpr ULONGLONG PARK_SETTLE_MS = 2000; // The show events come within a moment

void zones_refresh_monitors(void) {
    for (size_t i = 0; i < g_monitor_count; i++) {
        g_monitors[i].connected = false;
    }

    EnumDisplayMonitors(nullptr, nullptr, enum_monitors_proc, 0);

    // Ensure windows on unplugged monitors are never stranded hidden
    for (size_t i = 0; i < g_monitor_count; i++) {
        if (!g_monitors[i].connected) {
            // Keep the stacks so they can be refilled when the monitor comes back
            bool occupied = false;
            for (size_t z_idx = 0; z_idx < MAX_ZONES_PER_LAYOUT; z_idx++) {
                occupied |= g_monitors[i].zones[z_idx].count > 0;
            }
            if (occupied) {
                memcpy(g_monitors[i].parked, g_monitors[i].zones, sizeof(g_monitors[i].parked));
                g_monitors[i].has_parked  = true;
                g_monitors[i].parked_tick = GetTickCount64();
            }
            // The other workspaces cannot be reached now, so their windows are shown too
            for (size_t a = 0; a < g_away_count; a++) {
                if (g_away[a].parked || !is_away_from(&g_away[a], &g_monitors[i])) {
                    continue;
                }
                if (!g_monitors[i].has_parked) {
                    memset(g_monitors[i].parked, 0, sizeof(g_monitors[i].parked));
                    g_monitors[i].has_parked = true;
                }
                g_monitors[i].parked_tick = GetTickCount64();
                g_away[a].parked          = true;
                stack_show(g_away[a].hwnd, SW_SHOWNA);
            }
            for (size_t z_idx = 0; z_idx < MAX_ZONES_PER_LAYOUT; z_idx++) {
                ZoneStack *z = &g_monitors[i].zones[z_idx];
                for (size_t w_idx = 0; w_idx < z->count; w_idx++) {
                    if (z->windows[w_idx] != nullptr && IsWindow(z->windows[w_idx])) {
                        stack_show(z->windows[w_idx], SW_SHOW);
                    }
                }
                z->count      = 0;
                z->active_idx = 0;
            }
        }
    }
}

// Forget a parked window once it is closed or deliberately placed somewhere else
static void unpark_window(HWND hwnd) {
    for (size_t i = g_away_count; i-- > 0;) {
        if (g_away[i].hwnd == hwnd && g_away[i].parked) {
            drop_away(i);
        }
    }
    for (size_t m = 0; m < g_monitor_count; m++) {
        if (!g_monitors[m].has_parked) {
            continue;
        }
        for (size_t z_idx = 0; z_idx < MAX_ZONES_PER_LAYOUT; z_idx++) {
            ZoneStack *z = &g_monitors[m].parked[z_idx];
            for (size_t i = 0; i < z->count; i++) {
                if (z->windows[i] == hwnd) {
                    z->windows[i] = nullptr;
                }
            }
        }
    }
}

// Unplugging a monitor shows the windows of its stacks. They are not new windows.
static bool was_just_parked(HWND hwnd) {
    for (size_t i = 0; i < g_away_count; i++) {
        if (g_away[i].hwnd == hwnd && g_away[i].parked && g_away[i].slot < g_monitor_count &&
            GetTickCount64() - g_monitors[g_away[i].slot].parked_tick <= PARK_SETTLE_MS) {
            return true;
        }
    }
    for (size_t m = 0; m < g_monitor_count; m++) {
        const MonitorZones *mon = &g_monitors[m];
        if (!mon->has_parked || GetTickCount64() - mon->parked_tick > PARK_SETTLE_MS) {
            continue;
        }
        for (size_t z_idx = 0; z_idx < MAX_ZONES_PER_LAYOUT; z_idx++) {
            for (size_t i = 0; i < mon->parked[z_idx].count; i++) {
                if (mon->parked[z_idx].windows[i] == hwnd) {
                    return true;
                }
            }
        }
    }
    return false;
}

static void hide_away_windows(void);

// Its windows go back to the other workspaces, wherever they are now
static void restore_parked_workspaces(const MonitorZones *mon) {
    for (size_t i = 0; i < g_away_count;) {
        AwayWindow *a = &g_away[i];
        if (!a->parked || !is_away_from(a, mon)) {
            i++;
            continue;
        }
        HWND hwnd = a->hwnd;
        bool tiled = find_stack(g_monitors, g_monitor_count, hwnd, nullptr, nullptr) != nullptr;
        if (!IsWindow(hwnd) || (!tiled && !IsWindowVisible(hwnd)) || IsIconic(hwnd) || find_away(hwnd) != nullptr ||
            !window_on_active_desktop(hwnd)) {
            drop_away(i); // Closed, or put somewhere else in the meantime
            continue;
        }
        remove_window_from_all_zones_ex(hwnd, false);
        a->zone      = is_window_floating(hwnd) ? NO_ZONE : a->zone;
        a->parked    = false;
        a->hide_next = true;
        i++;
    }
    hide_away_windows();
}

// Refill the stacks of monitors that were unplugged and are connected again
static void restore_parked_stacks(void) {
    for (size_t m = 0; m < g_monitor_count; m++) {
        MonitorZones *mon = &g_monitors[m];
        if (!mon->connected || !mon->has_parked || mon->zone_count == 0) {
            continue;
        }
        mon->has_parked     = false;
        mon->needs_relayout = true;

        for (size_t p = 0; p < MAX_ZONES_PER_LAYOUT; p++) {
            const ZoneStack *parked = &mon->parked[p];
            size_t zone_idx = (p < mon->zone_count) ? p : mon->zone_count - 1;
            ZoneStack *z    = &mon->zones[zone_idx];
            HWND active     = nullptr;
            for (size_t i = 0; i < parked->count; i++) {
                HWND hwnd = parked->windows[i];
                if (z->count >= MAX_STACK || !zones_is_manageable_window(hwnd)) {
                    continue;
                }
                remove_window_from_all_zones_ex(hwnd, false);
                forget_away(hwnd); // Of the monitor it was on meanwhile
                z->windows[z->count++] = hwnd;
                WindowState *st = find_window_state(hwnd);
                if (st != nullptr && p >= mon->zone_count) {
                    st->crowded = true;
                }
                if (i == parked->active_idx || active == nullptr) {
                    active        = hwnd;
                    z->active_idx = z->count - 1;
                }
            }
        }
        restore_parked_workspaces(mon);
    }
}

void zones_on_display_changed(void) {
    zones_refresh_monitors();
    if (!g_desktop_ready) {
        return;
    }
    restore_parked_stacks();
    for (size_t m = 0; m < g_monitor_count; m++) {
        if (g_monitors[m].connected && g_monitors[m].needs_relayout) {
            zones_set_layout_ex(g_monitors[m].handle, g_monitors[m].layout, false);
        }
    }
    settle_tiles(); // Windows may have left the other monitors
}

static DesktopState *get_desktop_state(const GUID *id) {
    for (DesktopState *state = g_desktops; state != nullptr; state = state->next) {
        if (memcmp(&state->id, id, sizeof(*id)) == 0) {
            return state;
        }
    }
    DesktopState *state = calloc(1, sizeof(*state));
    if (state == nullptr) {
        OutputDebugStringW(L"WMStack: could not allocate virtual desktop state.\n");
        return nullptr;
    }
    state->id = *id;
    state->next = g_desktops;
    g_desktops = state;
    return state;
}

void zones_init(void) {
    zones_shutdown();
    g_virtual_desktops = config_get()->virtual_desktops;
    if (g_layout_count == 0) {
        init_builtin_layouts(UNIWINDOW_PADDING_PX);
    }
    g_monitor_count = 0;
    g_has_selection = false;
    GUID id = {};
    g_active_desktop = g_virtual_desktops && desktops_get_current_id(&id) ? get_desktop_state(&id) : nullptr;
    g_desktop_ready = !g_virtual_desktops || g_active_desktop != nullptr;
    zones_refresh_monitors();
}

// A changed GUID means a native Task View transfer (or a deleted desktop), not death.
// Forget the old membership without moving the window back or inheriting its layout.
static bool reconcile_monitor_windows(
    MonitorZones *monitors, size_t count, const GUID *owner, bool active, HWND only
) {
    bool changed = false;
    for (size_t m = 0; m < count; m++) {
        MonitorZones *mon = &monitors[m];
        for (size_t zi = 0; zi < MAX_ZONES_PER_LAYOUT; zi++) {
            ZoneStack *z = &mon->zones[zi];
            size_t old_active = z->active_idx, new_active = old_active, write = 0;
            bool active_removed = false;
            for (size_t i = 0; i < z->count; i++) {
                HWND hwnd = z->windows[i];
                GUID id = {};
                bool remove = (only == nullptr || only == hwnd) &&
                    (!IsWindow(hwnd) ||
                     (desktops_get_window_id(hwnd, &id) && memcmp(&id, owner, sizeof(id)) != 0));
                if (!remove) {
                    z->windows[write++] = hwnd;
                } else {
                    changed = true;
                    if (i == old_active) active_removed = true;
                    else if (i < old_active && new_active > 0) new_active--;
                }
            }
            z->count = write;
            z->active_idx = write == 0 ? 0 : (new_active < write ? new_active : write - 1);
            if (active && active_removed && write > 0 && mon->connected && zi < mon->zone_count) {
                HWND next = z->windows[z->active_idx];
                stack_show(next, SW_SHOWNOACTIVATE);
                zones_snap_window(next, mon->handle, z->rect);
            }
        }
    }
    return changed;
}

static bool reconcile_desktop_windows(HWND only) {
    bool changed = false;
    for (size_t i = g_away_count; g_virtual_desktops && i-- > 0;) {
        const AwayWindow *a = &g_away[i];
        GUID id = {};
        if ((only == nullptr || only == a->hwnd) &&
            (!IsWindow(a->hwnd) ||
             (desktops_get_window_id(a->hwnd, &id) && memcmp(&id, &a->desktop, sizeof(id)) != 0))) {
            drop_away(i);
        }
    }
    if (g_active_desktop != nullptr) {
        changed = reconcile_monitor_windows(g_monitors, g_monitor_count,
                                             &g_active_desktop->id, true, only);
    }
    for (DesktopState *state = g_desktops; state != nullptr; state = state->next) {
        if (state != g_active_desktop) {
            changed |= reconcile_monitor_windows(state->monitors, state->monitor_count,
                                                  &state->id, false, only);
        }
    }
    return changed;
}

static void release_transferred_hidden_windows(void) {
    for (size_t i = 0; i < g_hidden_count;) {
        HWND hwnd = (HWND)(uintptr_t)g_hidden[i].hwnd;
        if (window_on_active_desktop(hwnd) && find_away(hwnd) == nullptr &&
            !zones_find_window(hwnd, nullptr, nullptr, nullptr)) {
            size_t old_count = g_hidden_count;
            stack_show(hwnd, SW_SHOWNOACTIVATE);
            // A switch/query failure between the two ownership checks must not stall the poll.
            if (g_hidden_count == old_count) {
                i++;
            }
        } else {
            i++;
        }
    }
}

bool zones_sync_virtual_desktop(void) {
    if (!g_virtual_desktops) {
        return false;
    }
    GUID id = {};
    if (!desktops_get_current_id(&id)) {
        bool changed = g_desktop_ready;
        g_desktop_ready = false;
        return changed;
    }
    bool recovered = !g_desktop_ready;
    bool switched = g_active_desktop == nullptr ||
        memcmp(&id, &g_active_desktop->id, sizeof(id)) != 0;
    bool fresh = false; // A desktop that WMStack has not shown before
    if (switched) {
        DesktopState *next = get_desktop_state(&id);
        if (next == nullptr) {
            g_desktop_ready = false;
            return true;
        }
        fresh = next->monitor_count == 0 && next != g_active_desktop;
        if (g_active_desktop != nullptr) {
            memcpy(g_active_desktop->monitors, g_monitors, sizeof(g_monitors));
            g_active_desktop->monitor_count = g_monitor_count;
            g_active_desktop->selected_hmon = g_selected_hmon;
            g_active_desktop->selected_zone_idx = g_selected_zone_idx;
            g_active_desktop->has_selection = g_has_selection;
        }
        memcpy(g_monitors, next->monitors, sizeof(g_monitors));
        g_monitor_count = next->monitor_count;
        g_selected_hmon = next->selected_hmon;
        g_selected_zone_idx = next->selected_zone_idx;
        g_has_selection = next->has_selection;
        g_active_desktop = next;
    }
    g_desktop_ready = true;
    ULONGLONG now = GetTickCount64();
    bool changed = switched || recovered;
    if (changed || now - g_last_desktop_reconcile >= 1000) {
        g_last_desktop_reconcile = now;
        changed |= reconcile_desktop_windows(nullptr);
        release_transferred_hidden_windows();
    }
    if (switched || recovered) {
        zones_refresh_monitors();
        restore_parked_stacks();
        HMONITOR selected_hmon = g_selected_hmon;
        size_t selected_zone = g_selected_zone_idx;
        bool had_selection = g_has_selection;
        LayoutId session_layouts[MAX_MONITORS] = {};
        bool     has_session_layout[MAX_MONITORS] = {};
        HMONITOR session_hmon = nullptr;
        if (fresh) {
            g_session_restored += restore_session_here(session_layouts, has_session_layout, &session_hmon,
                                                       &selected_zone);
            selected_hmon = session_hmon != nullptr ? session_hmon : selected_hmon;
            had_selection |= session_hmon != nullptr;
        }
        // Reapply only this desktop's layouts, including any config geometry changes.
        for (size_t m = 0; m < g_monitor_count; m++) {
            if (g_monitors[m].connected) {
                zones_set_layout_ex(g_monitors[m].handle,
                                    has_session_layout[m] ? session_layouts[m] : g_monitors[m].layout, false);
            }
        }
        if (had_selection) {
            zones_set_selected_zone(selected_hmon, selected_zone);
        }
    } else if (changed) {
        zones_arrange_existing_windows(nullptr);
    }
    return changed;
}

bool zones_on_window_desktop_changed(HWND hwnd) {
    if (!g_virtual_desktops) {
        return false;
    }
    bool changed = zones_sync_virtual_desktop();
    changed |= reconcile_desktop_windows(hwnd);
    if (g_desktop_ready && changed) {
        release_transferred_hidden_windows();
        zones_arrange_existing_windows(nullptr);
    }
    return changed;
}

static void release_excluded_windows(void) {
    for (size_t i = g_away_count; i-- > 0;) {
        HWND hwnd = g_away[i].hwnd;
        if (!g_away[i].parked && g_away[i].zone != NO_ZONE && IsWindow(hwnd) && window_on_active_desktop(hwnd) &&
            !zones_is_manageable_window(hwnd)) {
            drop_away(i);
            stack_show(hwnd, SW_SHOWNA);
        }
    }
    for (size_t m_idx = 0; m_idx < g_monitor_count; m_idx++) {
        MonitorZones *mon = &g_monitors[m_idx];
        if (!mon->connected) {
            continue;
        }

        for (size_t z_idx = 0; z_idx < mon->zone_count; z_idx++) {
            ZoneStack *z = &mon->zones[z_idx];
            size_t write = 0;
            bool active_removed = false;
            size_t old_active   = z->active_idx;
            size_t new_active   = old_active;

            for (size_t i = 0; i < z->count; i++) {
                HWND h = z->windows[i];
                if (h != nullptr && IsWindow(h) &&
                    (!window_on_active_desktop(h) || window_is_cloaked(h) || zones_is_manageable_window(h))) {
                    z->windows[write++] = h;
                } else {
                    if (h != nullptr && IsWindow(h)) {
                        stack_show(h, SW_SHOW);
                    }
                    if (i == old_active) {
                        active_removed = true;
                    } else if (i < old_active && new_active > 0) {
                        new_active--;
                    }
                }
            }

            z->count = write;
            if (z->count == 0) {
                z->active_idx = 0;
            } else {
                if (new_active >= z->count) {
                    new_active = z->count - 1;
                }
                z->active_idx = new_active;
                if (active_removed) {
                    HWND next = z->windows[z->active_idx];
                    stack_show(next, SW_SHOW);
                    zones_snap_window(next, mon->handle, z->rect);
                }
            }
        }
    }
}

void zones_apply_config(const WMStackConfig *cfg, bool apply_default_to_existing) {
    if (cfg == nullptr) {
        return;
    }

    bool mode_changed = g_virtual_desktops != cfg->virtual_desktops;
    if (mode_changed) {
        zones_init(); // Release hidden windows and discard memberships before changing modes.
    }
    zones_sync_virtual_desktop();
    release_excluded_windows();
    for (size_t i = 0; i < g_win_state_count; i++) {
        if (!g_win_states[i].title_bar_fixed) {
            g_win_states[i].title_bar = TITLE_BAR_UNDECIDED;
        }
    }
    init_builtin_layouts(cfg->uniwindow_padding_px);

    for (size_t i = 0; i < cfg->custom_layout_count && g_layout_count < MAX_LAYOUTS; i++) {
        const ConfigCustomLayout *src = &cfg->custom_layouts[i];
        if (src->zone_count == 0) {
            continue;
        }

        LayoutPreset *dst = &g_layouts[g_layout_count++];
        *dst = (LayoutPreset){};
        wcsncpy(dst->name, src->name, 63);
        dst->name[63] = L'\0';
        dst->zone_count = (src->zone_count <= MAX_ZONES_PER_LAYOUT) ? src->zone_count : MAX_ZONES_PER_LAYOUT;
        for (size_t z = 0; z < dst->zone_count; z++) {
            dst->zones[z] = (Zone){
                .x          = src->zones[z].x,
                .y          = src->zones[z].y,
                .w          = src->zones[z].w,
                .h          = src->zones[z].h,
                .padding_px = src->zones[z].padding_px,
            };
        }
    }

    g_default_layout = resolve_layout_by_name(cfg->default_layout);

    // At the start, the session puts windows back first; zones_arrange_existing_windows() takes the rest
    LayoutId session_layouts[MAX_MONITORS] = {};
    bool     has_session_layout[MAX_MONITORS] = {};
    HMONITOR session_hmon = nullptr;
    size_t   session_zone = 0;
    if (apply_default_to_existing && !mode_changed) {
        g_session_restored += restore_session_here(session_layouts, has_session_layout, &session_hmon, &session_zone);
    }

    for (size_t m = 0; m < g_monitor_count; m++) {
        if (!g_monitors[m].connected) {
            continue;
        }
        LayoutId target = g_monitors[m].layout;
        if (has_session_layout[m]) {
            target = session_layouts[m]; // It wins over state.toml: it is what was last shown
        } else if (mode_changed) {
            target = g_default_layout;
        } else if (apply_default_to_existing) {
            LayoutId saved = g_default_layout;
            if (cfg->remember_layouts && lookup_saved_layout(&g_monitors[m], g_monitors[m].workspace, &saved)) {
                target = saved;
            } else {
                target = g_default_layout;
            }
        }
        if (target < 0 || (size_t)target >= g_layout_count) {
            target = g_default_layout;
        }
        zones_set_layout_ex(g_monitors[m].handle, target, false);
    }
    if (session_hmon != nullptr) {
        zones_set_selected_zone(session_hmon, session_zone);
    }
    zones_sync_title_bars();
}

void zones_add_internal_window(HWND hwnd) {
    if (hwnd == nullptr) {
        return;
    }
    for (size_t i = 0; i < g_internal_count; i++) {
        if (g_internal_hwnds[i] == hwnd) {
            return;
        }
    }
    if (g_internal_count < MAX_INTERNAL_WINDOWS) {
        g_internal_hwnds[g_internal_count++] = hwnd;
    }
}

void zones_remove_internal_window(HWND hwnd) {
    for (size_t i = 0; i < g_internal_count; i++) {
        if (g_internal_hwnds[i] == hwnd) {
            for (size_t j = i; j + 1 < g_internal_count; j++) {
                g_internal_hwnds[j] = g_internal_hwnds[j + 1];
            }
            g_internal_count--;
            return;
        }
    }
}

static bool is_internal_window(HWND hwnd) {
    for (size_t i = 0; i < g_internal_count; i++) {
        if (g_internal_hwnds[i] == hwnd) {
            return true;
        }
    }
    return false;
}

static bool wcs_icontains(const wchar_t *haystack, const wchar_t *needle) {
    if (haystack == nullptr || needle == nullptr || needle[0] == L'\0') {
        return false;
    }
    size_t nlen = wcslen(needle);
    for (const wchar_t *p = haystack; *p != L'\0'; p++) {
        size_t i = 0;
        while (i < nlen && p[i] != L'\0' && towlower(p[i]) == towlower(needle[i])) {
            i++;
        }
        if (i == nlen) {
            return true;
        }
    }
    return false;
}

bool zones_get_process_name(HWND hwnd, wchar_t *out_name, size_t out_cap) {
    if (out_name == nullptr || out_cap == 0) {
        return false;
    }
    out_name[0] = L'\0';

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) {
        return false;
    }

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (proc == nullptr) {
        return false;
    }

    wchar_t full_path[MAX_PATH] = {};
    DWORD len = MAX_PATH;
    bool ok   = QueryFullProcessImageNameW(proc, 0, full_path, &len) != 0 && len > 0;
    CloseHandle(proc);

    if (!ok) {
        return false;
    }

    const wchar_t *base = wcsrchr(full_path, L'\\');
    base = (base != nullptr) ? (base + 1) : full_path;
    wcsncpy(out_name, base, out_cap - 1);
    out_name[out_cap - 1] = L'\0';
    return true;
}

// A top-level window of an app: not part of the desktop, a tool window or one of WMStack's own
static bool is_app_window(HWND hwnd, wchar_t class_name[static 128]) {
    class_name[0] = L'\0';
    if (hwnd == nullptr || !IsWindow(hwnd)) {
        return false;
    }
    if (is_internal_window(hwnd) || hwnd == GetDesktopWindow() || hwnd == GetShellWindow()) {
        return false;
    }
    if (GetAncestor(hwnd, GA_ROOT) != hwnd) {
        return false;
    }

    LONG_PTR style   = GetWindowLongPtrW(hwnd, GWL_STYLE);
    LONG_PTR exstyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((style & WS_CHILD) != 0) {
        return false;
    }
    if ((exstyle & WS_EX_TOOLWINDOW) != 0 && (exstyle & WS_EX_APPWINDOW) == 0) {
        return false;
    }
    if ((exstyle & WS_EX_NOACTIVATE) != 0) {
        return false;
    }

    static const wchar_t *const SHELL_CLASSES[] = {
        L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"Progman", L"WorkerW", L"TaskListThumbnailWnd",
        L"NotifyIconOverflowWindow", L"TopLevelWindowForOverflowXamlIsland", L"Windows.UI.Core.CoreWindow",
        L"#32768", L"tooltips_class32",
    };
    if (GetClassNameW(hwnd, class_name, 128) > 0) {
        for (size_t i = 0; i < sizeof(SHELL_CLASSES) / sizeof(SHELL_CLASSES[0]); i++) {
            if (wcscmp(class_name, SHELL_CLASSES[i]) == 0) {
                return false;
            }
        }
    }
    return true;
}

bool zones_is_manageable_window(HWND hwnd) {
    wchar_t class_name[128] = {};
    if (!is_app_window(hwnd, class_name) || is_window_floating(hwnd)) {
        return false;
    }

    // Desktop membership is authoritative; cloaking alone is not window ownership.
    if (!window_on_active_desktop(hwnd) || window_is_cloaked(hwnd)) {
        return false;
    }

    LONG_PTR style   = GetWindowLongPtrW(hwnd, GWL_STYLE);
    LONG_PTR exstyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    bool has_class   = class_name[0] != L'\0';

    const WMStackConfig *cfg = config_get();

    // Built-in exclusion of Windows dialogs, owned modal/modeless popups, and flyouts
    if (cfg->exclusions.exclude_dialogs) {
        if (has_class && wcscmp(class_name, L"#32770") == 0) {
            return false;
        }
        if ((exstyle & WS_EX_DLGMODALFRAME) != 0) {
            return false;
        }
        if (GetWindow(hwnd, GW_OWNER) != nullptr && (exstyle & WS_EX_APPWINDOW) == 0) {
            return false;
        }
        if ((style & WS_POPUP) != 0 && (style & WS_THICKFRAME) == 0) {
            return false;
        }
    }

    // User-configured TOML exclusions: window classes
    if (has_class && cfg->exclusions.class_count > 0) {
        for (size_t i = 0; i < cfg->exclusions.class_count; i++) {
            if (_wcsicmp(class_name, cfg->exclusions.classes[i]) == 0) {
                return false;
            }
        }
    }

    // User-configured TOML exclusions: window title substrings
    if (cfg->exclusions.title_count > 0) {
        wchar_t title[256] = {};
        if (GetWindowTextW(hwnd, title, 256) > 0) {
            for (size_t i = 0; i < cfg->exclusions.title_count; i++) {
                if (wcs_icontains(title, cfg->exclusions.titles[i])) {
                    return false;
                }
            }
        }
    }

    // User-configured TOML exclusions: process executable names
    if (cfg->exclusions.process_count > 0) {
        wchar_t proc_name[MAX_PATH] = {};
        if (zones_get_process_name(hwnd, proc_name, MAX_PATH)) {
            for (size_t i = 0; i < cfg->exclusions.process_count; i++) {
                if (_wcsicmp(proc_name, cfg->exclusions.processes[i]) == 0) {
                    return false;
                }
            }
        }
    }

    // Windows of elevated apps reject every placement; tiling one would only blank its zone.
    // This changes nothing, but fails with the same access check a real placement would.
    if (!SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                      SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE |
                      SWP_NOSENDCHANGING | SWP_ASYNCWINDOWPOS) &&
        GetLastError() == ERROR_ACCESS_DENIED) {
        return false;
    }

    return true;
}

static HMONITOR g_empty_hmon = nullptr; // Shows an empty workspace, so the desktop has the focus

HMONITOR zones_get_target_monitor(HWND active_hwnd) {
    if (g_empty_hmon != nullptr && active_hwnd == GetShellWindow()) {
        return g_empty_hmon;
    }
    if (zones_is_manageable_window(active_hwnd)) {
        HMONITOR hmon = MonitorFromWindow(active_hwnd, MONITOR_DEFAULTTONEAREST);
        if (hmon != nullptr) {
            return hmon;
        }
    }

    POINT pt = {};
    if (GetCursorPos(&pt)) {
        return MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    }

    return MonitorFromPoint((POINT){ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
}

HMONITOR zones_get_focused_monitor(HWND active_hwnd) {
    HWND     root            = active_hwnd != nullptr ? GetAncestor(active_hwnd, GA_ROOT) : nullptr;
    HMONITOR hmon            = nullptr;
    wchar_t  class_name[128] = {};
    if (zones_find_window(root, &hmon, nullptr, nullptr)) {
        return hmon; // Also while it is still on its way there
    }
    return is_app_window(root, class_name) ? MonitorFromWindow(root, MONITOR_DEFAULTTONEAREST)
                                           : zones_get_target_monitor(active_hwnd);
}

MonitorZones *zones_get_monitor(HMONITOR hmon) {
    if (hmon == nullptr || !g_desktop_ready) {
        return nullptr;
    }

    for (size_t i = 0; i < g_monitor_count; i++) {
        if (g_monitors[i].connected && g_monitors[i].handle == hmon) {
            // Work areas are cached; zones_refresh_monitors() updates them on
            // WM_DISPLAYCHANGE, WM_SETTINGCHANGE(SPI_SETWORKAREA) and drag start.
            return &g_monitors[i];
        }
    }

    // Newly connected monitor not yet enumerated
    zones_refresh_monitors();
    for (size_t i = 0; i < g_monitor_count; i++) {
        if (g_monitors[i].connected && g_monitors[i].handle == hmon) {
            return &g_monitors[i];
        }
    }

    return nullptr;
}

size_t zones_get_monitor_slot_count(void) {
    if (!g_desktop_ready) {
        return 0;
    }
    return g_monitor_count;
}

MonitorZones *zones_get_monitor_at(size_t index) {
    if (!g_desktop_ready || index >= g_monitor_count) {
        return nullptr;
    }
    return &g_monitors[index];
}

size_t zones_get_connected_monitor_count(void) {
    if (!g_desktop_ready) {
        return 0;
    }
    size_t total = 0;
    for (size_t i = 0; i < g_monitor_count; i++) {
        if (g_monitors[i].connected) {
            total++;
        }
    }
    return total;
}

size_t zones_get_layout_count(void) {
    if (g_layout_count == 0) {
        init_builtin_layouts(UNIWINDOW_PADDING_PX);
    }
    return g_layout_count;
}

const wchar_t *zones_layout_name(LayoutId layout) {
    if (g_layout_count == 0) {
        init_builtin_layouts(UNIWINDOW_PADDING_PX);
    }
    if (layout < 0 || (size_t)layout >= g_layout_count) {
        return L"Unknown";
    }
    return g_layouts[layout].name;
}

size_t zones_get_layout_zones(LayoutId layout, Zone out[MAX_ZONES_PER_LAYOUT]) {
    if (layout < 0 || (size_t)layout >= zones_get_layout_count()) {
        return 0;
    }
    memcpy(out, g_layouts[layout].zones, g_layouts[layout].zone_count * sizeof(Zone));
    return g_layouts[layout].zone_count;
}

bool zones_find_layout(const char *name, LayoutId *out) {
    return zones_get_layout_count() > 0 && try_resolve_layout_by_name(name, out);
}

LayoutId zones_get_layout(HMONITOR hmon) {
    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr) {
        return g_default_layout;
    }
    return mon->layout;
}

// The part of the work area that zone coordinates 0..1 span
static RECT padded_area(RECT work_area, Zone zone) {
    const WMStackConfig *cfg = config_get();
    LONG work_w = work_area.right - work_area.left;
    LONG work_h = work_area.bottom - work_area.top;

    LONG pad_x = 0;
    LONG pad_y = 0;
    if (cfg->spacing.edge_padding.value > 0.0) {
        if (cfg->spacing.edge_padding.is_percent) {
            pad_x = (LONG)llround((double)work_w * (cfg->spacing.edge_padding.value / 100.0));
            pad_y = (LONG)llround((double)work_h * (cfg->spacing.edge_padding.value / 100.0));
        } else {
            pad_x = (LONG)llround(cfg->spacing.edge_padding.value);
            pad_y = (LONG)llround(cfg->spacing.edge_padding.value);
        }
    } else if (zone.padding_px > 0) {
        pad_x = zone.padding_px;
        pad_y = zone.padding_px;
    }

    RECT inner = {
        .left   = work_area.left + pad_x,
        .top    = work_area.top + pad_y,
        .right  = work_area.right - pad_x,
        .bottom = work_area.bottom - pad_y,
    };
    if (inner.right < inner.left) {
        LONG mid    = (work_area.left + work_area.right) / 2;
        inner.left  = mid;
        inner.right = mid;
    }
    if (inner.bottom < inner.top) {
        LONG mid     = (work_area.top + work_area.bottom) / 2;
        inner.top    = mid;
        inner.bottom = mid;
    }
    return inner;
}

RECT zones_compute_pixel_rect(RECT work_area, Zone zone) {
    const WMStackConfig *cfg = config_get();
    RECT inner = padded_area(work_area, zone);

    double iw = (double)(inner.right - inner.left);
    double ih = (double)(inner.bottom - inner.top);

    RECT out = {
        .left   = inner.left + (LONG)llround(iw * zone.x),
        .top    = inner.top  + (LONG)llround(ih * zone.y),
        .right  = inner.left + (LONG)llround(iw * (zone.x + zone.w)),
        .bottom = inner.top  + (LONG)llround(ih * (zone.y + zone.h)),
    };

    // Apply inter-zone gap ONLY on interior edges (has no effect on Uniwindow 0..1 x 0..1)
    LONG gap = cfg->spacing.zone_gap_px;
    if (gap > 0) {
        constexpr double EPS = 1e-4;
        LONG half_lo = gap / 2;
        LONG half_hi = gap - half_lo;

        if (zone.x > EPS)                out.left   += half_hi;
        if (zone.x + zone.w < 1.0 - EPS) out.right  -= half_lo;
        if (zone.y > EPS)                out.top    += half_hi;
        if (zone.y + zone.h < 1.0 - EPS) out.bottom -= half_lo;
    }

    if (out.right < out.left) {
        out.right = out.left;
    }
    if (out.bottom < out.top) {
        out.bottom = out.top;
    }
    return out;
}

bool zones_hit_test(HMONITOR hmon, POINT pt_screen, size_t *out_zone_idx) {
    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr) {
        return false;
    }

    for (size_t i = 0; i < mon->zone_count; i++) {
        RECT r = zones_compute_pixel_rect(mon->work_area, mon->zones[i].rect);
        if (PtInRect(&r, pt_screen)) {
            if (out_zone_idx != nullptr) {
                *out_zone_idx = i;
            }
            return true;
        }
    }

    return false;
}

// Width of the invisible borders around the visible frame, per side
static RECT measure_insets(HWND hwnd) {
    RECT insets = {}, win = {}, frame = {};
    if (motion_get_insets(hwnd, &insets)) {
        return insets; // A moving window cannot be measured reliably
    }
    if (GetWindowRect(hwnd, &win) &&
        SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) {
        insets = (RECT){ frame.left - win.left, frame.top - win.top,
                         win.right - frame.right, win.bottom - frame.bottom };
    }
    return insets;
}

// Window rectangle that makes the visible frame fill `target`
static RECT outer_rect_in_zone(HWND hwnd, HMONITOR hmon, RECT target, RECT *out_insets) {
    // If crossing onto a different monitor, move there first so the window receives
    // WM_DPICHANGED and reports accurate DWM extended frame bounds for the new DPI.
    if (MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) != hmon) {
        motion_cancel(hwnd);
        SetWindowPos(hwnd, HWND_TOP, target.left, target.top, target.right - target.left, target.bottom - target.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    RECT insets = measure_insets(hwnd);
    *out_insets = insets;
    return (RECT){ target.left - insets.left, target.top - insets.top,
                   target.right + insets.right, target.bottom + insets.bottom };
}

bool zones_snap_window(HWND hwnd, HMONITOR hmon, Zone zone) {
    if (hwnd == nullptr || !IsWindow(hwnd) || !window_on_active_desktop(hwnd)) {
        return false;
    }

    bool restored = IsZoomed(hwnd) || IsIconic(hwnd);
    if (restored) {
        ShowWindow(hwnd, SW_RESTORE);
    }

    if (hmon == nullptr) {
        hmon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    }

    MONITORINFO mi = { .cbSize = sizeof(MONITORINFO) };
    if (!GetMonitorInfoW(hmon, &mi)) {
        return false;
    }

    WindowState *st = find_window_state(hwnd);
    if (st != nullptr) {
        st->maximizing_until = 0;
    }
    update_title_bar(hwnd);

    RECT insets = {};
    RECT outer  = outer_rect_in_zone(hwnd, hmon, zones_compute_pixel_rect(mi.rcWork, zone), &insets);

    // Windows already animates a restore; a second motion on top would look like a stumble
    if (restored) {
        motion_cancel(hwnd);
    }
    bool placed = (!restored && motion_move_window(hwnd, outer, insets)) || SetWindowPos(
        hwnd, HWND_TOP,
        outer.left, outer.top, outer.right - outer.left, outer.bottom - outer.top,
        SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW
    ) != 0;
    // SWP_SHOWWINDOW makes the window visible, so it is no longer hidden by WMStack
    hidden_untrack(hwnd);
    st = find_window_state(hwnd);
    if (placed && st != nullptr) {
        st->is_fullscreen     = false;
        st->minimized_in_zone = false;
    }
    return placed;
}

bool zones_window_overrides_zone(HWND hwnd, const MonitorZones *mon, size_t zone_idx) {
    if (hwnd == nullptr || mon == nullptr || zone_idx >= mon->zone_count) {
        return false;
    }
    const WindowState *st = find_window_state(hwnd);
    if (IsZoomed(hwnd) || (st != nullptr && st->is_fullscreen)) {
        return true;
    }

    // Apps go fullscreen on their own too. A zone that fills the whole monitor proves nothing.
    RECT screen = mon->monitor_area;
    RECT zone   = zones_compute_pixel_rect(mon->work_area, mon->zones[zone_idx].rect);
    RECT rc     = {};
    RECT common = {};
    return !EqualRect(&zone, &screen) && GetWindowRect(hwnd, &rc) &&
           IntersectRect(&common, &rc, &screen) && EqualRect(&common, &screen);
}

// Re-place a zone's active window after its geometry changed. Minimized windows stay minimized.
// With `keep_expanded`, maximized and fullscreen windows are left alone too: used when the user
// did not ask for a new arrangement (desktop switch, config reload, display change).
static void resnap_active(MonitorZones *mon, size_t zone_idx, bool keep_expanded) {
    ZoneStack *z = &mon->zones[zone_idx];
    if (z->count == 0) {
        return;
    }
    HWND active = z->windows[z->active_idx];
    if (IsHungAppWindow(active)) { // Waiting for it would hold up everything else
        RECT insets = {};
        RECT outer  = outer_rect_in_zone(active, mon->handle, zones_compute_pixel_rect(mon->work_area, z->rect), &insets);
        ShowWindowAsync(active, SW_SHOWNA);
        if (!IsIconic(active) && !zones_window_overrides_zone(active, mon, zone_idx)) {
            SetWindowPos(active, nullptr, outer.left, outer.top, outer.right - outer.left, outer.bottom - outer.top,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        }
        return;
    }
    if (!IsIconic(active) &&
        !(keep_expanded && zones_window_overrides_zone(active, mon, zone_idx))) {
        zones_snap_window(active, mon->handle, z->rect);
    }
    if (!IsWindowVisible(active)) {
        stack_show(active, SW_SHOWNA); // Keeps the minimized/maximized state
    }
    tuck_all_behind(z);
}

static bool remove_window_from_all_zones_ex(HWND hwnd, bool focus_replacement) {
    if (hwnd == nullptr) {
        return false;
    }

    for (size_t m_idx = 0; m_idx < g_monitor_count; m_idx++) {
        MonitorZones *mon = &g_monitors[m_idx];
        if (!mon->connected) {
            continue;
        }

        for (size_t z_idx = 0; z_idx < mon->zone_count; z_idx++) {
            ZoneStack *z = &mon->zones[z_idx];

            for (size_t i = 0; i < z->count; i++) {
                if (z->windows[i] == hwnd) {
                    bool was_active = (i == z->active_idx);

                    for (size_t j = i; j + 1 < z->count; j++) {
                        z->windows[j] = z->windows[j + 1];
                    }
                    z->count--;

                    if (!was_active && i < z->active_idx && z->active_idx > 0) {
                        z->active_idx--;
                    }

                    // Clean up any other dead handles in this stack
                    prune_dead_windows(mon, z_idx, false);

                    if (z->count == 0) {
                        z->active_idx = 0;
                    } else {
                        if (z->active_idx >= z->count) {
                            z->active_idx = z->count - 1;
                        }
                        if (was_active) {
                            HWND next = z->windows[z->active_idx];
                            stack_show(next, focus_replacement ? SW_SHOW : SW_SHOWNA);
                            zones_snap_window(next, mon->handle, z->rect);
                            if (focus_replacement) {
                                stack_focus(next);
                            }
                        }
                    }
                    return true;
                }
            }

            prune_dead_windows(mon, z_idx, focus_replacement);
        }
    }

    return false;
}

static size_t find_least_populated_zone(MonitorZones *mon) {
    if (mon == nullptr || mon->zone_count == 0) {
        return 0;
    }
    size_t best_zone = 0;
    size_t min_count = MAX_STACK + 1;
    for (size_t z_idx = 0; z_idx < mon->zone_count; z_idx++) {
        prune_dead_windows(mon, z_idx, false);
        if (mon->zones[z_idx].count < min_count) {
            min_count = mon->zones[z_idx].count;
            best_zone = z_idx;
        }
    }
    return best_zone;
}

// ---------------------------------------------------------------------------
// Dynamic layouts
//
// Every window gets a zone of its own, so zones come and go with the windows. Closing one renumbers those
// after it. That is why whatever takes a window out of its zone leaves the zone empty, and calls
// settle_tiles() once it no longer needs the numbers. tiles.h has the arithmetic.
// ---------------------------------------------------------------------------

constexpr ULONGLONG LEAST_SIZE_MS = 1000; // How long the answer of an app about its minimum size is used

static double tiles_aspect(const MonitorZones *mon) {
    RECT area = padded_area(mon->work_area, (Zone){});
    LONG w = area.right - area.left, h = area.bottom - area.top;
    return w > 0 && h > 0 ? (double)w / h : 1.0;
}

static double main_share(const MonitorZones *mon) {
    double share = mon->has_overrides[LAYOUT_MASTER_STACK] ? mon->layout_overrides[LAYOUT_MASTER_STACK][0].w
                                                           : g_layouts[LAYOUT_MASTER_STACK].zones[0].w;
    return fmin(fmax(share, MIN_TILE_DIM), 1.0 - MIN_TILE_DIM);
}

// The smallest zone a window fits in, as a part of the monitor
static TileSize window_minimum(const MonitorZones *mon, HWND hwnd) {
    WindowState *st = find_window_state(hwnd);
    if (st == nullptr) {
        return (TileSize){ MIN_TILE_DIM, MIN_TILE_DIM };
    }
    ULONGLONG now = GetTickCount64();
    UINT      dpi = GetDpiForWindow(hwnd);
    if (dpi > 0 && !IsHungAppWindow(hwnd) && (st->least_dpi != dpi || now - st->least_tick > LEAST_SIZE_MS)) {
        MINMAXINFO info   = { .ptMinTrackSize = { GetSystemMetrics(SM_CXMINTRACK), GetSystemMetrics(SM_CYMINTRACK) } };
        DWORD_PTR  result = 0;
        st->least_tick    = now; // Also without an answer: not to wait for it again right away
        st->least_dpi     = dpi;
        if (SendMessageTimeoutW(hwnd, WM_GETMINMAXINFO, 0, (LPARAM)&info, SMTO_ABORTIFHUNG, 100, &result) != 0) {
            // The answer is in the app's own scaling. Windows enlarges it where the app does not scale.
            RECT   insets = IsIconic(hwnd) ? (RECT){} : measure_insets(hwnd);
            double here   = monitor_dpi(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
            st->least     = (TileSize){ (double)info.ptMinTrackSize.x / dpi - (insets.left + insets.right) / here,
                                        (double)info.ptMinTrackSize.y / dpi - (insets.top + insets.bottom) / here };
        }
    }
    RECT   area  = padded_area(mon->work_area, (Zone){});
    double scale = monitor_dpi(mon->handle);
    double gap   = (double)config_get()->spacing.zone_gap_px + 1.0; // And one for rounding
    double w     = (st->least.w * scale + gap) / fmax(area.right - area.left, 1.0);
    double h     = (st->least.h * scale + gap) / fmax(area.bottom - area.top, 1.0);
    return (TileSize){ fmin(fmax(w, MIN_TILE_DIM), 1.0), fmin(fmax(h, MIN_TILE_DIM), 1.0) };
}

// Any window of a stack can come to the front, so all of them count, except `leaving`
static void read_tiles(const MonitorZones *mon, HWND leaving, Zone *rects, TileSize *mins) {
    for (size_t i = 0; i < mon->zone_count; i++) {
        const ZoneStack *z = &mon->zones[i];
        rects[i] = z->rect;
        mins[i]  = (TileSize){ MIN_TILE_DIM, MIN_TILE_DIM };
        for (size_t k = 0; k < z->count; k++) {
            if (z->windows[k] != leaving) {
                TileSize need = window_minimum(mon, z->windows[k]);
                mins[i] = (TileSize){ fmax(mins[i].w, need.w), fmax(mins[i].h, need.h) };
            }
        }
    }
}

static void write_tiles(MonitorZones *mon, const Zone *rects) {
    constexpr double SAME = 1e-7;
    for (size_t i = 0; i < mon->zone_count; i++) {
        Zone *z = &mon->zones[i].rect;
        if (fabs(z->x - rects[i].x) > SAME || fabs(z->y - rects[i].y) > SAME || fabs(z->w - rects[i].w) > SAME ||
            fabs(z->h - rects[i].h) > SAME) {
            *z = rects[i];
            mon->zones[i].misplaced = true;
        }
    }
}

static void close_empty_tiles(MonitorZones *mon) {
    for (size_t i = mon->zone_count; i-- > 0 && mon->zone_count > 1;) {
        if (mon->zones[i].count > 0) {
            continue;
        }
        size_t count = mon->zone_count;
        Zone   rects[MAX_ZONES_PER_LAYOUT] = {};
        for (size_t k = 0; k < count; k++) {
            rects[k] = mon->zones[k].rect;
        }
        if (mon->layout == LAYOUT_MASTER_STACK) {
            tiles_main_stack(rects, count - 1, main_share(mon));
        } else {
            tiles_remove(rects, count, i, tiles_aspect(mon));
        }
        memmove(&mon->zones[i], &mon->zones[i + 1], (count - i - 1) * sizeof(ZoneStack));
        mon->zones[count - 1] = (ZoneStack){};
        mon->zone_count       = count - 1;
        write_tiles(mon, rects);
        if (g_has_selection && g_selected_hmon == mon->handle &&
            (g_selected_zone_idx > i || g_selected_zone_idx == count - 1)) {
            g_selected_zone_idx--;
        }
    }
}

typedef struct {
    size_t at;         // The zone that gives up some of its space
    bool   horizontal;
    bool   after;      // The new zone comes after it, on screen and in the numbering
    double share;
} TileCut;

// Adds an empty zone for `hwnd`, number `pos` in `rects`. Returns false and changes nothing if the windows
// would get too small.
static bool insert_tile(MonitorZones *mon, HWND hwnd, Zone *rects, size_t pos) {
    size_t   count = mon->zone_count;
    Zone     now[MAX_ZONES_PER_LAYOUT]  = {};
    TileSize mins[MAX_ZONES_PER_LAYOUT] = {};
    read_tiles(mon, hwnd, now, mins);
    memmove(&mins[pos + 1], &mins[pos], (count - pos) * sizeof(TileSize));
    mins[pos] = window_minimum(mon, hwnd);
    if (!tiles_fit(rects, mins, count + 1, tiles_aspect(mon), false)) {
        return false;
    }
    memmove(&mon->zones[pos + 1], &mon->zones[pos], (count - pos) * sizeof(ZoneStack));
    mon->zones[pos] = (ZoneStack){};
    mon->zone_count = count + 1;
    write_tiles(mon, rects);
    if (g_has_selection && g_selected_hmon == mon->handle && g_selected_zone_idx >= pos) {
        g_selected_zone_idx++;
    }
    return true;
}

static bool cut_tile(MonitorZones *mon, HWND hwnd, TileCut cut, size_t *out) {
    size_t count = mon->zone_count;
    if (count >= MAX_ZONES_PER_LAYOUT || cut.at >= count) {
        return false;
    }
    Zone rects[MAX_ZONES_PER_LAYOUT] = {};
    for (size_t i = 0; i < count; i++) {
        rects[i] = mon->zones[i].rect;
    }
    if (mon->layout == LAYOUT_MASTER_STACK) { // Only the position matters
        tiles_main_stack(rects, count + 1, main_share(mon));
    } else {
        tiles_split(rects, count, cut.at, cut.horizontal, cut.after, cut.share);
    }
    *out = cut.at + (cut.after ? 1 : 0);
    return insert_tile(mon, hwnd, rects, *out);
}

// Opens the zone again that a window has left
static bool reopen_tile(MonitorZones *mon, HWND hwnd, const WindowState *st, size_t *out) {
    size_t count = mon->zone_count;
    if (mon->layout == LAYOUT_MASTER_STACK) {
        bool last = st->last_zone_idx >= count;
        return cut_tile(mon, hwnd, (TileCut){ .at = last ? count - 1 : st->last_zone_idx, .after = last }, out);
    }
    Zone rects[MAX_ZONES_PER_LAYOUT] = {};
    for (size_t i = 0; i < count; i++) {
        rects[i] = mon->zones[i].rect;
    }
    return count < MAX_ZONES_PER_LAYOUT &&
           tiles_put_back(rects, count, st->last_rect, st->last_space, tiles_aspect(mon), out) &&
           insert_tile(mon, hwnd, rects, *out);
}

// Finds a place for one more window: beside `beside`, or else in the largest zone that has room for it
static bool open_tile(MonitorZones *mon, HWND hwnd, size_t beside, size_t *out) {
    if (mon->zone_count == 1 && mon->zones[0].count == 0) {
        *out = 0;
        return true;
    }
    if (mon->layout == LAYOUT_MASTER_STACK) {
        return cut_tile(mon, hwnd, (TileCut){ .at = mon->zone_count - 1, .after = true }, out);
    }
    double aspect = tiles_aspect(mon);
    for (int turned = 0; turned < 2; turned++) { // Across the longer side, or else across the shorter one
        bool tried[MAX_ZONES_PER_LAYOUT] = {};
        for (size_t n = 0; n < mon->zone_count; n++) {
            bool   given = n == 0 && beside < mon->zone_count;
            size_t at    = given ? beside : NO_ZONE;
            for (size_t i = 0; !given && i < mon->zone_count; i++) {
                const Zone *a = &mon->zones[i].rect, *b = at != NO_ZONE ? &mon->zones[at].rect : nullptr;
                if (!tried[i] && (b == nullptr || a->w * a->h > b->w * b->h + TILE_EPS)) {
                    at = i;
                }
            }
            tried[at]        = true;
            const Zone *zone = &mon->zones[at].rect;
            bool horizontal  = (zone->w * aspect >= zone->h) != (turned == 1);
            if (cut_tile(mon, hwnd, (TileCut){ .at = at, .horizontal = horizontal, .after = true, .share = 0.5 }, out)) {
                return true;
            }
        }
    }
    return false;
}

// Adds a window without placing it. Without room for one more zone it waits in a stack.
static void join_tiles(MonitorZones *mon, HWND hwnd) {
    size_t at     = 0;
    bool   opened = open_tile(mon, hwnd, NO_ZONE, &at);
    if (!opened) {
        at = find_least_populated_zone(mon);
    }
    ZoneStack *z = &mon->zones[at];
    if (z->count >= MAX_STACK) {
        stack_show(hwnd, SW_SHOWNA); // Never strand it hidden
        return;
    }
    HWND front = z->count > 0 ? z->windows[z->active_idx] : nullptr;
    z->windows[z->count++] = hwnd;
    z->misplaced           = true;
    WindowState *st = find_window_state(hwnd);
    if (st != nullptr) {
        st->crowded = !opened;
    }
    if (front == nullptr || hwnd == GetForegroundWindow()) {
        z->active_idx = z->count - 1;
        stack_hide(front);
    } else {
        stack_hide(hwnd);
    }
}

// The windows of another layout, those in front first
static void gather_tiles(MonitorZones *mon, LayoutId layout) {
    static ZoneStack old[MAX_ZONES_PER_LAYOUT];
    size_t old_count = mon->zone_count;
    memcpy(old, mon->zones, sizeof(old));
    memset(mon->zones, 0, sizeof(mon->zones));
    apply_layout_geometry(mon, layout);
    for (int behind = 0; behind < 2; behind++) {
        for (size_t z_idx = 0; z_idx < old_count; z_idx++) {
            for (size_t i = 0; i < old[z_idx].count; i++) {
                HWND hwnd = old[z_idx].windows[i];
                if ((i != old[z_idx].active_idx) == (behind == 1) && IsWindow(hwnd)) {
                    join_tiles(mon, hwnd);
                }
            }
        }
    }
}

// Gives up the last zone, but not the selected one. Returns false if no stack has room for its windows.
static bool stack_last_tile(MonitorZones *mon) {
    size_t from = mon->zone_count - 1, to = NO_ZONE;
    if (g_has_selection && g_selected_hmon == mon->handle && g_selected_zone_idx == from) {
        from--;
    }
    for (size_t i = 0; i < mon->zone_count; i++) {
        if (i != from && (to == NO_ZONE || mon->zones[i].count < mon->zones[to].count)) {
            to = i;
        }
    }
    ZoneStack moved = mon->zones[from];
    if (mon->zones[to].count + moved.count > MAX_STACK) {
        return false;
    }
    mon->zones[from].count = 0;
    close_empty_tiles(mon);
    ZoneStack *dest = &mon->zones[to > from ? to - 1 : to];
    for (size_t i = 0; i < moved.count; i++) {
        dest->windows[dest->count++] = moved.windows[i];
        WindowState *st = find_window_state(moved.windows[i]);
        if (st != nullptr) {
            st->crowded = true;
        }
        stack_hide(moved.windows[i]);
    }
    return true;
}

// Gives a window that waits in a stack its own zone. Returns false if there is none, or still no room.
static bool unstack_one_tile(MonitorZones *mon) {
    for (size_t z_idx = 0; z_idx < mon->zone_count; z_idx++) {
        for (size_t i = 0; i < mon->zones[z_idx].count; i++) {
            HWND hwnd       = mon->zones[z_idx].windows[i];
            WindowState *st = find_window_state(hwnd);
            size_t at       = 0;
            if (st == nullptr || !st->crowded) {
                continue;
            }
            if (mon->zones[z_idx].count == 1) {
                st->crowded = false; // The others have gone
                continue;
            }
            if (IsIconic(hwnd) || !open_tile(mon, hwnd, NO_ZONE, &at)) {
                continue; // A minimized window would leave a hole
            }
            ZoneStack *z = &mon->zones[at <= z_idx ? z_idx + 1 : z_idx];
            memmove(&z->windows[i], &z->windows[i + 1], (z->count - i - 1) * sizeof(HWND));
            z->count--;
            z->misplaced |= i == z->active_idx;
            if (z->active_idx > i || z->active_idx >= z->count) {
                z->active_idx--;
            }
            mon->zones[at].windows[0] = hwnd;
            mon->zones[at].count      = 1;
            mon->zones[at].misplaced  = true;
            st->crowded               = false;
            return true;
        }
    }
    return false;
}

// Fits the zones to the windows, without placing them
static void fit_tiles(MonitorZones *mon) {
    HWND selected = g_has_selection && g_selected_hmon == mon->handle ? zones_get_selected_window() : nullptr;
    for (size_t i = 0; i < mon->zone_count; i++) {
        ZoneStack *z = &mon->zones[i];
        HWND front   = z->count > 0 ? z->windows[z->active_idx] : nullptr;
        prune_dead_windows(mon, i, false);
        z->misplaced |= z->count > 0 && z->windows[z->active_idx] != front;
    }
    close_empty_tiles(mon);
    for (bool done = false; !done;) {
        Zone     rects[MAX_ZONES_PER_LAYOUT] = {};
        TileSize mins[MAX_ZONES_PER_LAYOUT]  = {};
        read_tiles(mon, nullptr, rects, mins);
        done = tiles_fit(rects, mins, mon->zone_count, tiles_aspect(mon), false) || mon->zone_count == 1 ||
               !stack_last_tile(mon);
        if (done) {
            write_tiles(mon, rects);
        }
    }
    while (unstack_one_tile(mon)) {
    }
    find_stack(mon, 1, selected, nullptr, &g_selected_zone_idx);
}

static void settle_tiles(void) {
    for (size_t m = 0; g_desktop_ready && m < g_monitor_count; m++) {
        MonitorZones *mon = &g_monitors[m];
        if (!mon->connected || mon->has_parked || !zones_layout_is_dynamic(mon->layout)) {
            continue;
        }
        fit_tiles(mon);
        for (size_t i = 0; i < mon->zone_count; i++) {
            ZoneStack *z = &mon->zones[i];
            if (z->misplaced && z->count > 0 && !is_being_dragged(z->windows[z->active_idx])) {
                z->misplaced = false;
                resnap_active(mon, i, true);
            }
        }
    }
}
static bool place_window(HMONITOR hmon, size_t zone_idx, HWND hwnd, bool crowded) {
    if (!zones_is_manageable_window(hwnd)) {
        return false;
    }

    if (hmon == nullptr) {
        hmon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    }

    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr || zone_idx >= mon->zone_count) {
        return false;
    }

    // Check if already the active window of this exact zone; if so, just re-snap it
    ZoneStack *target_zone = &mon->zones[zone_idx];
    prune_dead_windows(mon, zone_idx, false);
    if (target_zone->count > 0 && target_zone->windows[target_zone->active_idx] == hwnd) {
        zones_snap_window(hwnd, mon->handle, target_zone->rect);
        stack_focus(hwnd);
        return false;
    }

    // A full destination must not detach the window from its source stack.
    if (target_zone->count >= MAX_STACK) {
        bool already_here = false;
        for (size_t i = 0; i < target_zone->count; i++) {
            if (target_zone->windows[i] == hwnd) {
                already_here = true;
                break;
            }
        }
        if (!already_here) {
            return false;
        }
    }

    remove_window_from_all_zones_ex(hwnd, false);
    forget_away(hwnd); // Brings it here from another workspace
    unpark_window(hwnd);
    prune_dead_windows(mon, zone_idx, false);

    WindowState *st = remember_original_rect(hwnd);
    if (st != nullptr) {
        st->is_fullscreen = false;
        st->detached      = false;
    }

    size_t prev_idx = target_zone->active_idx;
    HWND   prev     = target_zone->count > 0 ? target_zone->windows[prev_idx] : nullptr;

    target_zone->windows[target_zone->count] = hwnd;
    target_zone->active_idx                  = target_zone->count;
    target_zone->count++;

    // Never hide the previous window for one that could not take its place
    if (!zones_snap_window(hwnd, mon->handle, target_zone->rect)) {
        target_zone->count--;
        target_zone->active_idx = prev_idx;
        return false;
    }
    target_zone->misplaced = false;
    st = find_window_state(hwnd);
    if (st != nullptr) {
        st->crowded = crowded;
    }
    stack_focus(hwnd);
    if (prev != nullptr) {
        stack_hide(prev); // Only now, so the wallpaper never shows through
    }
    zones_set_selected_zone(mon->handle, zone_idx);
    return target_zone->count > 1;
}

bool zones_add_window(HMONITOR hmon, size_t zone_idx, HWND hwnd) {
    bool stacked = place_window(hmon, zone_idx, hwnd, false);
    settle_tiles();
    return stacked;
}

// Tiles a window beside a zone, or with NO_ZONE where there is most room. If there is none, it joins the
// stack of `otherwise`, or with NO_ZONE the smallest one. Fixed layouts only have the latter.
static bool tile_window(MonitorZones *mon, size_t beside, size_t otherwise, HWND hwnd) {
    HMONITOR at     = nullptr;
    size_t zone_idx = 0;
    bool opened     = true;
    if (!zones_layout_is_dynamic(mon->layout)) {
        zone_idx = otherwise != NO_ZONE ? otherwise : find_least_populated_zone(mon);
    } else if (!zones_find_window(hwnd, &at, &zone_idx, nullptr) || at != mon->handle ||
               mon->zones[zone_idx].count > 1) {
        if (!zones_is_manageable_window(hwnd)) {
            return false;
        }
        remember_original_rect(hwnd);
        opened = open_tile(mon, hwnd, beside, &zone_idx);
        if (!opened) {
            zone_idx = otherwise < mon->zone_count ? otherwise : find_least_populated_zone(mon);
        }
    }
    bool stacked = place_window(mon->handle, zone_idx, hwnd, !opened);
    settle_tiles();
    return stacked;
}

static bool tile_new_window(MonitorZones *mon, HWND hwnd) {
    bool working_here = g_has_selection && g_selected_hmon == mon->handle;
    return tile_window(mon, working_here ? g_selected_zone_idx : NO_ZONE, NO_ZONE, hwnd);
}

// Back to the place it left. In a dynamic layout that zone may have been closed meanwhile.
static bool tile_returning_window(MonitorZones *mon, HWND hwnd) {
    const WindowState *st = find_window_state(hwnd);
    size_t zone_idx       = st->last_zone_idx;
    if (!zones_layout_is_dynamic(mon->layout) ||
        (!st->last_alone && !st->crowded && zone_idx < mon->zone_count)) {
        return zones_add_window(mon->handle, zone_idx, hwnd);
    }
    if (zones_find_window(hwnd, nullptr, nullptr, nullptr) || (mon->zone_count == 1 && mon->zones[0].count == 0)) {
        return tile_new_window(mon, hwnd);
    }
    remember_original_rect(hwnd);
    if (!reopen_tile(mon, hwnd, find_window_state(hwnd), &zone_idx)) {
        return tile_new_window(mon, hwnd);
    }
    bool stacked = place_window(mon->handle, zone_idx, hwnd, false);
    settle_tiles();
    return stacked;
}

// Only the windows trade places
static void swap_zones(MonitorZones *from, size_t zone_idx, MonitorZones *to, size_t to_idx) {
    ZoneStack *a = &from->zones[zone_idx], *b = &to->zones[to_idx];
    ZoneStack kept = *a;
    Zone a_rect = a->rect, b_rect = b->rect;
    *a      = *b;
    *b      = kept;
    a->rect = a_rect;
    b->rect = b_rect;

    resnap_active(to, to_idx, true);
    resnap_active(from, zone_idx, true);
    zones_set_selected_zone(to->handle, to_idx);
    settle_tiles();
}

static bool selection_is_stacked(void) {
    const MonitorZones *mon = g_has_selection ? zones_get_monitor(g_selected_hmon) : nullptr;
    return mon != nullptr && g_selected_zone_idx < mon->zone_count && mon->zones[g_selected_zone_idx].count > 1;
}

bool zones_is_floating(HWND hwnd) {
    return is_window_floating(hwnd);
}

void zones_float_in_place(HWND hwnd) {
    HMONITOR hmon   = nullptr;
    size_t zone_idx = 0;
    WindowState *st = zones_find_window(hwnd, &hmon, &zone_idx, nullptr) ? get_or_create_window_state(hwnd) : nullptr;
    if (st == nullptr) {
        return;
    }
    remember_place(st, zones_get_monitor(hmon), zone_idx);
    st->is_floating   = true;
    st->is_fullscreen = false;
    remove_window_from_all_zones_ex(hwnd, false);
    settle_tiles();
}

// In a dynamic layout, a window trades places with the one it is dropped on, or shares its space if it
// comes from elsewhere
static bool drop_on_tile(MonitorZones *mon, size_t zone_idx, HWND hwnd) {
    HMONITOR at = nullptr;
    size_t from = 0;
    if (zone_idx < mon->zone_count && zones_find_window(hwnd, &at, &from, nullptr) && at == mon->handle) {
        if (from == zone_idx) {
            return zones_add_window(mon->handle, zone_idx, hwnd);
        }
        if (mon->zones[from].count == 1) {
            swap_zones(mon, from, mon, zone_idx);
            return selection_is_stacked();
        }
    }
    return tile_window(mon, zone_idx, zone_idx, hwnd);
}

bool zones_drop_window(HMONITOR hmon, size_t zone_idx, HWND hwnd) {
    WindowState *st = find_window_state(hwnd);
    bool floating   = st != nullptr && st->is_floating;
    if (floating) {
        st->is_floating = false;
    }
    MonitorZones *mon = zones_get_monitor(hmon);
    bool stacked = mon != nullptr && zones_layout_is_dynamic(mon->layout) ? drop_on_tile(mon, zone_idx, hwnd)
                                                                          : zones_add_window(hmon, zone_idx, hwnd);
    st = floating && !zones_find_window(hwnd, nullptr, nullptr, nullptr) ? find_window_state(hwnd) : nullptr;
    if (st != nullptr) {
        st->is_floating = true; // The zone was full, or it cannot be tiled
    }
    return stacked;
}

void zones_toggle_float(HWND hwnd) {
    if (!g_desktop_ready || hwnd == nullptr || !IsWindow(hwnd)) {
        return;
    }
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (root != nullptr) {
        hwnd = root;
    }
    if (!window_on_active_desktop(hwnd) || find_away(hwnd) != nullptr) {
        return;
    }

    WindowState *st = find_window_state(hwnd);
    if (st != nullptr && st->is_floating) {
        st->is_floating   = false;
        st->is_fullscreen = false;

        MonitorZones *last = remembered_monitor(st);
        MonitorZones *mon  = last != nullptr ? last : zones_get_monitor(zones_get_target_monitor(hwnd));
        if (last != nullptr) {
            tile_returning_window(last, hwnd);
        } else if (mon != nullptr && zones_layout_is_dynamic(mon->layout)) {
            tile_new_window(mon, hwnd);
        } else if (mon != nullptr) {
            zones_add_window(mon->handle, 0, hwnd);
        }
        return;
    }

    HMONITOR cur_hmon = nullptr;
    size_t cur_zone   = 0;
    bool in_zone      = zones_find_window(hwnd, &cur_hmon, &cur_zone, nullptr);
    if (!in_zone && !zones_is_manageable_window(hwnd)) {
        return;
    }

    st = remember_original_rect(hwnd);
    if (st != nullptr) {
        if (in_zone) {
            remember_place(st, zones_get_monitor(cur_hmon), cur_zone);
        }
        st->is_floating   = true;
        st->is_fullscreen = false;
    }

    if (in_zone) {
        remove_window_from_all_zones_ex(hwnd, false);
    }

    if (st != nullptr && st->has_original_rect) {
        if (IsZoomed(hwnd)) {
            ShowWindow(hwnd, SW_RESTORE);
        }
        update_title_bar(hwnd); // Before it moves: its original place was with the title bar
        RECT r = st->original_rect;
        if (!motion_move_window(hwnd, r, measure_insets(hwnd))) {
            SetWindowPos(
                hwnd,
                HWND_TOP,
                r.left,
                r.top,
                r.right - r.left,
                r.bottom - r.top,
                SWP_NOOWNERZORDER | SWP_SHOWWINDOW
            );
        }
        stack_focus(hwnd);
    }
    settle_tiles();
}

void zones_toggle_fullscreen(HWND hwnd) {
    if (!g_desktop_ready || hwnd == nullptr || !IsWindow(hwnd)) {
        return;
    }
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (root != nullptr) {
        hwnd = root;
    }
    if (!window_on_active_desktop(hwnd) || find_away(hwnd) != nullptr) {
        return;
    }

    motion_cancel(hwnd);
    WindowState *st = find_window_state(hwnd);
    if (st != nullptr && st->is_fullscreen) {
        st->is_fullscreen = false;

        HMONITOR cur_hmon = nullptr;
        size_t cur_zone   = 0;
        if (!st->is_floating && zones_find_window(hwnd, &cur_hmon, &cur_zone, nullptr)) {
            MonitorZones *mon = zones_get_monitor(cur_hmon);
            if (mon != nullptr && cur_zone < mon->zone_count) {
                zones_snap_window(hwnd, mon->handle, mon->zones[cur_zone].rect);
                stack_focus(hwnd);
                return;
            }
        }

        if (st->has_pre_fullscreen_rect) {
            RECT r = st->pre_fullscreen_rect;
            SetWindowPos(
                hwnd,
                HWND_TOP,
                r.left,
                r.top,
                r.right - r.left,
                r.bottom - r.top,
                SWP_NOOWNERZORDER | SWP_SHOWWINDOW
            );
            stack_focus(hwnd);
        }
        return;
    }

    HMONITOR cur_hmon = nullptr;
    size_t cur_zone   = 0;
    bool in_zone      = zones_find_window(hwnd, &cur_hmon, &cur_zone, nullptr);
    bool is_floating  = (st != nullptr && st->is_floating);
    if (!in_zone && !is_floating && !zones_is_manageable_window(hwnd)) {
        return;
    }

    st = get_or_create_window_state(hwnd);
    if (st != nullptr) {
        RECT cur_rc = {};
        if (GetWindowRect(hwnd, &cur_rc)) {
            st->pre_fullscreen_rect     = cur_rc;
            st->has_pre_fullscreen_rect = true;
            if (!st->has_original_rect) {
                st->original_rect     = cur_rc;
                st->has_original_rect = true;
            }
        }
        st->is_fullscreen = true;
    }

    HMONITOR target_hmon = in_zone ? cur_hmon : MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { .cbSize = sizeof(mi) };
    if (GetMonitorInfoW(target_hmon, &mi)) {
        if (IsZoomed(hwnd)) {
            ShowWindow(hwnd, SW_RESTORE);
        }
        RECT mr = mi.rcMonitor;
        SetWindowPos(
            hwnd,
            HWND_TOP,
            mr.left,
            mr.top,
            mr.right - mr.left,
            mr.bottom - mr.top,
            SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW
        );
        stack_focus(hwnd);
    }
}

static size_t find_edge_zone(const MonitorZones *mon, int dx, int dy) {
    if (mon == nullptr || mon->zone_count <= 1) {
        return 0;
    }

    size_t best_idx = 0;
    double best_key = 0.0;
    bool have_best  = false;

    for (size_t i = 0; i < mon->zone_count; i++) {
        Zone z    = mon->zones[i].rect;
        double cx = z.x + z.w * 0.5;
        double cy = z.y + z.h * 0.5;
        double key = 0.0;
        if (dx < 0)      key = cx;        // Leftmost
        else if (dx > 0) key = -cx;       // Rightmost
        else if (dy < 0) key = cy;        // Topmost
        else             key = -cy;       // Bottommost

        if (!have_best || key < best_key) {
            have_best = true;
            best_key  = key;
            best_idx  = i;
        }
    }
    return best_idx;
}

static MonitorZones *find_neighbor_monitor(
    const MonitorZones *from, size_t from_idx, int dx, int dy, size_t *out_zone
) {
    bool horizontal = dx != 0;
    bool negative   = dx < 0 || dy < 0;
    Zone source     = from->zones[from_idx].rect;
    double axis_pos = horizontal
        ? from->work_area.top + (source.y + source.h * 0.5) *
            ((double)from->work_area.bottom - from->work_area.top)
        : from->work_area.left + (source.x + source.w * 0.5) *
            ((double)from->work_area.right - from->work_area.left);
    double from_start = horizontal ? from->monitor_area.left : from->monitor_area.top;
    double from_end   = horizontal ? from->monitor_area.right : from->monitor_area.bottom;

    MonitorZones *best = nullptr;
    double best_score = 0.0;
    for (size_t i = 0; i < g_monitor_count; i++) {
        MonitorZones *candidate = &g_monitors[i];
        if (candidate == from || !candidate->connected || candidate->zone_count == 0) {
            continue;
        }

        RECT area = candidate->monitor_area;
        double start = horizontal ? area.left : area.top;
        double end   = horizontal ? area.right : area.bottom;
        double gap   = negative ? from_start - end : start - from_end;
        if (gap < 0.0) {
            continue; // The monitor must lie beyond the requested edge.
        }

        double low  = horizontal ? area.top : area.left;
        double high = horizontal ? area.bottom : area.right;
        double offset = fmax(0.0, fmax(low - axis_pos, axis_pos - high));
        double score  = gap + offset * 2.5;
        if (best == nullptr || score < best_score) {
            best       = candidate;
            best_score = score;
        }
    }
    if (best == nullptr) {
        return nullptr;
    }

    // Enter at the opposite edge, keeping the closest row/column in screen pixels.
    size_t edge_idx = find_edge_zone(best, -dx, -dy);
    Zone edge       = best->zones[edge_idx].rect;
    double edge_pos = horizontal ? edge.x + edge.w * 0.5 : edge.y + edge.h * 0.5;
    size_t best_idx = edge_idx;
    double best_offset = 0.0;
    bool have_zone = false;
    for (size_t i = 0; i < best->zone_count; i++) {
        Zone z = best->zones[i].rect;
        double pos = horizontal ? z.x + z.w * 0.5 : z.y + z.h * 0.5;
        if (fabs(pos - edge_pos) > 1e-4) {
            continue;
        }
        double center = horizontal
            ? best->work_area.top + (z.y + z.h * 0.5) *
                ((double)best->work_area.bottom - best->work_area.top)
            : best->work_area.left + (z.x + z.w * 0.5) *
                ((double)best->work_area.right - best->work_area.left);
        double offset = fabs(center - axis_pos);
        if (!have_zone || offset < best_offset) {
            have_zone   = true;
            best_idx    = i;
            best_offset = offset;
        }
    }
    *out_zone = best_idx;
    return best;
}

static size_t find_neighbor_zone(
    const MonitorZones *mon, size_t from_idx, int dx, int dy, MonitorZones **out_monitor
) {
    if (mon == nullptr || mon->zone_count == 0) {
        return 0;
    }
    if (from_idx >= mon->zone_count) {
        from_idx = 0;
    }

    constexpr double EPS = 1e-4;
    Zone cur   = mon->zones[from_idx].rect;
    double cx0 = cur.x + cur.w * 0.5;
    double cy0 = cur.y + cur.h * 0.5;

    bool found        = false;
    size_t best_idx   = from_idx;
    double best_score = 1e9;

    for (size_t i = 0; i < mon->zone_count; i++) {
        if (i == from_idx) {
            continue;
        }
        Zone z     = mon->zones[i].rect;
        double cx  = z.x + z.w * 0.5;
        double cy  = z.y + z.h * 0.5;
        double ddx = cx - cx0;
        double ddy = cy - cy0;

        double primary   = 0.0;
        double secondary = 0.0;
        bool in_dir      = false;

        if (dx < 0 && ddx < -EPS) {
            in_dir    = true;
            primary   = -ddx;
            secondary = fabs(ddy);
        } else if (dx > 0 && ddx > EPS) {
            in_dir    = true;
            primary   = ddx;
            secondary = fabs(ddy);
        } else if (dy < 0 && ddy < -EPS) {
            in_dir    = true;
            primary   = -ddy;
            secondary = fabs(ddx);
        } else if (dy > 0 && ddy > EPS) {
            in_dir    = true;
            primary   = ddy;
            secondary = fabs(ddx);
        }

        if (in_dir) {
            double score = primary + secondary * 2.5;
            if (!found || score < best_score) {
                found      = true;
                best_score = score;
                best_idx   = i;
            }
        }
    }

    if (found) {
        return best_idx;
    }

    size_t next_zone = 0;
    MonitorZones *next = find_neighbor_monitor(mon, from_idx, dx, dy, &next_zone);
    if (next != nullptr) {
        *out_monitor = next;
        return next_zone;
    }

    // Wrap around to the opposite edge along the requested axis
    if (dx != 0) {
        return find_edge_zone(mon, -dx, 0);
    }
    if (dy != 0) {
        // Only wrap vertically if zones actually span different Y centers
        bool has_vertical_split = false;
        for (size_t i = 0; i < mon->zone_count; i++) {
            double cy = mon->zones[i].rect.y + mon->zones[i].rect.h * 0.5;
            if (fabs(cy - cy0) > EPS) {
                has_vertical_split = true;
                break;
            }
        }
        if (has_vertical_split) {
            return find_edge_zone(mon, 0, -dy);
        }
    }

    return from_idx;
}

void zones_set_selected_zone(HMONITOR hmon, size_t zone_idx) {
    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr || mon->zone_count == 0) {
        g_has_selection = false;
        return;
    }
    if (zone_idx >= mon->zone_count) {
        zone_idx = mon->zone_count - 1;
    }
    g_selected_hmon     = mon->handle;
    g_selected_zone_idx = zone_idx;
    g_has_selection     = true;
}

bool zones_get_selected_zone(HMONITOR *out_hmon, size_t *out_zone_idx, RECT *out_rect) {
    if (!g_desktop_ready || !g_has_selection || g_selected_hmon == nullptr) {
        return false;
    }

    MonitorZones *mon = zones_get_monitor(g_selected_hmon);
    if (mon == nullptr || mon->zone_count == 0) {
        g_has_selection = false;
        return false;
    }

    if (g_selected_zone_idx >= mon->zone_count) {
        g_selected_zone_idx = mon->zone_count - 1;
    }

    if (out_hmon != nullptr) {
        *out_hmon = mon->handle;
    }
    if (out_zone_idx != nullptr) {
        *out_zone_idx = g_selected_zone_idx;
    }
    if (out_rect != nullptr) {
        *out_rect = zones_compute_pixel_rect(mon->work_area, mon->zones[g_selected_zone_idx].rect);
    }
    return true;
}

HWND zones_get_selected_window(void) {
    if (!g_has_selection || g_selected_hmon == nullptr) {
        return nullptr;
    }

    MonitorZones *mon = zones_get_monitor(g_selected_hmon);
    if (mon == nullptr || mon->zone_count == 0 || g_selected_zone_idx >= mon->zone_count) {
        return nullptr;
    }

    ZoneStack *z = &mon->zones[g_selected_zone_idx];
    if (z->count == 0 || z->active_idx >= z->count) {
        return nullptr;
    }

    HWND h = z->windows[z->active_idx];
    return (h != nullptr && IsWindow(h) && window_on_active_desktop(h)) ? h : nullptr;
}

bool zones_move_window_direction(HWND hwnd, int dx, int dy) {
    if (!zones_is_manageable_window(hwnd)) {
        return false;
    }

    HMONITOR cur_mon = nullptr;
    size_t cur_zone  = 0;
    if (zones_find_window(hwnd, &cur_mon, &cur_zone, nullptr)) {
        MonitorZones *mon = zones_get_monitor(cur_mon);
        if (mon != nullptr && mon->zone_count > 0) {
            MonitorZones *from = mon;
            bool alone         = mon->zones[cur_zone].count == 1;
            TileCut cut        = { .at = cur_zone, .horizontal = dx != 0, .after = dx + dy > 0, .share = 0.5 };
            size_t opened      = 0;
            if (zones_layout_is_dynamic(from->layout) && !alone && cut_tile(from, hwnd, cut, &opened)) {
                return zones_add_window(from->handle, opened, hwnd); // Out of its stack, to that side
            }
            size_t next_zone = find_neighbor_zone(mon, cur_zone, dx, dy, &mon);
            if (mon != from) {
                return tile_window(mon, next_zone, next_zone, hwnd);
            }
            if (zones_layout_is_dynamic(mon->layout) && alone && next_zone != cur_zone) {
                swap_zones(mon, cur_zone, mon, next_zone); // Stacking them would close a zone
                return selection_is_stacked();
            }
            return zones_add_window(mon->handle, next_zone, hwnd);
        }
    }

    HMONITOR target_mon = zones_get_target_monitor(hwnd);
    MonitorZones *mon   = zones_get_monitor(target_mon);
    if (mon == nullptr || mon->zone_count == 0) {
        return false;
    }

    size_t target_zone = find_edge_zone(mon, dx, dy);
    return tile_window(mon, target_zone, target_zone, hwnd);
}

void zones_select_direction(int dx, int dy) {
    HMONITOR hmon    = nullptr;
    size_t cur_zone  = 0;
    bool have_cur    = false;

    if (g_has_selection && g_selected_hmon != nullptr) {
        MonitorZones *sel_mon = zones_get_monitor(g_selected_hmon);
        if (sel_mon != nullptr && sel_mon->zone_count > 0) {
            hmon     = sel_mon->handle;
            cur_zone = (g_selected_zone_idx < sel_mon->zone_count) ? g_selected_zone_idx : 0;
            have_cur = true;
        }
    }

    if (!have_cur) {
        HWND fg = GetForegroundWindow();
        if (fg != nullptr && zones_find_window(fg, &hmon, &cur_zone, nullptr)) {
            have_cur = true;
        } else {
            hmon = zones_get_target_monitor(fg);
        }
    }

    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr || mon->zone_count == 0) {
        return;
    }

    size_t next_zone = have_cur ? find_neighbor_zone(mon, cur_zone, dx, dy, &mon)
                                : find_edge_zone(mon, dx, dy);
    zones_set_selected_zone(mon->handle, next_zone);

    prune_dead_windows(mon, next_zone, false);
    ZoneStack *z = &mon->zones[next_zone];
    if (z->count > 0) {
        HWND active = z->windows[z->active_idx];
        if (active != nullptr && IsWindow(active)) {
            stack_show(active, SW_SHOW);
            stack_focus(active);
        }
    }
}

bool zones_find_window(
    HWND hwnd,
    HMONITOR *out_hmon,
    size_t *out_zone_idx,
    size_t *out_stack_idx
) {
    if (hwnd == nullptr || !window_on_active_desktop(hwnd)) {
        return false;
    }

    for (size_t m_idx = 0; m_idx < g_monitor_count; m_idx++) {
        MonitorZones *mon = &g_monitors[m_idx];
        if (!mon->connected) {
            continue;
        }

        for (size_t z_idx = 0; z_idx < mon->zone_count; z_idx++) {
            prune_dead_windows(mon, z_idx, false);
            ZoneStack *z = &mon->zones[z_idx];
            for (size_t i = 0; i < z->count; i++) {
                if (z->windows[i] == hwnd) {
                    if (out_hmon != nullptr) {
                        *out_hmon = mon->handle;
                    }
                    if (out_zone_idx != nullptr) {
                        *out_zone_idx = z_idx;
                    }
                    if (out_stack_idx != nullptr) {
                        *out_stack_idx = i;
                    }
                    return true;
                }
            }
        }
    }

    return false;
}

// Never hides the last visible window until its replacement is actually shown
static bool activate_stack_index(MonitorZones *mon, size_t zone_idx, size_t next_idx) {
    ZoneStack *z = &mon->zones[zone_idx];
    HWND current = z->windows[z->active_idx];
    HWND next    = z->windows[next_idx];
    if (!zones_snap_window(next, mon->handle, z->rect) || !IsWindowVisible(next)) {
        return false;
    }
    z->active_idx = next_idx;
    stack_show(next, SW_SHOWNOACTIVATE);
    stack_focus(next);
    if (current != next) {
        stack_hide(current);
    }
    zones_set_selected_zone(mon->handle, zone_idx);
    return true;
}

static void switch_workspace(MonitorZones *mon, size_t index, HWND focus);

// Goes to the workspace of a window that is on one that is not shown. Returns false if it is not.
static bool follow_away_window(HWND hwnd) {
    const AwayWindow *a = find_away(hwnd);
    if (a == nullptr) {
        a = find_away_owner(hwnd); // It opened a dialog
    }
    if (a == nullptr || !g_desktop_ready || a->slot >= g_monitor_count || !g_monitors[a->slot].connected ||
        !is_away_from(a, &g_monitors[a->slot])) {
        return false;
    }
    switch_workspace(&g_monitors[a->slot], a->workspace, hwnd);
    return true;
}

bool zones_activate_window(HWND hwnd) {
    if (follow_away_window(hwnd)) {
        return true;
    }
    HMONITOR hmon   = nullptr;
    size_t zone_idx = 0, stack_idx = 0;
    if (!zones_find_window(hwnd, &hmon, &zone_idx, &stack_idx)) {
        return false;
    }
    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr) {
        return false;
    }
    if (mon->zones[zone_idx].active_idx == stack_idx && !IsIconic(hwnd)) {
        zones_set_selected_zone(hmon, zone_idx); // Leaves a maximized window maximized
        return stack_focus(hwnd);
    }
    return activate_stack_index(mon, zone_idx, stack_idx);
}

// The last two tiled windows that had the focus
static HWND g_focused_window  = nullptr;
static HWND g_previous_window = nullptr;

static void note_focused_window(HWND hwnd) {
    if (hwnd != g_focused_window) {
        g_previous_window = g_focused_window;
        g_focused_window  = hwnd;
    }
}

bool zones_focus_last(void) {
    HWND fg   = GetForegroundWindow();
    HWND root = fg != nullptr ? GetAncestor(fg, GA_ROOT) : nullptr;
    if (!zones_find_window(root, nullptr, nullptr, nullptr)) {
        return zones_activate_window(g_focused_window); // From a floating window back to the tiled one
    }
    note_focused_window(root); // Its focus event may not have arrived yet
    if (!zones_activate_window(g_previous_window)) {
        return false;
    }
    note_focused_window(g_previous_window);
    return true;
}

bool zones_swap_direction(int dx, int dy) {
    HMONITOR hmon   = nullptr;
    size_t zone_idx = 0;
    HWND fg         = GetForegroundWindow();
    if (!zones_find_window(fg, &hmon, &zone_idx, nullptr) && !zones_get_selected_zone(&hmon, &zone_idx, nullptr)) {
        return false;
    }
    MonitorZones *from = zones_get_monitor(hmon);
    if (from == nullptr) {
        return false;
    }
    MonitorZones *to = from;
    size_t to_idx    = find_neighbor_zone(from, zone_idx, dx, dy, &to);
    if (to == from && to_idx == zone_idx) {
        return false;
    }

    prune_dead_windows(from, zone_idx, false);
    prune_dead_windows(to, to_idx, false);
    swap_zones(from, zone_idx, to, to_idx);
    return true;
}

bool zones_cycle_stack(HMONITOR hmon, size_t zone_idx, int delta) {
    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr || zone_idx >= mon->zone_count) {
        return false;
    }

    prune_dead_windows(mon, zone_idx, false);
    ZoneStack *z = &mon->zones[zone_idx];
    if (z->count <= 1) {
        if (z->count == 1) {
            stack_show(z->windows[0], SW_SHOW);
            stack_focus(z->windows[0]);
        }
        return false;
    }

    size_t next_idx = z->active_idx;
    for (size_t i = 1; i < z->count; i++) {
        next_idx = delta >= 0 ? (next_idx + 1) % z->count
                             : (next_idx == 0 ? z->count - 1 : next_idx - 1);
        if (window_on_active_desktop(z->windows[next_idx])) {
            return activate_stack_index(mon, zone_idx, next_idx);
        }
    }
    return false;
}

bool zones_cycle_active_stack(HWND active_hwnd, int delta) {
    HMONITOR hmon   = nullptr;
    size_t zone_idx = 0;

    if (active_hwnd != nullptr && zones_find_window(active_hwnd, &hmon, &zone_idx, nullptr)) {
        return zones_cycle_stack(hmon, zone_idx, delta);
    }

    if (zones_get_selected_zone(&hmon, &zone_idx, nullptr)) {
        return zones_cycle_stack(hmon, zone_idx, delta);
    }

    // Fallback: cycle the zone currently under the cursor
    POINT pt = {};
    if (GetCursorPos(&pt)) {
        hmon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        if (zones_hit_test(hmon, pt, &zone_idx)) {
            return zones_cycle_stack(hmon, zone_idx, delta);
        }
    }
    return false;
}

typedef struct {
    HMONITOR target_hmon;
    HWND     windows[256];
    size_t   count;
} ArrangeCollectCtx;

static BOOL CALLBACK enum_arrange_windows_proc(HWND hwnd, LPARAM lparam) {
    ArrangeCollectCtx *ctx = (ArrangeCollectCtx *)lparam;
    if (ctx == nullptr || ctx->count >= 256) {
        return FALSE;
    }

    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || find_away(hwnd) != nullptr) {
        return TRUE;
    }
    if (!zones_is_manageable_window(hwnd)) {
        return TRUE;
    }
    if (zones_find_window(hwnd, nullptr, nullptr, nullptr)) {
        return TRUE;
    }

    HMONITOR wmon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (ctx->target_hmon != nullptr && wmon != ctx->target_hmon) {
        return TRUE;
    }

    ctx->windows[ctx->count++] = hwnd;
    return TRUE;
}

static MonitorZones *get_monitor_by_index_1based(int monitor_1based) {
    if (monitor_1based <= 0) {
        return nullptr;
    }
    int count = 0;
    for (size_t i = 0; i < g_monitor_count; i++) {
        if (!g_monitors[i].connected) {
            continue;
        }
        count++;
        if (count == monitor_1based) {
            return &g_monitors[i];
        }
    }
    return nullptr;
}

// Rules about the title bar and rules about the place are looked up separately, so an app can have both.
// A rule only about the title bar must not tile a window that would otherwise be left alone.
static bool rule_is_about(const ConfigRule *r, bool title_bar) {
    return title_bar ? r->has_hide_title_bar
                     : !r->has_hide_title_bar || r->has_float || r->zone > 0 || r->monitor > 0 || r->layout[0] != '\0';
}

static const ConfigRule *find_matching_rule(HWND hwnd, const WMStackConfig *cfg, bool for_title_bar) {
    if (hwnd == nullptr || cfg == nullptr || cfg->rule_count == 0) {
        return nullptr;
    }

    wchar_t proc_name[MAX_PATH] = {};
    bool have_proc              = false;
    bool queried_proc           = false;

    wchar_t class_name[128] = {};
    bool have_class         = false;
    bool queried_class      = false;

    wchar_t title[256] = {};
    bool have_title    = false;
    bool queried_title = false;

    for (size_t i = 0; i < cfg->rule_count; i++) {
        const ConfigRule *r = &cfg->rules[i];
        if (!rule_is_about(r, for_title_bar)) {
            continue;
        }

        if (r->process[0] != L'\0') {
            if (!queried_proc) {
                have_proc    = zones_get_process_name(hwnd, proc_name, MAX_PATH);
                queried_proc = true;
            }
            if (!have_proc || _wcsicmp(proc_name, r->process) != 0) {
                continue;
            }
        }

        if (r->window_class[0] != L'\0') {
            if (!queried_class) {
                have_class    = (GetClassNameW(hwnd, class_name, 128) > 0);
                queried_class = true;
            }
            if (!have_class || _wcsicmp(class_name, r->window_class) != 0) {
                continue;
            }
        }

        if (r->title[0] != L'\0') {
            if (!queried_title) {
                have_title    = (GetWindowTextW(hwnd, title, 256) > 0);
                queried_title = true;
            }
            if (!have_title || !wcs_icontains(title, r->title)) {
                continue;
            }
        }

        return r;
    }

    return nullptr;
}

void zones_arrange_existing_windows(HMONITOR target_hmon) {
    if (!config_get()->auto_arrange) {
        settle_tiles();
        return;
    }

    HWND orig_fg = GetForegroundWindow();

    ArrangeCollectCtx ctx = { .target_hmon = target_hmon };
    EnumWindows(enum_arrange_windows_proc, (LPARAM)&ctx);

    g_hide_held = true;
    for (size_t i = 0; i < ctx.count; i++) {
        HWND hwnd = ctx.windows[i];
        if (hwnd == nullptr || !IsWindow(hwnd)) {
            continue;
        }

        HMONITOR hmon     = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MonitorZones *mon = zones_get_monitor(hmon);
        if (mon == nullptr || mon->zone_count == 0) {
            continue;
        }

        WindowState *st        = remember_original_rect(hwnd);
        const ConfigRule *rule = find_matching_rule(hwnd, config_get(), false);
        if (rule != nullptr && rule->has_float && rule->float_window) {
            if (st != nullptr) {
                st->is_floating = true;
            }
            continue;
        }
        if (rule != nullptr && rule->monitor > 0) {
            MonitorZones *rule_mon = get_monitor_by_index_1based(rule->monitor);
            if (rule_mon != nullptr && rule_mon->zone_count > 0) {
                mon = rule_mon;
            }
        }

        if (zones_layout_is_dynamic(mon->layout)) {
            join_tiles(mon, hwnd);
            if (st != nullptr) {
                st->detached = false;
            }
            continue;
        }

        // Pick the least-populated zone so empty zones fill first (top-to-bottom Z-order).
        // A rule's `layout` is not applied here: it would undo the layout being arranged.
        size_t best_zone = find_least_populated_zone(mon);
        if (rule != nullptr && rule->zone > 0) {
            best_zone = (size_t)(rule->zone - 1);
            if (best_zone >= mon->zone_count) {
                best_zone = mon->zone_count - 1;
            }
        }

        ZoneStack *z = &mon->zones[best_zone];
        if (z->count >= MAX_STACK) {
            continue;
        }

        bool was_empty = (z->count == 0);
        z->windows[z->count++] = hwnd;
        if (st != nullptr) {
            st->detached = false;
        }
        if (was_empty) {
            z->active_idx = 0;
            zones_snap_window(hwnd, mon->handle, z->rect);
            stack_show(hwnd, SW_SHOWNOACTIVATE);
        } else {
            // Higher Z-order window is already active in this zone; stack behind it
            stack_hide(hwnd);
        }
    }
    settle_tiles();
    release_held_hides();

    if (orig_fg != nullptr && IsWindow(orig_fg) && IsWindowVisible(orig_fg)) {
        stack_focus(orig_fg);
        HMONITOR fg_mon = nullptr;
        size_t fg_zone  = 0;
        if (zones_find_window(orig_fg, &fg_mon, &fg_zone, nullptr)) {
            zones_set_selected_zone(fg_mon, fg_zone);
        }
    }
}

// Fits the stacks of a monitor to a layout and places their windows
static LayoutId apply_layout(MonitorZones *mon, LayoutId next_layout, bool keep_expanded) {
    if (g_layout_count == 0) {
        init_builtin_layouts(UNIWINDOW_PADDING_PX);
    }
    if (next_layout < 0 || (size_t)next_layout >= g_layout_count) {
        next_layout = LAYOUT_SPLIT_50_50;
    }

    g_hide_held = true;
    size_t old_zone_count = mon->zone_count;
    if (zones_layout_is_dynamic(next_layout)) {
        if (mon->layout != next_layout || old_zone_count == 0) {
            bool selected_here = g_has_selection && g_selected_hmon == mon->handle;
            HWND selected      = selected_here ? zones_get_selected_window() : nullptr;
            gather_tiles(mon, next_layout);
            size_t zone_idx = 0;
            find_stack(mon, 1, selected, nullptr, &zone_idx);
            g_selected_zone_idx = selected_here ? zone_idx : g_selected_zone_idx;
        }
        fit_tiles(mon);
        old_zone_count = mon->zone_count;
    } else {
        apply_layout_geometry(mon, next_layout);
    }
    size_t new_zone_count = mon->zone_count;

    // If the new layout has fewer zones (e.g. switching to Uniwindow), merge overflow
    // stacks into the last valid zone while keeping the foreground window active on top.
    if (old_zone_count > new_zone_count && new_zone_count > 0) {
        HWND fg_hwnd    = GetForegroundWindow();
        ZoneStack *dest = &mon->zones[new_zone_count - 1];
        prune_dead_windows(mon, new_zone_count - 1, false);

        for (size_t src_idx = new_zone_count; src_idx < old_zone_count; src_idx++) {
            ZoneStack *src = &mon->zones[src_idx];
            for (size_t i = 0; i < src->count; i++) {
                HWND w = src->windows[i];
                if (w == nullptr || !IsWindow(w)) {
                    continue;
                }

                if (dest->count < MAX_STACK) {
                    bool dest_was_empty = (dest->count == 0);
                    size_t new_idx      = dest->count++;
                    dest->windows[new_idx] = w;
                    if (dest_was_empty || w == fg_hwnd) {
                        dest->active_idx = new_idx;
                    } else {
                        stack_hide(w);
                    }
                } else {
                    // Never strand overflow windows hidden
                    stack_show(w, SW_SHOW);
                }
            }
            src->count      = 0;
            src->active_idx = 0;
        }
    } else if (new_zone_count > old_zone_count) {
        // Unpack non-active stacked windows into newly created empty zones
        for (size_t dst_idx = old_zone_count; dst_idx < new_zone_count; dst_idx++) {
            ZoneStack *dest = &mon->zones[dst_idx];
            if (dest->count > 0) {
                continue;
            }

            size_t donor_idx = 0;
            size_t max_count = 1;
            for (size_t s = 0; s < dst_idx; s++) {
                prune_dead_windows(mon, s, false);
                if (mon->zones[s].count > max_count) {
                    max_count = mon->zones[s].count;
                    donor_idx = s;
                }
            }

            if (max_count <= 1) {
                break;
            }

            ZoneStack *donor = &mon->zones[donor_idx];
            size_t take_idx  = (donor->active_idx == donor->count - 1) ? 0 : (donor->count - 1);
            HWND moved       = donor->windows[take_idx];
            for (size_t j = take_idx; j + 1 < donor->count; j++) {
                donor->windows[j] = donor->windows[j + 1];
            }
            donor->count--;
            if (take_idx < donor->active_idx && donor->active_idx > 0) {
                donor->active_idx--;
            }

            dest->windows[0] = moved;
            dest->count      = 1;
            dest->active_idx = 0;
        }
    }

    // Re-snap active windows in each zone of this monitor to the new layout geometry
    for (size_t z_idx = 0; z_idx < new_zone_count; z_idx++) {
        prune_dead_windows(mon, z_idx, false);
        ZoneStack *z = &mon->zones[z_idx];
        if (z->count == 0) {
            continue;
        }

        for (size_t i = 0; i < z->count; i++) {
            if (i != z->active_idx) {
                stack_hide(z->windows[i]);
            }
        }

        z->misplaced = false;
        resnap_active(mon, z_idx, keep_expanded);
    }
    release_held_hides();
    mon->needs_relayout = false;
    return next_layout;
}

static LayoutId zones_set_layout_ex(HMONITOR hmon, LayoutId next_layout, bool save_state) {
    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr) {
        return g_default_layout;
    }
    next_layout = apply_layout(mon, next_layout, !save_state);

    // Also arrange any newly opened untracked windows on this monitor
    zones_arrange_existing_windows(mon->handle);

    if (save_state && config_get()->remember_layouts) {
        record_saved_layout(mon, next_layout);
    }

    return next_layout;
}

LayoutId zones_set_layout(HMONITOR hmon, LayoutId next_layout) {
    return zones_set_layout_ex(hmon, next_layout, true);
}

LayoutId zones_cycle_layout(HMONITOR hmon) {
    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr) {
        return g_default_layout;
    }

    size_t count = zones_get_layout_count();
    LayoutId next_layout = (LayoutId)(((size_t)mon->layout + 1) % count);
    return zones_set_layout(hmon, next_layout);
}

bool zones_on_window_shown(HWND hwnd) {
    if (!g_desktop_ready || hwnd == nullptr || !IsWindow(hwnd) || !IsWindowVisible(hwnd)) {
        return false;
    }

    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (root != nullptr) {
        hwnd = root;
    }

    AwayWindow *away = find_away(hwnd);
    if (away != nullptr) { // Its app shows it. If it also gets the focus, WMStack goes to its workspace.
        HWND fg = GetForegroundWindow();
        if (fg == nullptr || GetAncestor(fg, GA_ROOT) != hwnd || !follow_away_window(hwnd)) {
            away->hide_next = true;
            hide_away_windows();
        }
        return false;
    }
    if (zones_find_window(hwnd, nullptr, nullptr, nullptr)) {
        return false;
    }
    if (was_just_parked(hwnd) || !zones_is_manageable_window(hwnd)) {
        return false;
    }

    // A window that was minimized or closed to the tray goes back to the zone it left
    WindowState *returning = find_window_state(hwnd);
    if (returning != nullptr && returning->detached) {
        returning->detached = false;
        MonitorZones *last = remembered_monitor(returning);
        if (last != nullptr) {
            return tile_returning_window(last, hwnd);
        }
    }

    // A window that its app opened again after a sign-out or restart goes back to where the one before was
    bool stacked = false;
    if (reopen_from_session(hwnd, &stacked)) {
        return stacked;
    }

    const WMStackConfig *cfg = config_get();
    const ConfigRule *rule   = find_matching_rule(hwnd, cfg, false);
    if (rule == nullptr && !cfg->auto_tile_new) {
        return false;
    }

    if (rule != nullptr && rule->has_float && rule->float_window) {
        WindowState *st = remember_original_rect(hwnd);
        if (st != nullptr) {
            st->is_floating   = true;
            st->is_fullscreen = false;
        }
        return false;
    }

    MonitorZones *mon = nullptr;
    if (rule != nullptr && rule->monitor > 0) {
        mon = get_monitor_by_index_1based(rule->monitor);
    }
    if (mon == nullptr) {
        HMONITOR hmon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        mon           = zones_get_monitor(hmon);
    }
    if (mon == nullptr || mon->zone_count == 0) {
        return false;
    }

    if (rule != nullptr && rule->layout[0] != '\0') {
        LayoutId target_layout = mon->layout;
        if (try_resolve_layout_by_name(rule->layout, &target_layout) &&
            target_layout != mon->layout) {
            zones_set_layout(mon->handle, target_layout);
        }
    }

    if (rule == nullptr || rule->zone <= 0 || zones_layout_is_dynamic(mon->layout)) {
        return tile_new_window(mon, hwnd);
    }
    size_t target_zone = (size_t)(rule->zone - 1);
    if (target_zone >= mon->zone_count) {
        target_zone = mon->zone_count - 1;
    }
    return zones_add_window(mon->handle, target_zone, hwnd);
}

static ZoneStack *find_stack(MonitorZones *monitors, size_t count, HWND hwnd, size_t *out_mon, size_t *out_zone) {
    for (size_t m = 0; m < count; m++) {
        for (size_t z_idx = 0; z_idx < MAX_ZONES_PER_LAYOUT; z_idx++) {
            ZoneStack *z = &monitors[m].zones[z_idx];
            for (size_t i = 0; i < z->count; i++) {
                if (z->windows[i] == hwnd) {
                    if (out_mon != nullptr) *out_mon = m;
                    if (out_zone != nullptr) *out_zone = z_idx;
                    return z;
                }
            }
        }
    }
    return nullptr;
}

bool zones_tracks_window(HWND hwnd) {
    if (find_stack(g_monitors, g_monitor_count, hwnd, nullptr, nullptr) != nullptr) {
        return true;
    }
    for (DesktopState *state = g_desktops; state != nullptr; state = state->next) {
        if (state != g_active_desktop &&
            find_stack(state->monitors, state->monitor_count, hwnd, nullptr, nullptr) != nullptr) {
            return true;
        }
    }
    const AwayWindow *away = find_away(hwnd);
    return away != nullptr && away->zone != NO_ZONE;
}

// Take a window that is no longer on screen out of its stack and reveal the next one
static void detach_window(HWND hwnd, size_t mon_idx, size_t zone_idx) {
    WindowState *st = get_or_create_window_state(hwnd);
    if (st != nullptr) {
        remember_place(st, &g_monitors[mon_idx], zone_idx);
        st->detached = true;
    }
    remove_window_from_all_zones_ex(hwnd, false);
    settle_tiles();
}

bool zones_on_window_hidden(HWND hwnd) {
    if (!IsWindow(hwnd) || IsWindowVisible(hwnd)) {
        return false; // Destroyed, or already shown again
    }

    // WMStack only ever hides inactive stack members, so a hidden active window was hidden by its app.
    // With stacked_windows = "behind" it hides nothing.
    size_t mon_idx = 0, zone_idx = 0;
    ZoneStack *z = find_stack(g_monitors, g_monitor_count, hwnd, &mon_idx, &zone_idx);
    if (z != nullptr) {
        if (!g_desktop_ready || (z->windows[z->active_idx] != hwnd &&
                                 (!config_get()->stack_behind || hidden_is_tracked(hwnd)))) {
            return false;
        }
        detach_window(hwnd, mon_idx, zone_idx);
        hidden_untrack(hwnd);
        return true;
    }

    for (DesktopState *state = g_desktops; state != nullptr; state = state->next) {
        if (state == g_active_desktop) {
            continue;
        }
        z = find_stack(state->monitors, state->monitor_count, hwnd, nullptr, nullptr);
        if (z == nullptr || z->windows[z->active_idx] != hwnd) {
            continue;
        }
        // The next window is revealed when that desktop becomes current
        for (size_t i = z->active_idx; i + 1 < z->count; i++) {
            z->windows[i] = z->windows[i + 1];
        }
        z->count--;
        if (z->active_idx >= z->count) {
            z->active_idx = z->count > 0 ? z->count - 1 : 0;
        }
        hidden_untrack(hwnd);
        return true;
    }
    return false;
}

bool zones_process_minimized(void) {
    if (!g_desktop_ready) {
        return false;
    }
    HWND   found = nullptr;
    size_t total = 0, mon_idx = 0, zone_idx = 0;
    for (size_t m = 0; m < g_monitor_count; m++) {
        for (size_t z_idx = 0; g_monitors[m].connected && z_idx < g_monitors[m].zone_count; z_idx++) {
            const ZoneStack *z = &g_monitors[m].zones[z_idx];
            HWND active        = z->count > 0 ? z->windows[z->active_idx] : nullptr;
            if (active == nullptr || !IsIconic(active) || !IsWindowVisible(active)) {
                continue;
            }
            WindowState *st = get_or_create_window_state(active);
            if (st == nullptr || st->minimized_in_zone) {
                continue;
            }
            st->minimized_in_zone = true;
            found    = active;
            mon_idx  = m;
            zone_idx = z_idx;
            total++;
        }
    }

    // Several at once is Show Desktop / Minimize All: revealing hidden windows would defeat it
    if (total != 1) {
        return false;
    }
    find_window_state(found)->minimized_in_zone = false;
    detach_window(found, mon_idx, zone_idx);
    return true;
}

bool zones_on_window_restored(HWND hwnd) {
    WindowState *st = find_window_state(hwnd);
    if (st != nullptr) {
        st->minimized_in_zone = false;
    }
    return zones_on_window_shown(hwnd);
}

void zones_on_window_destroyed(HWND hwnd) {
    if (hwnd == g_previous_window) {
        g_previous_window = nullptr;
    }
    if (hwnd == g_focused_window) {
        g_focused_window = nullptr;
    }
    unpark_window(hwnd);
    forget_away(hwnd);
    remove_window_from_all_zones_ex(hwnd, true);
    reconcile_desktop_windows(hwnd);
    hidden_untrack(hwnd);
    remove_window_state(hwnd);
    settle_tiles();
}

constexpr ULONGLONG AWAY_SETTLE_MS = 500;
static ULONGLONG    g_away_tick    = 0; // When WMStack last hid the windows of a workspace

void zones_on_window_foreground(HWND hwnd) {
    zones_on_window_desktop_changed(hwnd);
    if (hwnd == nullptr || !IsWindow(hwnd)) {
        return;
    }
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (root != GetShellWindow()) {
        g_empty_hmon = nullptr;
    }
    if (!window_on_active_desktop(hwnd)) {
        if (root != nullptr && find_away_owner(root) != nullptr) {
            follow_away_window(root); // Windows may not know the desktop of a dialog, but that of its owner
        }
        return;
    }

    if (root != nullptr) {
        hwnd = root;
    }

    // An app brought its window to the front, for example the browser for a link. Right after switching,
    // a hidden window can only be the one that had the focus before.
    if ((IsWindowVisible(hwnd) || GetTickCount64() - g_away_tick > AWAY_SETTLE_MS) && follow_away_window(hwnd)) {
        return;
    }

    for (size_t m_idx = 0; m_idx < g_monitor_count; m_idx++) {
        MonitorZones *mon = &g_monitors[m_idx];
        if (!mon->connected) {
            continue;
        }

        for (size_t z_idx = 0; z_idx < mon->zone_count; z_idx++) {
            prune_dead_windows(mon, z_idx, false);
            ZoneStack *z = &mon->zones[z_idx];

            for (size_t i = 0; i < z->count; i++) {
                if (z->windows[i] == hwnd) {
                    note_focused_window(hwnd);
                    if (z->active_idx != i) {
                        HWND prev = z->windows[z->active_idx];
                        z->active_idx = i; // First: a hidden active window means its app hid it
                        if (prev != nullptr && prev != hwnd && IsWindow(prev)) {
                            stack_hide(prev);
                        }
                    }
                    if (!IsWindowVisible(hwnd)) {
                        stack_show(hwnd, SW_SHOW);
                    }
                    zones_set_selected_zone(mon->handle, z_idx);
                    return;
                }
            }
        }
    }
}

static void restore_monitor_windows(MonitorZones *monitors, size_t count) {
    size_t mon_limit = count <= MAX_MONITORS ? count : MAX_MONITORS;
    for (size_t m_idx = 0; m_idx < mon_limit; m_idx++) {
        MonitorZones *mon = &monitors[m_idx];
        for (size_t z_idx = 0; z_idx < MAX_ZONES_PER_LAYOUT; z_idx++) {
            ZoneStack *z = &mon->zones[z_idx];
            size_t w_limit = (z->count <= MAX_STACK) ? z->count : MAX_STACK;
            for (size_t i = 0; i < w_limit; i++) {
                HWND h = z->windows[i];
                if (h != nullptr && IsWindow(h)) {
                    show_without_waiting(h, SW_SHOWNOACTIVATE);
                }
            }
        }
    }
}

void restore_all_windows(void) {
    restore_monitor_windows(g_monitors, g_monitor_count);
    for (DesktopState *state = g_desktops; state != nullptr; state = state->next) {
        if (state != g_active_desktop) {
            restore_monitor_windows(state->monitors, state->monitor_count);
        }
    }

    // Also show anything hidden that is no longer in a stack, then clear the journal once
    for (size_t i = 0; i < g_hidden_count; i++) {
        HWND h = (HWND)(uintptr_t)g_hidden[i].hwnd;
        if (IsWindow(h) && !IsWindowVisible(h)) {
            show_without_waiting(h, SW_SHOWNOACTIVATE);
        }
    }
    g_hidden_count     = 0;
    g_hide_queue_count = 0;
    g_away_count       = 0; // They are on the current workspace now
    journal_save();
    restore_title_bars();
}

static void record_saved_override(const MonitorZones *mon, LayoutId layout, bool clear) {
    if (mon == nullptr || (size_t)layout >= g_layout_count) {
        return;
    }
    state_load_layouts();

    const wchar_t *key = (mon->monitor_id[0] != L'\0') ? mon->monitor_id : mon->device_name;
    if (key[0] == L'\0') {
        return;
    }

    const wchar_t *wname = zones_layout_name(layout);
    char utf8_name[64]   = {};
    WideCharToMultiByte(CP_UTF8, 0, wname, -1, utf8_name, sizeof(utf8_name), nullptr, nullptr);
    utf8_name[sizeof(utf8_name) - 1] = '\0';

    for (size_t i = 0; i < g_saved_override_count; i++) {
        if (_wcsicmp(g_saved_overrides[i].monitor_id, key) == 0 &&
            _stricmp(g_saved_overrides[i].layout_name, utf8_name) == 0) {
            if (clear) {
                for (size_t j = i; j + 1 < g_saved_override_count; j++) {
                    g_saved_overrides[j] = g_saved_overrides[j + 1];
                }
                g_saved_override_count--;
                state_save_layouts();
            } else {
                g_saved_overrides[i].zone_count = g_layouts[layout].zone_count;
                for (size_t z = 0; z < g_layouts[layout].zone_count; z++) {
                    g_saved_overrides[i].zones[z] = mon->layout_overrides[layout][z];
                }
                state_save_layouts();
            }
            return;
        }
    }

    if (!clear && g_saved_override_count < MAX_SAVED_ZONE_OVERRIDES) {
        SavedZoneOverride *entry = &g_saved_overrides[g_saved_override_count++];
        wcsncpy(entry->monitor_id, key, 255);
        entry->monitor_id[255] = L'\0';
        snprintf(entry->layout_name, sizeof(entry->layout_name), "%s", utf8_name);
        entry->zone_count = g_layouts[layout].zone_count;
        for (size_t z = 0; z < entry->zone_count; z++) {
            entry->zones[z] = mon->layout_overrides[layout][z];
        }
        state_save_layouts();
    }
}

static void remember_zone_sizes(MonitorZones *mon) {
    if (mon->layout == LAYOUT_BSP) {
        return; // Its zones only last as long as their windows
    }
    if (mon->layout == LAYOUT_MASTER_STACK) { // The other zones depend on the number of windows
        tiles_main_stack(mon->layout_overrides[mon->layout], g_layouts[mon->layout].zone_count, mon->zones[0].rect.w);
    }
    mon->has_overrides[mon->layout] = true;
    for (size_t i = 0; mon->layout != LAYOUT_MASTER_STACK && i < mon->zone_count; i++) {
        mon->layout_overrides[mon->layout][i] = mon->zones[i].rect;
    }
    if (config_get()->remember_layouts) {
        record_saved_override(mon, mon->layout, false);
    }
}

bool zones_move_split(Zone *zones, size_t count, bool horizontal, double line, double delta, bool *changed) {
    return tiles_move_line(zones, nullptr, count, horizontal, line, delta, changed);
}

static bool move_monitor_split(MonitorZones *mon, bool horizontal, double line, double delta, bool *changed) {
    Zone     rects[MAX_ZONES_PER_LAYOUT] = {};
    TileSize mins[MAX_ZONES_PER_LAYOUT]  = {};
    bool     dynamic = zones_layout_is_dynamic(mon->layout);
    for (size_t i = 0; i < mon->zone_count; i++) {
        rects[i] = mon->zones[i].rect;
    }
    if (dynamic) {
        read_tiles(mon, nullptr, rects, mins);
    }
    if (!tiles_move_line(rects, dynamic ? mins : nullptr, mon->zone_count, horizontal, line, delta, changed)) {
        return false;
    }
    for (size_t i = 0; i < mon->zone_count; i++) {
        mon->zones[i].rect = rects[i];
    }
    return true;
}

// The zone being resized with the mouse. Frame sizes are measured once, at the start: while windows
// are being resized in quick succession, DWM and the window can briefly disagree.
static struct {
    HWND     hwnd;
    HMONITOR hmon;
    size_t   zone_idx;
    bool     changed[MAX_ZONES_PER_LAYOUT];
    RECT     insets[MAX_ZONES_PER_LAYOUT];
} g_edge_drag = {};

void zones_begin_edge_drag(HWND hwnd) {
    g_edge_drag = (typeof(g_edge_drag)){};
    if (!zones_find_window(hwnd, &g_edge_drag.hmon, &g_edge_drag.zone_idx, nullptr)) {
        return;
    }
    g_edge_drag.hwnd  = hwnd;
    MonitorZones *mon = zones_get_monitor(g_edge_drag.hmon);
    for (size_t i = 0; mon != nullptr && i < mon->zone_count; i++) {
        const ZoneStack *z = &mon->zones[i];
        if (z->count > 0) {
            g_edge_drag.insets[i] = measure_insets(z->windows[z->active_idx]);
        }
    }
}

static MonitorZones *edge_drag_monitor(HWND hwnd) {
    HMONITOR hmon   = nullptr;
    size_t zone_idx = 0;
    if (hwnd == nullptr || hwnd != g_edge_drag.hwnd || !zones_find_window(hwnd, &hmon, &zone_idx, nullptr) ||
        hmon != g_edge_drag.hmon || zone_idx != g_edge_drag.zone_idx) {
        return nullptr;
    }
    return zones_get_monitor(hmon);
}

static void place_neighbor(MonitorZones *mon, size_t zone_idx, UINT extra_flags) {
    const ZoneStack *z = &mon->zones[zone_idx];
    HWND hwnd = z->count > 0 ? z->windows[z->active_idx] : nullptr;
    if (hwnd == nullptr || !window_on_active_desktop(hwnd) || IsIconic(hwnd) ||
        zones_window_overrides_zone(hwnd, mon, zone_idx)) {
        return;
    }
    motion_cancel(hwnd);
    RECT rc     = zones_compute_pixel_rect(mon->work_area, z->rect);
    RECT insets = g_edge_drag.insets[zone_idx];
    SetWindowPos(hwnd, nullptr, rc.left - insets.left, rc.top - insets.top,
                 rc.right - rc.left + insets.left + insets.right, rc.bottom - rc.top + insets.top + insets.bottom,
                 SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | extra_flags);
}

bool zones_drag_edges(HWND hwnd, unsigned edges, RECT frame) {
    MonitorZones *mon = edge_drag_monitor(hwnd);
    if (mon == nullptr) {
        return false;
    }
    bool changed[MAX_ZONES_PER_LAYOUT] = {};
    bool any = false;
    for (int e = 0; e < 4; e++) {
        unsigned edge = 1u << e;
        if ((edges & edge) == 0) {
            continue;
        }
        Zone zone       = mon->zones[g_edge_drag.zone_idx].rect;
        RECT area       = padded_area(mon->work_area, zone);
        RECT now        = zones_compute_pixel_rect(mon->work_area, zone);
        bool horizontal = edge == EDGE_LEFT || edge == EDGE_RIGHT;
        double span     = horizontal ? area.right - area.left : area.bottom - area.top;
        double line = 0.0;
        LONG moved  = 0; // In pixels, so gaps and padding cancel out
        switch (edge) {
            case EDGE_LEFT:   line = zone.x;          moved = frame.left - now.left;     break;
            case EDGE_RIGHT:  line = zone.x + zone.w; moved = frame.right - now.right;   break;
            case EDGE_TOP:    line = zone.y;          moved = frame.top - now.top;       break;
            default:          line = zone.y + zone.h; moved = frame.bottom - now.bottom; break;
        }
        if (moved != 0 && span > 0.0) {
            any |= move_monitor_split(mon, horizontal, line, (double)moved / span, changed);
        }
    }
    for (size_t i = 0; i < mon->zone_count; i++) {
        g_edge_drag.changed[i] |= changed[i];
        if (changed[i] && i != g_edge_drag.zone_idx) {
            place_neighbor(mon, i, SWP_ASYNCWINDOWPOS); // A slow app must not hold up the drag
        }
    }
    return any;
}

void zones_finish_edge_drag(HWND hwnd) {
    MonitorZones *mon = edge_drag_monitor(hwnd);
    HMONITOR hmon     = nullptr;
    size_t zone_idx   = 0;
    if (mon == nullptr && hwnd == g_edge_drag.hwnd && zones_find_window(hwnd, &hmon, &zone_idx, nullptr)) {
        resnap_active(zones_get_monitor(hmon), zone_idx, true); // Its zone got another number meanwhile
    }
    if (mon != nullptr) {
        bool any = false;
        for (size_t i = 0; i < mon->zone_count; i++) {
            any |= g_edge_drag.changed[i];
            if (g_edge_drag.changed[i] && i != g_edge_drag.zone_idx) {
                place_neighbor(mon, i, 0);
                tuck_all_behind(&mon->zones[i]);
            }
        }
        resnap_active(mon, g_edge_drag.zone_idx, true); // Also when an outer edge was pulled in
        if (any) {
            remember_zone_sizes(mon);
        }
    }
    g_edge_drag = (typeof(g_edge_drag)){};
    settle_tiles();
}

bool zones_resize_zone(HMONITOR hmon, int dx, int dy, bool grow) {
    if (!g_desktop_ready) {
        return false;
    }
    if ((dx == 0 && dy == 0) || (dx != 0 && dy != 0)) {
        return false;
    }

    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr || mon->zone_count <= 1) {
        return false;
    }

    size_t zone_idx = 0;
    if (g_has_selection && g_selected_hmon == mon->handle && g_selected_zone_idx < mon->zone_count) {
        zone_idx = g_selected_zone_idx;
    } else {
        HMONITOR fg_mon = nullptr;
        size_t fg_zone  = 0;
        if (zones_find_window(GetForegroundWindow(), &fg_mon, &fg_zone, nullptr) &&
            fg_mon == mon->handle && fg_zone < mon->zone_count) {
            zone_idx = fg_zone;
        }
    }

    double step = config_get()->resize_step;
    if (step < 0.01 || step > 0.25) {
        step = 0.05;
    }

    bool   horizontal = (dx != 0);
    double sign       = grow ? 1.0 : -1.0;
    double delta      = (horizontal ? (double)dx : (double)dy) * step * sign;
    Zone   sel        = mon->zones[zone_idx].rect;
    double line       = horizontal ? (dx > 0 ? sel.x + sel.w : sel.x)
                                   : (dy > 0 ? sel.y + sel.h : sel.y);

    bool changed[MAX_ZONES_PER_LAYOUT] = {};
    if (!move_monitor_split(mon, horizontal, line, delta, changed)) {
        return false;
    }
    for (size_t i = 0; i < mon->zone_count; i++) {
        if (changed[i]) {
            prune_dead_windows(mon, i, false);
            resnap_active(mon, i, false);
        }
    }
    remember_zone_sizes(mon);
    return true;
}

void zones_reset_layout(HMONITOR hmon) {
    if (!g_desktop_ready) {
        return;
    }
    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr) {
        return;
    }
    mon->has_overrides[mon->layout] = false;
    if (zones_layout_is_dynamic(mon->layout)) {
        Zone     rects[MAX_ZONES_PER_LAYOUT] = {};
        TileSize mins[MAX_ZONES_PER_LAYOUT]  = {};
        read_tiles(mon, nullptr, rects, mins);
        if (mon->layout == LAYOUT_MASTER_STACK) {
            tiles_main_stack(rects, mon->zone_count, main_share(mon));
        }
        tiles_fit(rects, mins, mon->zone_count, tiles_aspect(mon), mon->layout == LAYOUT_BSP);
        write_tiles(mon, rects);
    } else {
        apply_layout_geometry(mon, mon->layout);
    }

    for (size_t i = 0; i < mon->zone_count; i++) {
        prune_dead_windows(mon, i, false);
        resnap_active(mon, i, false);
    }

    if (config_get()->remember_layouts) {
        record_saved_override(mon, mon->layout, true);
    }
}

bool zones_set_layout_by_name(HMONITOR hmon, const char *name) {
    if (name == nullptr || name[0] == '\0') {
        return false;
    }
    if (g_layout_count == 0) {
        init_builtin_layouts(UNIWINDOW_PADDING_PX);
    }
    LayoutId lid = LAYOUT_SPLIT_50_50;
    if (!try_resolve_layout_by_name(name, &lid)) {
        return false;
    }
    zones_set_layout(hmon, lid);
    return true;
}

// ---------------------------------------------------------------------------
// Commands for single windows
// ---------------------------------------------------------------------------

static const char *const REFUSED = "Windows refused; the app may be running as administrator";
static const char *const ON_OTHER_WORKSPACE = "the window is on another workspace";

// Also takes dialogs and excluded windows, but never the desktop: closing that shuts down the PC
static const char *find_command_target(HWND *hwnd) {
    HWND    root            = *hwnd != nullptr ? GetAncestor(*hwnd, GA_ROOT) : nullptr;
    wchar_t class_name[128] = {};
    if (!is_app_window(root, class_name)) {
        return "no such app window";
    }
    // Windows may not know the desktop of a dialog, but it knows that of its owner
    if (!window_on_active_desktop(root) && !window_on_active_desktop(GetAncestor(root, GA_ROOTOWNER))) {
        return "the window is on another virtual desktop";
    }
    *hwnd = root;
    return nullptr;
}

// As from the title bar, so that the app can answer in its own way, such as closing to the tray
static const char *post_system_command(HWND hwnd, WPARAM command) {
    return PostMessageW(hwnd, WM_SYSCOMMAND, command, 0) ? nullptr : REFUSED;
}

const char *zones_close_window(HWND hwnd) {
    const char *error = find_command_target(&hwnd);
    if (error != nullptr) {
        return error;
    }
    if (!IsWindowEnabled(hwnd)) {
        SetForegroundWindow(GetLastActivePopup(hwnd));
        return "a dialog of the window is still open";
    }
    return post_system_command(hwnd, SC_CLOSE);
}

const char *zones_minimize_window(HWND hwnd) {
    const char *error = find_command_target(&hwnd);
    if (error != nullptr) {
        return error;
    }
    if (find_away(hwnd) != nullptr) {
        return ON_OTHER_WORKSPACE;
    }
    if (IsIconic(hwnd)) {
        return nullptr;
    }
    if ((GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_MINIMIZEBOX) == 0) {
        return "the window cannot be minimized";
    }
    motion_cancel(hwnd);
    size_t mon_idx = 0, zone_idx = 0;
    const ZoneStack *z = find_stack(g_monitors, g_monitor_count, hwnd, &mon_idx, &zone_idx);
    if (z != nullptr && z->windows[z->active_idx] != hwnd) {
        // Only the active window of a stack leaves it on its own once it is minimized
        bool hidden = !IsWindowVisible(hwnd);
        detach_window(hwnd, mon_idx, zone_idx);
        if (hidden) {
            stack_show(hwnd, SW_SHOWMINNOACTIVE); // Back on the taskbar
            return nullptr;
        }
    }
    return post_system_command(hwnd, SC_MINIMIZE);
}

const char *zones_toggle_maximize(HWND hwnd) {
    const char *error = find_command_target(&hwnd);
    if (error != nullptr) {
        return error;
    }
    if (find_away(hwnd) != nullptr) {
        return ON_OTHER_WORKSPACE;
    }
    if (IsIconic(hwnd)) {
        return "the window is minimized";
    }
    HMONITOR hmon   = nullptr;
    size_t zone_idx = 0;
    bool tiled      = zones_find_window(hwnd, &hmon, &zone_idx, nullptr);
    motion_cancel(hwnd);
    if (IsZoomed(hwnd)) {
        MonitorZones *mon = tiled ? zones_get_monitor(hmon) : nullptr;
        if (mon == nullptr) {
            return post_system_command(hwnd, SC_RESTORE);
        }
        return zones_snap_window(hwnd, mon->handle, mon->zones[zone_idx].rect) ? nullptr : REFUSED;
    }
    if ((GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_MAXIMIZEBOX) == 0) {
        return "the window cannot be maximized";
    }
    if (tiled) {
        zones_activate_window(hwnd); // It may be hidden in its stack
        WindowState *st = get_or_create_window_state(hwnd);
        if (st != nullptr) {
            st->maximizing_until = GetTickCount64() + MAXIMIZE_GRACE_MS;
        }
        motion_cancel(hwnd);
        update_title_bar_in_place(hwnd); // Without one it would cover the taskbar
    }
    return post_system_command(hwnd, SC_MAXIMIZE);
}

static bool set_topmost(HWND hwnd, bool on) {
    return SetWindowPos(hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS) != 0;
}

const char *zones_toggle_always_on_top(HWND hwnd) {
    const char *error = find_command_target(&hwnd);
    if (error != nullptr) {
        return error;
    }
    bool on = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0;
    if (!set_topmost(hwnd, on)) {
        return REFUSED;
    }
    WindowState *st = get_or_create_window_state(hwnd);
    if (st != nullptr) {
        st->made_topmost = on;
    }
    return nullptr;
}

const char *zones_toggle_title_bar(HWND hwnd) {
    const char *error = find_command_target(&hwnd);
    if (error != nullptr) {
        return error;
    }
    HMONITOR hmon   = nullptr;
    size_t zone_idx = 0;
    if (find_away(hwnd) != nullptr) {
        return ON_OTHER_WORKSPACE;
    }
    if (!zones_find_window(hwnd, &hmon, &zone_idx, nullptr)) {
        return "the window is not tiled";
    }
    if (IsZoomed(hwnd) || IsIconic(hwnd)) {
        return "the window is maximized or minimized";
    }
    bool hide = !title_bar_is_hidden(hwnd);
    if (hide && !has_caption(hwnd)) {
        return "the window has no title bar";
    }
    if (hide && !has_standard_title_bar(hwnd)) {
        return "the app draws its own title bar";
    }
    fix_title_bar_choice(hwnd, hide ? TITLE_BAR_HIDE : TITLE_BAR_SHOW);
    g_title_bar_toggled = true;

    RECT insets = {};
    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon != nullptr && motion_get_insets(hwnd, &insets)) {
        zones_snap_window(hwnd, mon->handle, mon->zones[zone_idx].rect); // Still on its way there
    } else {
        update_title_bar_in_place(hwnd);
    }
    if (title_bar_is_hidden(hwnd) != hide) {
        return IsHungAppWindow(hwnd) ? "the app does not respond" : REFUSED;
    }
    return nullptr;
}

HMONITOR zones_neighbor_monitor(HMONITOR hmon, int delta) {
    HMONITOR connected[MAX_MONITORS] = {};
    size_t   count = 0, at = 0;
    for (size_t i = 0; i < g_monitor_count; i++) {
        if (g_monitors[i].connected) {
            at = g_monitors[i].handle == hmon ? count : at;
            connected[count++] = g_monitors[i].handle;
        }
    }
    return count == 0 ? nullptr : connected[(at + (delta >= 0 ? 1 : count - 1)) % count];
}

// Offset that leaves the same share of the free space on both sides
static LONG carry_offset(LONG offset, LONG free_from, LONG free_to) {
    if (free_from <= 0 || free_to <= 0) {
        return 0;
    }
    double share = (double)offset / free_from;
    return (LONG)lround(fmin(fmax(share, 0.0), 1.0) * free_to);
}

// The same place on another work area: a window in the corner stays there. `scale` is that of the text.
static RECT carry_rect(RECT rc, RECT from, RECT to, double scale) {
    LONG w = rc.right - rc.left, h = rc.bottom - rc.top;
    LONG to_w = to.right - to.left, to_h = to.bottom - to.top;
    LONG new_w = (LONG)lround(fmin(w * scale, to_w)), new_h = (LONG)lround(fmin(h * scale, to_h));
    LONG left  = to.left + carry_offset(rc.left - from.left, from.right - from.left - w, to_w - new_w);
    LONG top   = to.top + carry_offset(rc.top - from.top, from.bottom - from.top - h, to_h - new_h);
    return (RECT){ left, top, left + new_w, top + new_h };
}

static UINT monitor_dpi(HMONITOR hmon) {
    UINT x = 96, y = 96;
    return SUCCEEDED(GetDpiForMonitor(hmon, MDT_EFFECTIVE_DPI, &x, &y)) ? x : 96;
}

static const char *carry_window(HWND hwnd, const MonitorZones *from, const MonitorZones *to) {
    WindowState *st = find_window_state(hwnd);
    bool fullscreen = st != nullptr && st->is_fullscreen;
    bool maximized  = IsZoomed(hwnd);
    motion_cancel(hwnd);
    if (fullscreen) {
        zones_toggle_fullscreen(hwnd);
    }
    if (maximized) {
        ShowWindow(hwnd, SW_RESTORE);
    }
    RECT rc = {};
    GetWindowRect(hwnd, &rc);
    rc = carry_rect(rc, from->work_area, to->work_area, (double)monitor_dpi(to->handle) / monitor_dpi(from->handle));
    bool placed = true;
    for (int i = 0; i < 2 && placed; i++) { // Apps change their size themselves when the scaling changes
        placed = SetWindowPos(hwnd, nullptr, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                              SWP_NOZORDER | SWP_NOACTIVATE) != 0;
    }
    if (placed && st != nullptr) {
        st->original_rect     = rc;
        st->has_original_rect = true;
        st->has_last_zone     = false; // Tiling it again must not send it back
    }
    if (maximized) {
        ShowWindow(hwnd, SW_MAXIMIZE);
    }
    if (fullscreen) {
        zones_toggle_fullscreen(hwnd);
    }
    return placed ? nullptr : REFUSED;
}

const char *zones_send_to_monitor(HWND hwnd, HMONITOR hmon) {
    const char *error = find_command_target(&hwnd);
    if (error != nullptr) {
        return error;
    }
    MonitorZones *to = zones_get_monitor(hmon);
    if (to == nullptr) {
        return "unknown monitor";
    }
    if (find_away(hwnd) != nullptr) {
        return ON_OTHER_WORKSPACE;
    }
    HMONITOR at = nullptr;
    bool tiled  = zones_find_window(hwnd, &at, nullptr, nullptr);
    if (!tiled) {
        at = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    }
    if (at == to->handle) {
        return nullptr;
    }
    if (IsIconic(hwnd)) {
        return "the window is minimized";
    }
    if (!tiled) {
        const MonitorZones *from = zones_get_monitor(at);
        return from != nullptr ? carry_window(hwnd, from, to) : "unknown monitor";
    }
    tile_new_window(to, hwnd);
    return zones_find_window(hwnd, &at, nullptr, nullptr) && at == to->handle ? nullptr
                                                                              : "the window could not be placed there";
}

// ---------------------------------------------------------------------------
// Workspaces
//
// The shown workspace of a monitor is what the rest of this file works with. Switching puts its windows
// away into g_away and takes those of the other one out of it.
// ---------------------------------------------------------------------------

static bool on_monitor(HWND hwnd, const MonitorZones *mon) {
    return MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) == mon->handle;
}

// Windows that WMStack tiles or that float. The others, such as excluded ones, stay visible everywhere.
static bool belongs_to_workspace(HWND hwnd) {
    wchar_t class_name[128] = {};
    return is_window_floating(hwnd) ? is_app_window(hwnd, class_name) && window_on_active_desktop(hwnd) &&
                                          !window_is_cloaked(hwnd)
                                    : zones_is_manageable_window(hwnd);
}

typedef struct {
    const MonitorZones *mon;
    size_t              workspace;
    HWND                found; // By find_loose_proc
} LooseContext;

static BOOL CALLBACK put_loose_away_proc(HWND hwnd, LPARAM lparam) {
    const LooseContext *ctx = (const LooseContext *)lparam;
    if (IsWindowVisible(hwnd) && !IsIconic(hwnd) && find_away(hwnd) == nullptr && find_away_owner(hwnd) == nullptr &&
        on_monitor(hwnd, ctx->mon) && belongs_to_workspace(hwnd)) {
        put_away(hwnd, ctx->mon, ctx->workspace, NO_ZONE, false);
    }
    return TRUE;
}

// Dialogs and tool windows go with the window they belong to, but not its menus and tooltips
static BOOL CALLBACK put_owned_away_proc(HWND hwnd, LPARAM lparam) {
    const LooseContext *ctx = (const LooseContext *)lparam;
    if (!IsWindowVisible(hwnd) || find_away(hwnd) != nullptr) {
        return TRUE;
    }
    wchar_t class_name[128] = {};
    const AwayWindow *a     = find_away_owner(hwnd);
    if (a != nullptr && a->hide_next && a->workspace == ctx->workspace &&
        (has_caption(hwnd) || is_app_window(hwnd, class_name))) {
        put_away(hwnd, ctx->mon, ctx->workspace, NO_ZONE, false);
    }
    return TRUE;
}

static BOOL CALLBACK find_loose_proc(HWND hwnd, LPARAM lparam) {
    LooseContext *ctx = (LooseContext *)lparam;
    if (IsWindowVisible(hwnd) && !IsIconic(hwnd) && find_away(hwnd) == nullptr && on_monitor(hwnd, ctx->mon) &&
        belongs_to_workspace(hwnd)) {
        ctx->found = hwnd;
    }
    return ctx->found == nullptr;
}

static void hide_away_windows(void) {
    for (size_t i = 0; i < g_away_count; i++) {
        if (g_away[i].hide_next) {
            motion_cancel(g_away[i].hwnd);
            hidden_track(g_away[i].hwnd);
        }
    }
    if (g_journal_dirty) {
        journal_save(); // Before any of them is hidden
    }
    for (size_t i = 0; i < g_away_count; i++) {
        HWND hwnd = g_away[i].hwnd;
        if (!g_away[i].hide_next) {
            continue;
        }
        g_away[i].hide_next = false;
        if (!hidden_is_tracked(hwnd)) {
            continue; // Too many to find again
        }
        if (IsHungAppWindow(hwnd)) {
            ShowWindowAsync(hwnd, SW_HIDE);
        } else {
            ShowWindow(hwnd, SW_HIDE);
        }
    }
}

// Focuses `wanted`, or else a window of the shown workspace, starting with that of `zone`
static void focus_workspace(MonitorZones *mon, HWND wanted, size_t zone) {
    HWND   next     = wanted != nullptr && IsWindowVisible(wanted) && !IsIconic(wanted) ? wanted : nullptr;
    size_t selected = zone;
    for (size_t i = 0; next == nullptr && i < mon->zone_count; i++) {
        const ZoneStack *z = &mon->zones[(zone + i) % mon->zone_count];
        HWND active        = z->count > 0 ? z->windows[z->active_idx] : nullptr;
        if (active != nullptr && IsWindowVisible(active) && !IsIconic(active)) {
            next = active;
        }
    }
    if (next == nullptr) {
        LooseContext ctx = { .mon = mon };
        EnumWindows(find_loose_proc, (LPARAM)&ctx);
        next = ctx.found;
    }
    find_stack(mon, 1, next, nullptr, &selected);
    zones_set_selected_zone(mon->handle, selected);
    g_empty_hmon = nullptr;
    // Without a window, the desktop. Otherwise the keys would go on to a window that is hidden.
    HWND target = next != nullptr ? next : GetShellWindow();
    if (!SetForegroundWindow(target) || GetForegroundWindow() != target) {
        // Windows allows it after input of our own, such as a key without a meaning
        INPUT key[2] = { { .type = INPUT_KEYBOARD, .ki = { .wVk = 0xFF, .dwExtraInfo = WMSTACK_SYNTHETIC_TAG } },
                         { .type = INPUT_KEYBOARD, .ki = { .wVk = 0xFF, .dwFlags = KEYEVENTF_KEYUP,
                                                           .dwExtraInfo = WMSTACK_SYNTHETIC_TAG } } };
        SendInput(2, key, sizeof(key[0]));
        SetForegroundWindow(target);
    }
    g_empty_hmon = next == nullptr ? mon->handle : nullptr;
}

static void prepare_workspace(MonitorZones *mon, size_t index) {
    Workspace *w = &mon->workspaces[index];
    if (w->used) {
        return;
    }
    LayoutId layout = g_default_layout;
    if (config_get()->remember_layouts && !lookup_saved_layout(mon, index, &layout)) {
        layout = g_default_layout;
    }
    *w = (Workspace){ .used = true, .layout = layout, .zone_count = g_layouts[layout].zone_count };
    if (zones_layout_is_dynamic(layout)) {
        w->zone_count = 1;
        w->rects[0]   = (Zone){ .w = 1.0, .h = 1.0 };
    }
}

// Makes a zone for one more window in a dynamic layout that is not shown. What the windows need is looked
// at when it is. Returns NO_ZONE if it has all the zones it can have.
static size_t open_away_tile(MonitorZones *mon, size_t index) {
    Workspace *w = &mon->workspaces[index];
    if (w->zone_count >= MAX_ZONES_PER_LAYOUT) {
        return NO_ZONE;
    }
    size_t at = 0;
    for (size_t i = 1; i < w->zone_count; i++) {
        at = w->rects[i].w * w->rects[i].h > w->rects[at].w * w->rects[at].h + TILE_EPS ? i : at;
    }
    if (w->layout == LAYOUT_MASTER_STACK) {
        at = w->zone_count - 1;
        tiles_main_stack(w->rects, w->zone_count + 1, main_share(mon));
    } else {
        tiles_split(w->rects, w->zone_count, at, w->rects[at].w * tiles_aspect(mon) >= w->rects[at].h, true, 0.5);
    }
    w->zone_count++;
    for (size_t i = 0; i < g_away_count; i++) {
        AwayWindow *a = &g_away[i];
        if (!a->parked && a->workspace == index && a->zone != NO_ZONE && a->zone > at && is_away_from(a, mon)) {
            a->zone++;
        }
    }
    return at + 1;
}

// Shows a workspace and gives `focus`, one of its windows, the focus. With nullptr that is the one that
// had it last. The new windows appear before the old ones disappear, so the wallpaper does not flash.
static void switch_workspace(MonitorZones *mon, size_t index, HWND focus) {
    size_t slot      = (size_t)(mon - g_monitors);
    size_t leaving   = mon->workspace;
    Workspace *from  = &mon->workspaces[leaving];
    Workspace *to    = &mon->workspaces[index];
    HWND       fg    = GetForegroundWindow();
    ZoneStack  stacks[MAX_ZONES_PER_LAYOUT] = {};
    static HWND loose[MAX_AWAY];
    size_t      loose_count = 0;
    fg = fg != nullptr ? GetAncestor(fg, GA_ROOT) : nullptr;
    prepare_workspace(mon, index);

    // First, while a window of the other workspace that its app has already shown is still known as such
    from->used       = true;
    from->layout     = mon->layout;
    from->zone_count = mon->zone_count;
    for (size_t z_idx = 0; z_idx < MAX_ZONES_PER_LAYOUT; z_idx++) {
        from->rects[z_idx] = mon->zones[z_idx].rect;
    }
    if (g_has_selection && g_selected_hmon == mon->handle) {
        from->selected_zone = g_selected_zone_idx;
    }
    for (size_t z_idx = 0; z_idx < mon->zone_count; z_idx++) {
        const ZoneStack *z = &mon->zones[z_idx];
        for (size_t i = 0; i < z->count; i++) {
            put_away(z->windows[i], mon, leaving, z_idx, i == z->active_idx);
        }
    }
    LooseContext ctx = { .mon = mon, .workspace = leaving };
    EnumWindows(put_loose_away_proc, (LPARAM)&ctx);
    EnumWindows(put_owned_away_proc, (LPARAM)&ctx);
    const AwayWindow *had_focus = find_away(fg);
    from->focused = had_focus != nullptr && had_focus->workspace == leaving && is_away_from(had_focus, mon) ? fg : nullptr;

    for (size_t i = 0; i < g_away_count;) {
        AwayWindow a = g_away[i];
        if (a.parked || a.slot != slot || a.workspace != index || !is_away_from(&a, mon)) {
            i++;
            continue;
        }
        drop_away(i);
        ZoneStack *z = a.zone < to->zone_count ? &stacks[a.zone] : nullptr;
        if (!IsWindow(a.hwnd)) {
            continue;
        }
        if (z == nullptr || z->count >= MAX_STACK) {
            loose[loose_count++] = a.hwnd;
            continue;
        }
        if (a.active) {
            z->active_idx = z->count;
        }
        z->windows[z->count++] = a.hwnd;
    }
    HWND   wanted  = focus != nullptr ? focus : to->focused;
    bool   known   = focus != nullptr && IsWindowVisible(focus); // Or it was closed or moved away since
    for (size_t z_idx = 0; z_idx < MAX_ZONES_PER_LAYOUT; z_idx++) {
        ZoneStack *z = &stacks[z_idx];
        for (size_t i = 0; i < z->count; i++) {
            if (z->windows[i] == wanted) {
                known         = true;
                z->active_idx = focus != nullptr ? i : z->active_idx;
            }
        }
    }
    for (size_t i = 0; i < loose_count; i++) {
        known |= loose[i] == wanted;
    }

    mon->last_workspace = leaving;
    mon->workspace      = index;
    mon->layout         = to->layout;
    mon->zone_count     = to->zone_count;
    for (size_t z_idx = 0; z_idx < MAX_ZONES_PER_LAYOUT; z_idx++) {
        stacks[z_idx].rect = to->rects[z_idx];
        mon->zones[z_idx]  = stacks[z_idx];
    }
    apply_layout(mon, to->layout, true);
    for (size_t z_idx = 0; config_get()->stack_behind && z_idx < mon->zone_count; z_idx++) {
        const ZoneStack *z = &mon->zones[z_idx];
        for (size_t i = 0; i < z->count; i++) {
            if (!IsWindowVisible(z->windows[i])) {
                stack_show(z->windows[i], SW_SHOWNA);
            }
        }
        tuck_all_behind(z);
    }
    for (size_t i = 0; i < loose_count; i++) {
        HWND hwnd = loose[i];
        forget_away(hwnd); // If it was still visible because its app does not respond
        if (IsHungAppWindow(hwnd)) {
            ShowWindowAsync(hwnd, SW_SHOWNA);
            continue;
        }
        const MonitorZones *at = zones_get_monitor(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
        if (at != nullptr && at != mon && GetAncestor(hwnd, GA_ROOTOWNER) == hwnd) {
            carry_window(hwnd, at, mon); // The monitors have changed since
        }
        stack_show(hwnd, SW_SHOWNA);
    }
    focus_workspace(mon, known ? wanted : nullptr, to->selected_zone);
    hide_away_windows();
    g_away_tick = GetTickCount64();
}

const char *zones_show_workspace(HMONITOR hmon, size_t index) {
    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr) {
        return "unknown monitor";
    }
    if (index >= MAX_WORKSPACES) {
        return "workspace must be from 1 to 9";
    }
    if (index == mon->workspace) {
        return nullptr;
    }
    HWND fg = GetForegroundWindow();
    if (fg != nullptr && is_being_dragged(GetAncestor(fg, GA_ROOT))) {
        return "a window is being moved";
    }
    if (g_away_count > MAX_AWAY / 2) {
        return "too many windows on other workspaces";
    }
    switch_workspace(mon, index, nullptr);
    return nullptr;
}

const char *zones_send_to_workspace(HWND hwnd, size_t index) {
    const char *error = find_command_target(&hwnd);
    if (error != nullptr) {
        return error;
    }
    if (index >= MAX_WORKSPACES) {
        return "workspace must be from 1 to 9";
    }
    AwayWindow *away = find_away(hwnd);
    HMONITOR hmon    = nullptr;
    size_t zone      = NO_ZONE;
    if (away == nullptr && !zones_find_window(hwnd, &hmon, &zone, nullptr)) {
        hmon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    }
    MonitorZones *mon = away != nullptr ? &g_monitors[away->slot] : zones_get_monitor(hmon);
    if (mon == nullptr || !mon->connected) {
        return "unknown monitor";
    }
    if (index == (away != nullptr ? away->workspace : mon->workspace)) {
        return nullptr;
    }
    if (away == nullptr && IsIconic(hwnd)) {
        return "the window is minimized";
    }
    if (away == nullptr && zone == NO_ZONE && !belongs_to_workspace(hwnd)) {
        return "WMStack does not manage this window";
    }
    if (g_away_count > MAX_AWAY / 2) {
        return "too many windows on other workspaces";
    }

    // Its dialogs come along
    HWND   group[16] = { hwnd };
    size_t group_count = 1;
    for (size_t i = 0; away != nullptr && i < g_away_count && group_count < 16; i++) {
        HWND other = g_away[i].hwnd;
        if (!g_away[i].parked && is_owned_by(other, hwnd)) {
            group[group_count++] = other;
        }
    }
    bool tiled = away != nullptr ? away->zone != NO_ZONE : zone != NO_ZONE;

    if (index == mon->workspace) {
        for (size_t i = 0; i < group_count; i++) {
            forget_away(group[i]);
        }
        if (tiled) {
            tile_new_window(mon, hwnd);
        }
        for (size_t i = 0; i < group_count; i++) {
            if (!IsWindowVisible(group[i])) {
                stack_show(group[i], SW_SHOWNA);
            }
        }
        focus_workspace(mon, hwnd, g_selected_zone_idx);
        return nullptr;
    }

    // The emptiest zone there
    prepare_workspace(mon, index);
    size_t target = NO_ZONE;
    if (tiled) {
        size_t counts[MAX_ZONES_PER_LAYOUT] = {};
        for (size_t i = 0; i < g_away_count; i++) {
            const AwayWindow *a = &g_away[i];
            if (!a->parked && a->workspace == index && a->zone < MAX_ZONES_PER_LAYOUT && is_away_from(a, mon)) {
                counts[a->zone]++;
            }
        }
        target = 0;
        for (size_t i = 1; i < mon->workspaces[index].zone_count; i++) {
            target = counts[i] < counts[target] ? i : target;
        }
        if (counts[target] >= MAX_STACK) {
            return "that workspace is full";
        }
        if (counts[target] > 0 && zones_layout_is_dynamic(mon->workspaces[index].layout)) {
            size_t opened   = open_away_tile(mon, index);
            WindowState *st = find_window_state(hwnd);
            target          = opened != NO_ZONE ? opened : target;
            if (st != nullptr) {
                st->crowded = opened == NO_ZONE;
            }
        }
        for (size_t i = 0; i < g_away_count; i++) {
            if (!g_away[i].parked && g_away[i].workspace == index && g_away[i].zone == target &&
                is_away_from(&g_away[i], mon)) {
                g_away[i].active = false;
            }
        }
    }

    HWND fg        = GetForegroundWindow();
    bool had_focus = fg != nullptr && (GetAncestor(fg, GA_ROOT) == hwnd || is_owned_by(fg, hwnd));
    if (away == nullptr && tiled) {
        remove_window_from_all_zones_ex(hwnd, false);
        settle_tiles();
    }
    for (size_t i = 0; i < group_count; i++) {
        forget_away(group[i]);
        put_away(group[i], mon, index, i == 0 ? target : NO_ZONE, i == 0);
    }
    LooseContext ctx = { .mon = mon, .workspace = index };
    EnumWindows(put_owned_away_proc, (LPARAM)&ctx);
    mon->workspaces[index].focused       = hwnd;
    mon->workspaces[index].selected_zone = tiled ? target : mon->workspaces[index].selected_zone;
    if (had_focus) {
        focus_workspace(mon, nullptr, zone != NO_ZONE ? zone : 0);
    }
    hide_away_windows();
    g_away_tick = GetTickCount64();
    return nullptr;
}

bool zones_workspace_in_use(const MonitorZones *mon, size_t index) {
    if (index == mon->workspace) {
        return true;
    }
    for (size_t i = 0; i < g_away_count; i++) {
        if (!g_away[i].parked && g_away[i].workspace == index && is_away_from(&g_away[i], mon)) {
            return true;
        }
    }
    return false;
}

size_t zones_neighbor_workspace(HMONITOR hmon, int delta) {
    const MonitorZones *mon = zones_get_monitor(hmon);
    size_t index = mon != nullptr ? mon->workspace : 0;
    do {
        index = (index + (delta >= 0 ? 1 : MAX_WORKSPACES - 1)) % MAX_WORKSPACES;
    } while (mon != nullptr && !zones_workspace_in_use(mon, index));
    return index;
}

bool zones_shows_empty_workspace(HMONITOR hmon) {
    return hmon != nullptr && hmon == g_empty_hmon;
}

typedef struct {
    HWND   windows[512];
    size_t count;
} WindowList;

static BOOL CALLBACK collect_window_proc(HWND hwnd, LPARAM lparam) {
    WindowList *list = (WindowList *)lparam;
    wchar_t class_name[128] = {};
    if ((IsWindowVisible(hwnd) || hidden_is_tracked(hwnd)) && is_app_window(hwnd, class_name)) {
        list->windows[list->count++] = hwnd;
    }
    return list->count < sizeof(list->windows) / sizeof(list->windows[0]);
}

size_t zones_list_windows(WindowInfo *out, size_t cap) {
    if (!g_desktop_ready) {
        return 0;
    }
    WindowList list = {};
    EnumWindows(collect_window_proc, (LPARAM)&list);
    size_t count = 0;
    for (size_t i = 0; i < list.count && count < cap; i++) {
        WindowInfo info = { .hwnd = list.windows[i] };
        info.tiled      = zones_find_window(info.hwnd, &info.hmon, &info.zone_idx, nullptr);
        const WindowState *st = find_window_state(info.hwnd);
        info.floating   = st != nullptr && st->is_floating;
        info.fullscreen = st != nullptr && st->is_fullscreen;
        info.title_bar_hidden = title_bar_is_hidden(info.hwnd);
        const AwayWindow *away = find_away(info.hwnd);
        if (away != nullptr && away->slot < g_monitor_count && is_away_from(away, &g_monitors[away->slot])) {
            info.hmon      = g_monitors[away->slot].handle;
            info.workspace = away->workspace;
            info.tiled     = away->zone != NO_ZONE;
            info.zone_idx  = info.tiled ? away->zone : 0;
            out[count++]   = info;
            continue;
        }
        if (!info.tiled) {
            RECT rc = {};
            if (window_is_cloaked(info.hwnd) || !window_on_active_desktop(info.hwnd) ||
                !GetWindowRect(info.hwnd, &rc) || IsRectEmpty(&rc)) {
                continue; // On another desktop, suspended, or a helper that nobody can see
            }
            info.hmon = MonitorFromWindow(info.hwnd, MONITOR_DEFAULTTONEAREST);
        }
        const MonitorZones *mon = zones_get_monitor(info.hmon);
        info.workspace          = mon != nullptr ? mon->workspace : 0;
        info.on_all_workspaces  = !info.tiled && !belongs_to_workspace(info.hwnd);
        out[count++] = info;
    }
    return count;
}

// ---------------------------------------------------------------------------
// Session restore
//
// session.c reads %APPDATA%\wmstack\session.toml and offers it here. At the start, and on the first switch
// to each other virtual desktop, the windows that are still the same go back to their stacks before the
// layouts are applied; whatever is left is then arranged by its order on screen as before. With
// restore_session = "reopened", windows that apps open again are matched for a while as well.
// ---------------------------------------------------------------------------


static bool was_recovered(HWND hwnd) {
    for (size_t i = 0; i < g_recovered_count; i++) {
        if (g_recovered[i].hwnd == (uint64_t)(uintptr_t)hwnd && journal_entry_is_current(&g_recovered[i])) {
            return true;
        }
    }
    return false;
}

void zones_session_offer(const Session *session) {
    g_offer = session;
    memset(g_offer_state, 0, sizeof(g_offer_state));
    memset(g_offer_monitor_done, 0, sizeof(g_offer_monitor_done));
    g_offer_until      = GetTickCount64() + (ULONGLONG)config_get()->restore_session_wait_s * 1000;
    g_session_restored = 0;
}

size_t zones_session_restored(void) {
    return g_session_restored;
}

static void window_aumid(HWND hwnd, wchar_t *out, size_t cap) {
    out[0] = L'\0';
    IPropertyStore *store = nullptr;
    if (FAILED(SHGetPropertyStoreForWindow(hwnd, &IID_IPropertyStore, (void **)&store)) || store == nullptr) {
        return;
    }
    // PKEY_AppUserModel_ID
    static const PROPERTYKEY AUMID_KEY = {
        { 0x9F4C2855, 0x9F79, 0x4B39, { 0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3 } }, 5
    };
    PROPVARIANT value = {};
    if (SUCCEEDED(store->lpVtbl->GetValue(store, &AUMID_KEY, &value)) && value.vt == VT_LPWSTR &&
        value.pwszVal != nullptr) {
        wcsncpy(out, value.pwszVal, cap - 1);
        out[cap - 1] = L'\0';
    }
    PropVariantClear(&value);
    store->lpVtbl->Release(store);
}

// Windows of elevated apps reject every placement. The same check as in zones_is_manageable_window().
static bool is_elevated_window(HWND hwnd) {
    return !SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE |
                             SWP_NOSENDCHANGING | SWP_ASYNCWINDOWPOS) &&
           GetLastError() == ERROR_ACCESS_DENIED;
}

// ---- Saving

typedef struct {
    Session *s;
    bool     titles;
    bool     has_desktop;
    GUID     desktop;
} Capture;

static bool captured(const Session *s, HWND hwnd) {
    for (size_t i = 0; i < s->window_count; i++) {
        if (s->windows[i].hwnd == (uint64_t)(uintptr_t)hwnd) {
            return true;
        }
    }
    return false;
}

static SessionWindow *capture_window(Capture *c, HWND hwnd, size_t monitor, size_t workspace, size_t zone) {
    wchar_t class_name[128] = {};
    Session *s = c->s;
    if (s->window_count >= SESSION_MAX_WINDOWS || hwnd == nullptr || !IsWindow(hwnd) ||
        !is_app_window(hwnd, class_name) || is_elevated_window(hwnd) || captured(s, hwnd)) {
        return nullptr;
    }
    SessionWindow *w = &s->windows[s->window_count++];
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    *w = (SessionWindow){
        .hwnd = (uint64_t)(uintptr_t)hwnd, .pid = pid, .monitor = monitor, .workspace = workspace, .zone = zone,
    };
    GetClassNameW(hwnd, w->class_name, (int)JOURNAL_CLASS_LEN); // As the journal has it
    zones_get_process_name(hwnd, w->process, sizeof(w->process) / sizeof(w->process[0]));
    if (c->titles) {
        window_aumid(hwnd, w->aumid, sizeof(w->aumid) / sizeof(w->aumid[0]));
        GetWindowTextW(hwnd, w->title, (int)(sizeof(w->title) / sizeof(w->title[0])));
    }
    const WindowState *st = find_window_state(hwnd);
    if (st != nullptr) {
        w->floating = st->is_floating;
        w->has_rect = st->is_floating && st->has_original_rect;
        w->rect     = st->original_rect;
        if (st->title_bar_fixed && st->title_bar != TITLE_BAR_UNDECIDED) {
            w->title_bar = st->title_bar == TITLE_BAR_HIDE ? SESSION_TITLE_BAR_HIDDEN : SESSION_TITLE_BAR_SHOWN;
        }
    }
    return w;
}

static bool on_captured_desktop(const Capture *c, HWND hwnd) {
    if (!c->has_desktop) {
        return true;
    }
    GUID id = {};
    if (desktops_get_window_id(hwnd, &id)) {
        return memcmp(&id, &c->desktop, sizeof(GUID)) == 0;
    }
    // Windows does not say while it signs out. The windows of the other desktops are cloaked.
    return g_active_desktop != nullptr && memcmp(&c->desktop, &g_active_desktop->id, sizeof(GUID)) == 0 &&
           !window_is_cloaked(hwnd);
}

static void capture_monitor(Capture *c, const MonitorZones *mon, size_t slot, bool active_desktop, bool selected,
                            size_t selected_zone) {
    Session *s = c->s;
    if (!mon->connected || mon->zone_count == 0 || s->monitor_count >= SESSION_MAX_MONITORS) {
        return;
    }
    size_t index = s->monitor_count++;
    SessionMonitor *sm = &s->monitors[index];
    *sm = (SessionMonitor){
        .has_desktop = c->has_desktop, .desktop = c->desktop, .workspace = mon->workspace,
        .selected = selected, .selected_zone = selected_zone,
    };
    wcsncpy(sm->monitor_id, mon->monitor_id, 255);
    wcsncpy(sm->device_name, mon->device_name, 31);

    HWND fg = active_desktop ? GetForegroundWindow() : nullptr;
    fg      = fg != nullptr ? GetAncestor(fg, GA_ROOT) : nullptr;
    for (size_t ws = 0; ws < MAX_WORKSPACES && s->workspace_count < SESSION_MAX_WORKSPACES; ws++) {
        bool shown = ws == mon->workspace;
        const Workspace *w = &mon->workspaces[ws];
        if (!shown && !w->used) {
            continue;
        }
        LayoutId layout  = shown ? mon->layout : w->layout;
        size_t   count   = shown ? mon->zone_count : w->zone_count;
        SessionWorkspace *out = &s->workspaces[s->workspace_count++];
        *out = (SessionWorkspace){
            .monitor = index, .workspace = ws, .zone_count = count > SESSION_MAX_ZONES ? SESSION_MAX_ZONES : count,
            .selected_zone = shown && selected ? selected_zone : w->selected_zone,
            .focused = (uint64_t)(uintptr_t)(shown ? nullptr : w->focused),
            .has_rects = zones_layout_is_dynamic(layout),
        };
        if (shown && fg != nullptr && find_stack((MonitorZones *)mon, 1, fg, nullptr, nullptr) != nullptr) {
            out->focused = (uint64_t)(uintptr_t)fg;
        }
        WideCharToMultiByte(CP_UTF8, 0, zones_layout_name(layout), -1, out->layout, sizeof(out->layout), nullptr,
                            nullptr);
        for (size_t z = 0; out->has_rects && z < out->zone_count; z++) {
            Zone r = shown ? mon->zones[z].rect : w->rects[z];
            out->rects[z] = (SessionRect){ r.x, r.y, r.w, r.h };
        }
        if (out->zone_count == 0) {
            s->workspace_count--; // Nothing that could be put back
        }
    }

    for (size_t z = 0; z < mon->zone_count; z++) {
        const ZoneStack *zs = &mon->zones[z];
        for (size_t i = 0; i < zs->count; i++) {
            SessionWindow *w = capture_window(c, zs->windows[i], index, mon->workspace, z);
            if (w != nullptr) {
                w->position = i;
                w->active   = i == zs->active_idx;
            }
        }
    }

    // The windows of the other workspaces, in the order of their stacks
    for (size_t i = 0; i < g_away_count; i++) {
        const AwayWindow *a = &g_away[i];
        if (a->parked || a->slot != slot || !(c->has_desktop ? memcmp(&a->desktop, &c->desktop, sizeof(GUID)) == 0
                                                             : true)) {
            continue;
        }
        size_t position = 0;
        for (size_t k = 0; k < i; k++) {
            const AwayWindow *b = &g_away[k];
            position += !b->parked && b->slot == a->slot && b->workspace == a->workspace && b->zone == a->zone &&
                        memcmp(&b->desktop, &a->desktop, sizeof(GUID)) == 0;
        }
        SessionWindow *w = capture_window(c, a->hwnd, index, a->workspace, a->zone == NO_ZONE ? SESSION_NO_ZONE : a->zone);
        if (w != nullptr && w->zone != SESSION_NO_ZONE) {
            w->position = position;
            w->active   = a->active;
        }
    }

    // Floating windows of the shown workspace, and windows that wait to go back to a zone
    for (size_t i = 0; i < g_win_state_count; i++) {
        const WindowState *st = &g_win_states[i];
        HWND hwnd = st->hwnd;
        if (!IsWindow(hwnd) || find_away(hwnd) != nullptr ||
            find_stack(g_monitors, g_monitor_count, hwnd, nullptr, nullptr) != nullptr) {
            continue;
        }
        if (st->is_floating && IsWindowVisible(hwnd) &&
            MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) == mon->handle && on_captured_desktop(c, hwnd)) {
            capture_window(c, hwnd, index, mon->workspace, SESSION_NO_ZONE);
        } else if (st->detached && st->has_last_zone && st->last_hmon == mon->handle &&
                   (!c->has_desktop ||
                    (st->has_last_desktop && memcmp(&st->last_desktop_id, &c->desktop, sizeof(GUID)) == 0))) {
            SessionWindow *w = capture_window(c, hwnd, index, st->last_workspace, st->last_zone_idx);
            if (w != nullptr) {
                w->detached = true;
                w->position = SESSION_MAX_WINDOWS - 1; // After the others
            }
        }
    }
}

bool zones_session_capture(Session *out, bool with_titles) {
    memset(out, 0, sizeof(*out));
    if (!g_desktop_ready || (g_virtual_desktops && g_active_desktop == nullptr)) {
        return false; // Nothing reliable to say, so the file stays as it is
    }
    Capture c = { .s = out, .titles = with_titles, .has_desktop = g_virtual_desktops, .desktop = active_desktop_id() };
    for (size_t m = 0; m < g_monitor_count; m++) {
        bool selected = g_has_selection && g_selected_hmon == g_monitors[m].handle;
        capture_monitor(&c, &g_monitors[m], m, true, selected, selected ? g_selected_zone_idx : 0);
    }
    for (DesktopState *state = g_desktops; g_virtual_desktops && state != nullptr; state = state->next) {
        if (state == g_active_desktop) {
            continue;
        }
        c.desktop = state->id;
        for (size_t m = 0; m < state->monitor_count; m++) {
            bool selected = state->has_selection && state->selected_hmon == state->monitors[m].handle;
            capture_monitor(&c, &state->monitors[m], m, false, selected, selected ? state->selected_zone_idx : 0);
        }
    }
    // Places still waiting for a reopened window are kept, in case WMStack starts again meanwhile
    bool waiting = g_offer != nullptr && config_get()->restore_session == RESTORE_SESSION_REOPENED &&
                   GetTickCount64() <= g_offer_until;
    for (size_t k = 0; waiting && k < g_offer->window_count && out->window_count < SESSION_MAX_WINDOWS; k++) {
        const SessionWindow  *w  = &g_offer->windows[k];
        const SessionMonitor *sm = &g_offer->monitors[w->monitor];
        for (size_t m = 0; g_offer_state[k] == OFFER_REOPEN && m < out->monitor_count; m++) {
            const SessionMonitor *now = &out->monitors[m];
            if (now->has_desktop == sm->has_desktop && memcmp(&now->desktop, &sm->desktop, sizeof(GUID)) == 0 &&
                _wcsicmp(now->monitor_id, sm->monitor_id) == 0 && !captured(out, (HWND)(uintptr_t)w->hwnd)) {
                out->windows[out->window_count] = *w;
                out->windows[out->window_count++].monitor = m;
                break;
            }
        }
    }

    // A desktop that has not been shown since the start still has what the file said about it
    for (size_t i = 0; g_offer != nullptr && i < g_offer->monitor_count; i++) {
        const SessionMonitor *sm = &g_offer->monitors[i];
        if (g_offer_monitor_done[i] || out->monitor_count >= SESSION_MAX_MONITORS) {
            continue;
        }
        size_t index = out->monitor_count++;
        out->monitors[index] = *sm;
        for (size_t k = 0; k < g_offer->workspace_count && out->workspace_count < SESSION_MAX_WORKSPACES; k++) {
            if (g_offer->workspaces[k].monitor == i) {
                out->workspaces[out->workspace_count] = g_offer->workspaces[k];
                out->workspaces[out->workspace_count++].monitor = index;
            }
        }
        for (size_t k = 0; k < g_offer->window_count && out->window_count < SESSION_MAX_WINDOWS; k++) {
            const SessionWindow *w = &g_offer->windows[k];
            if (w->monitor == i && g_offer_state[k] == OFFER_WAITING && IsWindow((HWND)(uintptr_t)w->hwnd) &&
                !captured(out, (HWND)(uintptr_t)w->hwnd)) {
                out->windows[out->window_count] = *w;
                out->windows[out->window_count++].monitor = index;
            }
        }
    }
    return true;
}

// ---- Putting back

static bool offer_is_here(const SessionMonitor *sm) {
    if (!g_virtual_desktops) {
        return !sm->has_desktop;
    }
    return g_active_desktop != nullptr && sm->has_desktop &&
           memcmp(&sm->desktop, &g_active_desktop->id, sizeof(GUID)) == 0;
}

// The window of an entry, if it is still the same one and on this desktop
static HWND offered_window(const SessionWindow *w) {
    HWND hwnd = (HWND)(uintptr_t)w->hwnd;
    JournalEntry saved = { .hwnd = w->hwnd, .pid = w->pid };
    wcsncpy(saved.class_name, w->class_name, JOURNAL_CLASS_LEN - 1);
    wchar_t class_name[128] = {};
    if (!journal_entry_is_current(&saved) || !is_app_window(hwnd, class_name) || find_away(hwnd) != nullptr ||
        find_stack(g_monitors, g_monitor_count, hwnd, nullptr, nullptr) != nullptr) {
        return nullptr; // Closed, its handle reused, or already placed
    }
    if (g_virtual_desktops) {
        GUID id = {};
        if (desktops_get_window_id(hwnd, &id)) {
            if (memcmp(&id, &g_active_desktop->id, sizeof(GUID)) != 0) {
                return nullptr; // WMStack never moves a window to another desktop
            }
        } else if (was_recovered(hwnd) && IsWindowVisible(hwnd) && !window_is_cloaked(hwnd)) {
            remember_just_shown(hwnd, g_active_desktop->id); // Hidden on this desktop by the last run
        } else if (!w->detached) {
            return nullptr;
        }
    }
    return hwnd;
}

static void restore_float(HWND hwnd, const SessionWindow *w) {
    WindowState *st = get_or_create_window_state(hwnd);
    if (st == nullptr) {
        return;
    }
    st->is_floating   = true;
    st->is_fullscreen = false;
    if (w->has_rect) {
        st->original_rect     = w->rect;
        st->has_original_rect = true;
    }
}

static void restore_title_bar_choice(HWND hwnd, const SessionWindow *w) {
    WindowState *st = w->title_bar != SESSION_TITLE_BAR_CONFIG ? get_or_create_window_state(hwnd) : nullptr;
    if (st != nullptr) {
        st->title_bar       = w->title_bar == SESSION_TITLE_BAR_HIDDEN ? TITLE_BAR_HIDE : TITLE_BAR_SHOW;
        st->title_bar_fixed = true;
        g_title_bar_toggled |= st->title_bar == TITLE_BAR_HIDE; // Or title bars would not be looked at
    }
}

// Waits to go back to `zone` of `workspace` on `mon` when its app shows it again
static void restore_detached(HWND hwnd, MonitorZones *mon, size_t zone, size_t workspace, bool here) {
    WindowState *st = get_or_create_window_state(hwnd);
    if (st == nullptr) {
        return;
    }
    st->detached         = true;
    st->is_floating      = false;
    st->last_hmon        = mon->handle;
    st->last_zone_idx    = zone;
    st->has_last_zone    = true;
    st->has_last_desktop = g_active_desktop != nullptr;
    st->last_desktop_id  = active_desktop_id();
    st->last_workspace   = workspace;
    st->last_rect        = here && zone < mon->zone_count ? mon->zones[zone].rect : (Zone){ .w = 1.0, .h = 1.0 };
    st->last_space       = st->last_rect;
    st->last_alone       = true;
    st->crowded          = false;
}

static bool float_rule(HWND hwnd) {
    const ConfigRule *rule = find_matching_rule(hwnd, config_get(), false);
    return rule != nullptr && rule->has_float && rule->float_window;
}

// Dynamic layouts keep no tree, so saved zones are only used if they can still be cut apart as tiles.h does
static bool rects_can_be_cut(const Zone *zones, uint32_t set, double aspect) {
    if (tiles_is_single(set)) {
        return true;
    }
    bool     horizontal = false;
    uint32_t first      = 0;
    if (!tiles_find_cut(zones, set, aspect, &horizontal, &first)) {
        return false;
    }
    uint32_t a = set & first, b = set & ~first;
    return a != 0 && b != 0 && rects_can_be_cut(zones, a, aspect) && rects_can_be_cut(zones, b, aspect);
}

static bool session_rects_tile(const SessionRect *rects, size_t count, double aspect, Zone out[MAX_ZONES_PER_LAYOUT]) {
    if (count == 0 || count > MAX_ZONES_PER_LAYOUT) {
        return false;
    }
    double area = 0.0;
    for (size_t i = 0; i < count; i++) {
        const SessionRect *r = &rects[i];
        if (!(r->x >= -TILE_EPS && r->y >= -TILE_EPS && r->w >= MIN_TILE_DIM - TILE_EPS &&
              r->h >= MIN_TILE_DIM - TILE_EPS && r->x + r->w <= 1.0 + TILE_EPS && r->y + r->h <= 1.0 + TILE_EPS)) {
            return false; // Also NaN
        }
        out[i] = (Zone){ .x = r->x, .y = r->y, .w = r->w, .h = r->h };
        area += r->w * r->h;
        for (size_t k = 0; k < i; k++) {
            double ox = fmin(out[i].x + out[i].w, out[k].x + out[k].w) - fmax(out[i].x, out[k].x);
            double oy = fmin(out[i].y + out[i].h, out[k].y + out[k].h) - fmax(out[i].y, out[k].y);
            if (ox > TILE_EPS && oy > TILE_EPS) {
                return false;
            }
        }
    }
    return fabs(area - 1.0) < 1e-3 && rects_can_be_cut(out, (1u << count) - 1, aspect);
}

static bool away_in_zone(const MonitorZones *mon, size_t workspace, size_t zone) {
    for (size_t i = 0; i < g_away_count; i++) {
        if (!g_away[i].parked && g_away[i].workspace == workspace && g_away[i].zone == zone &&
            is_away_from(&g_away[i], mon)) {
            return true;
        }
    }
    return false;
}

static LayoutId offered_layout(const MonitorZones *mon, const char *name, size_t workspace) {
    LayoutId layout = g_default_layout;
    if (!try_resolve_layout_by_name(name, &layout) &&
        !(config_get()->remember_layouts && lookup_saved_layout(mon, workspace, &layout))) {
        layout = g_default_layout; // Removed or renamed since
    }
    return (size_t)layout < g_layout_count ? layout : LAYOUT_SPLIT_50_50;
}

// Sorts entries by workspace, zone and position, so stacks are filled in their order
static int compare_offered(const void *a, const void *b) {
    const SessionWindow *x = &g_offer->windows[*(const size_t *)a], *y = &g_offer->windows[*(const size_t *)b];
    if (x->workspace != y->workspace) return x->workspace < y->workspace ? -1 : 1;
    if (x->zone != y->zone) return x->zone < y->zone ? -1 : 1;
    if (x->position != y->position) return x->position < y->position ? -1 : 1;
    return *(const size_t *)a < *(const size_t *)b ? -1 : 1;
}

// Fills the stacks and workspaces of one monitor that has no windows yet. Its layouts are applied
// afterwards by the caller, with `target` for the shown workspace.
static size_t restore_session_monitor(MonitorZones *mon, size_t saved_index, LayoutId *target, size_t *selected) {
    const Session        *s     = g_offer;
    const SessionMonitor *saved = &s->monitors[saved_index];
    *target   = mon->layout;
    *selected = SIZE_MAX;
    for (size_t z = 0; z < MAX_ZONES_PER_LAYOUT; z++) {
        if (mon->zones[z].count > 0) {
            return 0; // Only into a monitor that WMStack has not filled yet
        }
    }
    for (size_t i = 0; i < g_away_count; i++) {
        if (is_away_from(&g_away[i], mon)) {
            return 0;
        }
    }

    // The workspaces that are not shown, then the shown one
    size_t shown = saved->workspace < MAX_WORKSPACES ? saved->workspace : 0;
    const SessionWorkspace *shown_saved = nullptr;
    for (size_t i = 0; i < s->workspace_count; i++) {
        const SessionWorkspace *ws = &s->workspaces[i];
        if (ws->monitor != saved_index || ws->workspace >= MAX_WORKSPACES) {
            continue;
        }
        if (ws->workspace == shown) {
            shown_saved = ws;
            continue;
        }
        LayoutId   layout = offered_layout(mon, ws->layout, ws->workspace);
        Workspace *w      = &mon->workspaces[ws->workspace];
        *w = (Workspace){ .used = true, .layout = layout, .zone_count = g_layouts[layout].zone_count };
        if (zones_layout_is_dynamic(layout)) {
            Zone   rects[MAX_ZONES_PER_LAYOUT] = {};
            size_t count = ws->zone_count < MAX_ZONES_PER_LAYOUT ? ws->zone_count : MAX_ZONES_PER_LAYOUT;
            if (ws->has_rects && session_rects_tile(ws->rects, count, tiles_aspect(mon), rects)) {
                w->zone_count = count;
                memcpy(w->rects, rects, sizeof(rects));
            } else { // As many zones as before, cut as they would be for new windows
                w->zone_count = 1;
                w->rects[0]   = (Zone){ .w = 1.0, .h = 1.0 };
                while (w->zone_count < count && open_away_tile(mon, ws->workspace) != NO_ZONE) {
                }
            }
        }
        w->selected_zone = ws->selected_zone < w->zone_count ? ws->selected_zone : 0;
    }

    LayoutId layout  = shown_saved != nullptr ? offered_layout(mon, shown_saved->layout, shown) : mon->layout;
    bool     dynamic = zones_layout_is_dynamic(layout);
    memset(mon->zones, 0, sizeof(mon->zones));
    mon->workspace = shown;
    apply_layout_geometry(mon, layout);
    if (dynamic && shown_saved != nullptr) {
        Zone   rects[MAX_ZONES_PER_LAYOUT] = {};
        size_t count = shown_saved->zone_count < MAX_ZONES_PER_LAYOUT ? shown_saved->zone_count : MAX_ZONES_PER_LAYOUT;
        bool   fits  = shown_saved->has_rects && session_rects_tile(shown_saved->rects, count, tiles_aspect(mon), rects);
        mon->zone_count = count;
        for (size_t z = 0; z < count; z++) {
            mon->zones[z].rect = fits ? rects[z] : (Zone){ .w = 1.0, .h = 1.0 };
        }
        if (!fits) {
            // Any other layout: apply_layout() then gathers the windows and joins them in this order
            mon->layout = LAYOUT_SPLIT_50_50;
        }
    }
    *target   = layout;
    *selected = saved->selected ? saved->selected_zone : SIZE_MAX;

    // The windows, in the order of their stacks
    static size_t order[SESSION_MAX_WINDOWS];
    size_t count = 0;
    for (size_t i = 0; i < s->window_count; i++) {
        if (s->windows[i].monitor == saved_index && g_offer_state[i] == OFFER_WAITING) {
            order[count++] = i;
        }
    }
    qsort(order, count, sizeof(order[0]), compare_offered);

    bool   reopen   = config_get()->restore_session == RESTORE_SESSION_REOPENED;
    size_t restored = 0;
    for (size_t k = 0; k < count; k++) {
        size_t               i    = order[k];
        const SessionWindow *w    = &s->windows[i];
        HWND                 hwnd = offered_window(w);
        g_offer_state[i]          = OFFER_DROPPED;
        if (hwnd == nullptr) {
            g_offer_state[i] = reopen ? OFFER_REOPEN : OFFER_DROPPED;
            continue;
        }
        size_t ws_index = w->workspace < MAX_WORKSPACES ? w->workspace : shown;
        bool   here     = ws_index == shown;
        if (float_rule(hwnd) || w->floating) { // A rule that floats it always wins
            restore_float(hwnd, w);
            if (!here) {
                put_away(hwnd, mon, ws_index, NO_ZONE, false);
            }
        } else if (w->zone != SESSION_NO_ZONE && (w->detached || IsIconic(hwnd))) {
            restore_detached(hwnd, mon, w->zone, ws_index, here); // Also if it was minimized meanwhile
        } else if (w->detached) {
            continue;
        } else if (w->zone == SESSION_NO_ZONE) {
            if (!here) { // A dialog of a window there, or a window that was not tiled
                put_away(hwnd, mon, ws_index, NO_ZONE, false);
            } else {
                continue; // Stays where it is
            }
        } else {
            if (!zones_is_manageable_window(hwnd) || IsWindowVisible(hwnd) == 0) {
                continue; // Excluded since, or hidden by its app
            }
            remember_original_rect(hwnd);
            WindowState *st = find_window_state(hwnd);
            if (st != nullptr) {
                st->detached = false;
            }
            if (here) {
                ZoneStack *z = &mon->zones[w->zone < mon->zone_count ? w->zone : mon->zone_count - 1];
                if (z->count >= MAX_STACK) {
                    continue; // Arranged as a new window
                }
                if (w->active || z->count == 0) {
                    z->active_idx = z->count;
                }
                z->windows[z->count++] = hwnd;
            } else {
                Workspace *ws = &mon->workspaces[ws_index];
                if (!ws->used) {
                    prepare_workspace(mon, ws_index);
                }
                size_t zone = w->zone < ws->zone_count ? w->zone : ws->zone_count - 1;
                put_away(hwnd, mon, ws_index, zone, w->active || !away_in_zone(mon, ws_index, zone));
                if (w->active) { // Only one in front
                    for (size_t a = 0; a + 1 < g_away_count; a++) {
                        if (g_away[a].workspace == ws_index && g_away[a].zone == zone && is_away_from(&g_away[a], mon)) {
                            g_away[a].active = false;
                        }
                    }
                }
            }
        }
        restore_title_bar_choice(hwnd, w);
        g_offer_state[i] = OFFER_USED;
        restored++;
    }

    // The window that had the focus on each workspace, if it is back there
    for (size_t i = 0; i < s->workspace_count; i++) {
        const SessionWorkspace *ws = &s->workspaces[i];
        if (ws->monitor != saved_index || ws->workspace >= MAX_WORKSPACES || ws->workspace == shown) {
            continue;
        }
        const AwayWindow *a = find_away((HWND)(uintptr_t)ws->focused);
        mon->workspaces[ws->workspace].focused =
            a != nullptr && a->workspace == ws->workspace && is_away_from(a, mon) ? a->hwnd : nullptr;
    }
    return restored;
}

// Puts the windows of the current desktop back before its layouts are applied: `targets` gets the layout of
// each monitor slot that the session knew. Returns how many windows went back.
static size_t restore_session_here(LayoutId targets[static MAX_MONITORS], bool has_target[static MAX_MONITORS],
                                   HMONITOR *selected_hmon, size_t *selected_zone) {
    *selected_hmon = nullptr;
    if (g_offer == nullptr || config_get()->restore_session == RESTORE_SESSION_OFF || !g_desktop_ready ||
        (g_virtual_desktops && g_active_desktop == nullptr)) {
        return 0;
    }
    const Session *s       = g_offer;
    bool           taken[SESSION_MAX_MONITORS] = {};
    size_t         restored = 0;
    for (size_t m = 0; m < g_monitor_count; m++) {
        MonitorZones *mon = &g_monitors[m];
        if (!mon->connected) {
            continue;
        }
        size_t found = SIZE_MAX;
        for (int by_name = 0; by_name < 2 && found == SIZE_MAX; by_name++) { // The ID, else the device name
            for (size_t i = 0; i < s->monitor_count && found == SIZE_MAX; i++) {
                const SessionMonitor *sm = &s->monitors[i];
                const wchar_t *saved = by_name ? sm->device_name : sm->monitor_id;
                const wchar_t *now   = by_name ? mon->device_name : mon->monitor_id;
                if (!taken[i] && !g_offer_monitor_done[i] && offer_is_here(sm) && saved[0] != L'\0' &&
                    _wcsicmp(saved, now) == 0) {
                    found = i;
                }
            }
        }
        if (found == SIZE_MAX) {
            continue;
        }
        taken[found] = true;
        size_t selected = SIZE_MAX;
        restored += restore_session_monitor(mon, found, &targets[m], &selected);
        has_target[m] = true;
        if (selected != SIZE_MAX) {
            *selected_hmon = mon->handle;
            *selected_zone = selected;
        }
    }

    // Everything of this desktop has had its chance; monitors that are not connected are arranged as before
    bool reopen = config_get()->restore_session == RESTORE_SESSION_REOPENED;
    for (size_t i = 0; i < s->monitor_count; i++) {
        if (!offer_is_here(&s->monitors[i])) {
            continue;
        }
        g_offer_monitor_done[i] = true;
        for (size_t k = 0; k < s->window_count; k++) {
            if (s->windows[k].monitor == i && g_offer_state[k] == OFFER_WAITING) {
                g_offer_state[k] = reopen && taken[i] ? OFFER_REOPEN : OFFER_DROPPED;
            }
        }
    }
    hide_away_windows(); // The journal is written before any of them is hidden
    return restored;
}

// A window that an app has opened again: back to where the session had the window it replaces. Returns
// true if it took care of it.
static bool reopen_from_session(HWND hwnd, bool *stacked) {
    *stacked = false;
    if (g_offer == nullptr || config_get()->restore_session != RESTORE_SESSION_REOPENED) {
        return false;
    }
    const Session *s = g_offer;
    if (GetTickCount64() > g_offer_until) {
        for (size_t i = 0; i < s->window_count; i++) {
            g_offer_state[i] = g_offer_state[i] == OFFER_REOPEN ? OFFER_DROPPED : g_offer_state[i];
        }
        return false;
    }
    bool waiting = false;
    for (size_t i = 0; i < s->window_count && !waiting; i++) {
        waiting = g_offer_state[i] == OFFER_REOPEN;
    }
    wchar_t process[64] = {}, class_name[64] = {}, aumid[128] = {}, title[128] = {};
    if (!waiting || !zones_get_process_name(hwnd, process, 64)) {
        return false;
    }
    GetClassNameW(hwnd, class_name, 64);
    window_aumid(hwnd, aumid, 128);
    GetWindowTextW(hwnd, title, 128);

    // Same app and kind of window; of several, the title decides, then the order they were in
    size_t best = SIZE_MAX;
    int    best_score = -1;
    for (size_t i = 0; i < s->window_count; i++) {
        const SessionWindow *w = &s->windows[i];
        if (g_offer_state[i] != OFFER_REOPEN || !offer_is_here(&s->monitors[w->monitor]) ||
            _wcsicmp(w->process, process) != 0 || wcscmp(w->class_name, class_name) != 0 ||
            _wcsicmp(w->aumid, aumid) != 0) {
            continue;
        }
        int score = 0;
        if (w->title[0] != L'\0' && title[0] != L'\0') {
            score = wcscmp(w->title, title) == 0                               ? 2
                  : wcsstr(w->title, title) != nullptr || wcsstr(title, w->title) != nullptr ? 1
                                                                               : 0;
        }
        if (score > best_score) {
            best       = i;
            best_score = score;
        }
    }
    if (best == SIZE_MAX) {
        return false;
    }
    g_offer_state[best] = OFFER_USED;
    const SessionWindow  *w  = &s->windows[best];
    const SessionMonitor *sm = &s->monitors[w->monitor];
    MonitorZones *mon = nullptr;
    for (int by_name = 0; by_name < 2 && mon == nullptr; by_name++) {
        for (size_t m = 0; m < g_monitor_count && mon == nullptr; m++) {
            const wchar_t *saved = by_name ? sm->device_name : sm->monitor_id;
            const wchar_t *now   = by_name ? g_monitors[m].device_name : g_monitors[m].monitor_id;
            if (g_monitors[m].connected && saved[0] != L'\0' && _wcsicmp(saved, now) == 0) {
                mon = &g_monitors[m];
            }
        }
    }
    if (mon == nullptr || mon->zone_count == 0 || float_rule(hwnd) || (w->zone == SESSION_NO_ZONE && !w->floating)) {
        return false; // Placed as any new window
    }
    restore_title_bar_choice(hwnd, w);
    if (w->floating) {
        restore_float(hwnd, w); // Where its app opened it
        return true;
    }
    size_t index = w->workspace < MAX_WORKSPACES ? w->workspace : mon->workspace;
    if (index == mon->workspace) {
        *stacked = zones_layout_is_dynamic(mon->layout)
                       ? tile_new_window(mon, hwnd)
                       : zones_add_window(mon->handle, w->zone < mon->zone_count ? w->zone : mon->zone_count - 1, hwnd);
        return true;
    }
    prepare_workspace(mon, index);
    Workspace *ws   = &mon->workspaces[index];
    size_t     zone = w->zone < ws->zone_count ? w->zone : ws->zone_count - 1;
    if (zones_layout_is_dynamic(ws->layout) && (ws->zone_count > 1 || away_in_zone(mon, index, 0))) {
        zone = open_away_tile(mon, index);
        zone = zone != NO_ZONE ? zone : ws->zone_count - 1;
    }
    remember_original_rect(hwnd);
    put_away(hwnd, mon, index, zone, !away_in_zone(mon, index, zone));
    hide_away_windows();
    return true;
}

void zones_shutdown(void) {
    restore_all_windows();
    for (size_t i = 0; i < g_win_state_count; i++) {
        if (g_win_states[i].made_topmost && IsWindow(g_win_states[i].hwnd)) {
            set_topmost(g_win_states[i].hwnd, false); // Nothing else could undo it
        }
    }
    while (g_desktops != nullptr) {
        DesktopState *next = g_desktops->next;
        free(g_desktops);
        g_desktops = next;
    }
    g_active_desktop = nullptr;
    g_desktop_ready = false;
    g_last_desktop_reconcile = 0;
    memset(g_monitors, 0, sizeof(g_monitors));
    g_monitor_count = 0;
    g_selected_hmon = nullptr;
    g_selected_zone_idx = 0;
    g_has_selection = false;
    g_empty_hmon = nullptr;
    g_away_count = 0;
    g_win_state_count = 0;
    g_title_bar_toggled = false;
    g_saved_layouts_loaded = false;
    g_saved_layout_count = 0;
    g_saved_override_count = 0;
    g_offer = nullptr; // What is left of it applies to a desktop state that is gone
    g_session_restored = 0;
}
