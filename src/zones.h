#ifndef WMSTACK_ZONES_H
#define WMSTACK_ZONES_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <stddef.h>

#include "config.h"
#include "session.h"

constexpr size_t MAX_MONITORS         = 16;
constexpr size_t MAX_ZONES_PER_LAYOUT = 8;
constexpr size_t MAX_STACK            = 32;
constexpr size_t MAX_LAYOUTS          = 18;
constexpr size_t MAX_WORKSPACES       = CONFIG_MAX_WORKSPACES;
constexpr LONG   UNIWINDOW_PADDING_PX = 20;

typedef enum LayoutId : int {
    LAYOUT_SPLIT_50_50      = 0,
    LAYOUT_COLUMNS_3        = 1,
    LAYOUT_MAIN_60_40_STACK = 2,
    LAYOUT_GRID_2X2         = 3,
    LAYOUT_UNIWINDOW        = 4,
    LAYOUT_MASTER_STACK     = 5,
    LAYOUT_BSP              = 6,
    LAYOUT_BUILTIN_COUNT    = 7
} LayoutId;

typedef struct {
    double x;
    double y;
    double w;
    double h;
    LONG   padding_px;
} Zone;

typedef struct {
    Zone   rect;
    HWND   windows[MAX_STACK];
    size_t count;
    size_t active_idx;
    bool   misplaced; // Dynamic layouts: the zone has changed since its window was placed
} ZoneStack;

// What a monitor remembers of a workspace while another one is shown. The windows are kept separately.
typedef struct {
    bool     used;
    LayoutId layout;
    size_t   zone_count;
    size_t   selected_zone;
    HWND     focused;
    Zone     rects[MAX_ZONES_PER_LAYOUT]; // For dynamic layouts, which have no fixed zones
} Workspace;

typedef struct {
    HMONITOR  handle;
    RECT      monitor_area;
    RECT      work_area;
    LayoutId  layout;
    size_t    zone_count;
    ZoneStack zones[MAX_ZONES_PER_LAYOUT];
    bool      connected;
    wchar_t   device_name[CCHDEVICENAME];
    wchar_t   monitor_id[256];
    bool      has_overrides[MAX_LAYOUTS];
    Zone      layout_overrides[MAX_LAYOUTS][MAX_ZONES_PER_LAYOUT];
    bool      needs_relayout; // Work area changed since the windows were last placed
    bool      has_parked;     // Stacks held while the monitor is unplugged
    ZoneStack parked[MAX_ZONES_PER_LAYOUT];
    ULONGLONG parked_tick;    // When it was unplugged
    size_t    workspace;      // The one that is shown, from 0. `layout` and `zones` belong to it.
    size_t    last_workspace;
    Workspace workspaces[MAX_WORKSPACES];
} MonitorZones;

void zones_init(void);
void zones_shutdown(void);
bool zones_sync_virtual_desktop(void);
bool zones_on_window_desktop_changed(HWND hwnd);
void zones_apply_config(const WMStackConfig *cfg, bool apply_default_to_existing);
void zones_arrange_existing_windows(HMONITOR target_hmon);
void zones_refresh_monitors(void);
void zones_on_display_changed(void); // Refresh, re-tile changed monitors, refill reconnected ones
void zones_add_internal_window(HWND hwnd);
void zones_remove_internal_window(HWND hwnd);

bool zones_is_manageable_window(HWND hwnd);
HMONITOR zones_get_target_monitor(HWND active_hwnd);
HMONITOR zones_get_focused_monitor(HWND active_hwnd); // Also of floating and other untiled windows
MonitorZones *zones_get_monitor(HMONITOR hmon);
size_t zones_get_monitor_slot_count(void);
MonitorZones *zones_get_monitor_at(size_t index);
size_t zones_get_connected_monitor_count(void);
size_t zones_get_layout_count(void);
size_t zones_get_layout_zones(LayoutId layout, Zone out[MAX_ZONES_PER_LAYOUT]); // As defined, without resizing

const wchar_t *zones_layout_name(LayoutId layout);
bool zones_layout_is_dynamic(LayoutId layout); // Its zones, and their numbers, change with the windows
bool zones_find_layout(const char *name, LayoutId *out); // By its name in wmstack.toml or on screen
LayoutId zones_get_layout(HMONITOR hmon);
LayoutId zones_set_layout(HMONITOR hmon, LayoutId layout);
RECT zones_compute_pixel_rect(RECT work_area, Zone zone);
bool zones_hit_test(HMONITOR hmon, POINT pt_screen, size_t *out_zone_idx);

bool zones_snap_window(HWND hwnd, HMONITOR hmon, Zone zone);
bool zones_add_window(HMONITOR hmon, size_t zone_idx, HWND hwnd);
bool zones_move_window_direction(HWND hwnd, int dx, int dy);
void zones_select_direction(int dx, int dy);
void zones_toggle_float(HWND hwnd);
void zones_toggle_fullscreen(HWND hwnd);
bool zones_resize_zone(HMONITOR hmon, int dx, int dy, bool grow);
void zones_reset_layout(HMONITOR hmon);

// Moves a dividing line and every zone edge on it. Returns false if nothing could move.
bool zones_move_split(Zone *zones, size_t count, bool horizontal, double line, double delta, bool *changed);

// Resizing a tiled window with the mouse: its neighbors follow while it is dragged
constexpr unsigned EDGE_LEFT = 1, EDGE_TOP = 2, EDGE_RIGHT = 4, EDGE_BOTTOM = 8;
void zones_begin_edge_drag(HWND hwnd);
bool zones_drag_edges(HWND hwnd, unsigned edges, RECT frame); // `frame`: visible bounds of the window
void zones_finish_edge_drag(HWND hwnd);                       // Fits the window and saves the sizes

bool zones_is_floating(HWND hwnd);
void zones_float_in_place(HWND hwnd);
bool zones_drop_window(HMONITOR hmon, size_t zone_idx, HWND hwnd); // Like zones_add_window, also un-floats

bool zones_swap_direction(int dx, int dy); // Exchange the selected zone's windows with its neighbor's
bool zones_focus_last(void);               // Back to the previously focused tiled window
bool zones_activate_window(HWND hwnd);     // Bring a window to the front of its stack and focus it
bool zones_set_layout_by_name(HMONITOR hmon, const char *name);

// Commands for any app window on the current desktop, tiled or not. They return nullptr, or why
// nothing was done.
const char *zones_close_window(HWND hwnd);
const char *zones_minimize_window(HWND hwnd);
const char *zones_toggle_maximize(HWND hwnd);
const char *zones_toggle_always_on_top(HWND hwnd); // Undone when WMStack quits
const char *zones_toggle_title_bar(HWND hwnd);     // Hidden only while the window is tiled
const char *zones_send_to_monitor(HWND hwnd, HMONITOR hmon); // Tiled windows go to where there is most room
HMONITOR    zones_neighbor_monitor(HMONITOR hmon, int delta); // The next (1) or previous (-1) one, by number

// Workspaces: each monitor has its own, numbered from 0 here and from 1 for the user. Tiled and floating
// windows belong to one; windows WMStack does not manage stay visible on all of them. These return
// nullptr, or why nothing was done.
const char *zones_show_workspace(HMONITOR hmon, size_t index);
const char *zones_send_to_workspace(HWND hwnd, size_t index); // Of its monitor, without going there
size_t zones_neighbor_workspace(HMONITOR hmon, int delta);    // The next (1) or previous (-1) with windows
bool   zones_workspace_in_use(const MonitorZones *mon, size_t index); // Shown, or has windows
bool   zones_shows_empty_workspace(HMONITOR hmon);

typedef struct {
    HWND     hwnd;
    HMONITOR hmon;
    size_t   zone_idx; // If tiled
    size_t   workspace;
    bool     on_all_workspaces;
    bool     tiled;
    bool     floating;
    bool     fullscreen;
    bool     title_bar_hidden;
} WindowInfo;

// The app windows on the current desktop, including those hidden in stacks and on other workspaces, from
// top to bottom
size_t zones_list_windows(WindowInfo *out, size_t cap);
bool   zones_get_process_name(HWND hwnd, wchar_t *out_name, size_t out_cap); // Such as notepad.exe

// Hides and shows title bars after windows were tiled, floated or maximized. Returns true if any changed.
bool zones_sync_title_bars(void);

bool zones_get_selected_zone(HMONITOR *out_hmon, size_t *out_zone_idx, RECT *out_rect);
HWND zones_get_selected_window(void);
void zones_set_selected_zone(HMONITOR hmon, size_t zone_idx);

bool zones_find_window(
    HWND hwnd,
    HMONITOR *out_hmon,
    size_t *out_zone_idx,
    size_t *out_stack_idx
);

bool zones_cycle_stack(HMONITOR hmon, size_t zone_idx, int delta);
bool zones_cycle_active_stack(HWND active_hwnd, int delta);
LayoutId zones_cycle_layout(HMONITOR hmon);

void zones_on_window_destroyed(HWND hwnd);
void zones_on_window_foreground(HWND hwnd);
bool zones_on_window_shown(HWND hwnd);
bool zones_tracks_window(HWND hwnd);     // Cheap: in a stack on any desktop, no desktop queries
bool zones_on_window_hidden(HWND hwnd);  // The app hid it (e.g. closed to the tray)
bool zones_process_minimized(void);      // Call once a burst of minimize events has settled
bool zones_on_window_restored(HWND hwnd); // Un-minimized; returns true if it joined a stack

// Maximized or fullscreen instead of sitting in its zone
bool zones_window_overrides_zone(HWND hwnd, const MonitorZones *mon, size_t zone_idx);

void restore_all_windows(void);

// Session restore. session.c reads and writes the file; these turn the stacks into a Session and back.
// The offered session is used by the next zones_apply_config(cfg, true) for the current virtual desktop and
// on the first switch to each other one. `session` must stay valid until zones_shutdown().
void   zones_session_offer(const Session *session);
bool   zones_session_capture(Session *out, bool with_titles); // False if the state cannot be known now
size_t zones_session_restored(void);                          // Windows put back since the offer

// Show windows that a previous WMStack process hid but never restored (it was killed or lost
// power). Reads and deletes %APPDATA%\wmstack\hidden-windows.bin. Returns how many were shown.
// Call only after the single-instance check, before any window is arranged.
size_t zones_recover_orphaned_windows(void);

#endif // WMSTACK_ZONES_H
