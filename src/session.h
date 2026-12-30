#ifndef WMSTACK_SESSION_H
#define WMSTACK_SESSION_H

// Where windows were, so that a restart of WMStack can put them back: %APPDATA%\wmstack\session.toml.
// zones.c fills a Session from its stacks and workspaces and puts one back; this file turns a Session
// into text and back, and decides when it is written.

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
#include <stdint.h>

constexpr uint32_t SESSION_VERSION        = 1;
constexpr size_t   SESSION_MAX_MONITORS   = 64;   // Monitors of all virtual desktops together
constexpr size_t   SESSION_MAX_WORKSPACES = 256;
constexpr size_t   SESSION_MAX_WINDOWS    = 1024; // As many as can be hidden (MAX_AWAY)
constexpr size_t   SESSION_MAX_ZONES      = 8;
constexpr size_t   SESSION_NO_ZONE        = SIZE_MAX;
constexpr UINT     SESSION_SAVE_DELAY_MS  = 2000;
constexpr size_t   SESSION_MAX_FILE_BYTES = 2u * 1024u * 1024u;

typedef struct {
    double x;
    double y;
    double w;
    double h;
} SessionRect;

// One monitor of one virtual desktop
typedef struct {
    bool    has_desktop; // False when virtual_desktops = false: the state is shared
    GUID    desktop;
    wchar_t monitor_id[256];
    wchar_t device_name[32];
    size_t  workspace; // The one that is shown, from 0
    bool    selected;  // It has the selected zone of its desktop
    size_t  selected_zone;
} SessionMonitor;

typedef struct {
    size_t      monitor; // Index in Session.monitors
    size_t      workspace;
    char        layout[64];
    size_t      zone_count;
    bool        has_rects; // Dynamic layouts only
    SessionRect rects[SESSION_MAX_ZONES];
    size_t      selected_zone;
    uint64_t    focused; // Window handle, 0 if none
} SessionWorkspace;

typedef enum SessionTitleBar : int {
    SESSION_TITLE_BAR_CONFIG = 0, // As the config says
    SESSION_TITLE_BAR_SHOWN  = 1, // Chosen with toggle_title_bar
    SESSION_TITLE_BAR_HIDDEN = 2,
} SessionTitleBar;

typedef struct {
    uint64_t        hwnd;
    uint32_t        pid;
    size_t          monitor;   // Index in Session.monitors
    size_t          workspace; // From 0
    size_t          zone;      // From 0, SESSION_NO_ZONE if it is not tiled
    size_t          position;  // In its stack, from 0
    bool            active;    // In front of its stack
    bool            floating;
    bool            detached;  // Minimized or hidden by its app; goes back to `zone` when shown
    bool            has_rect;
    RECT            rect;      // Of a floating window, where it was before it was tiled
    SessionTitleBar title_bar;
    wchar_t         class_name[64];
    wchar_t         process[64];
    wchar_t         aumid[128]; // Only with restore_session = "reopened"
    wchar_t         title[128]; // Only with restore_session = "reopened"
} SessionWindow;

typedef struct {
    size_t           monitor_count;
    SessionMonitor   monitors[SESSION_MAX_MONITORS];
    size_t           workspace_count;
    SessionWorkspace workspaces[SESSION_MAX_WORKSPACES];
    size_t           window_count;
    SessionWindow    windows[SESSION_MAX_WINDOWS];
} Session;

// Text of the file. Returns its length, or 0 if `cap` is too small.
size_t session_format(const Session *s, char *out, size_t cap);
// False, with `out` empty, if the text is not a complete session of this version
bool session_parse(const char *text, size_t len, Session *out);

// Reads the file and offers it to zones.c, which uses it in the next zones_apply_config(cfg, true) and on
// the first switch to each virtual desktop. Returns false if there is none to use.
bool session_load(void);
void session_note_change(void); // Something may have moved: the file is written about 2 s later
bool session_save_now(void);    // False if it could not be written
void session_finish(void);      // Writes once more before WMStack restores every window, then never again
void session_hold(void);        // After Restore All Windows: the file stays as it is, also when WMStack quits
bool session_forget(void);      // Deletes the file and writes none until session_save_now() or a restart
bool session_path(wchar_t *out, size_t cap);

#endif // WMSTACK_SESSION_H
