#ifndef WMSTACK_CONFIG_H
#define WMSTACK_CONFIG_H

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

constexpr size_t CONFIG_MAX_CUSTOM_LAYOUTS = 11;
constexpr size_t CONFIG_MAX_ZONES          = 8;
constexpr size_t CONFIG_MAX_EXCLUSIONS     = 64;
constexpr size_t CONFIG_EXCLUSION_LEN      = 128;
constexpr size_t CONFIG_MAX_RULES          = 64;
constexpr size_t CONFIG_MAX_WORKSPACES     = 9; // Per monitor

typedef enum HotkeyAction : int {
    ACTION_NONE         = 0,
    ACTION_MOVE_LEFT    = 1,
    ACTION_MOVE_RIGHT   = 2,
    ACTION_MOVE_UP      = 3,
    ACTION_MOVE_DOWN    = 4,
    ACTION_SELECT_LEFT  = 5,
    ACTION_SELECT_RIGHT = 6,
    ACTION_SELECT_UP    = 7,
    ACTION_SELECT_DOWN  = 8,
    ACTION_CYCLE_PREV   = 9,
    ACTION_CYCLE_NEXT   = 10,
    ACTION_CYCLE_LAYOUT = 11,
    ACTION_SNAP_ZONE_1  = 12,
    ACTION_SNAP_ZONE_2  = 13,
    ACTION_SNAP_ZONE_3  = 14,
    ACTION_SNAP_ZONE_4  = 15,
    ACTION_SNAP_ZONE_5  = 16,
    ACTION_SNAP_ZONE_6  = 17,
    ACTION_SNAP_ZONE_7  = 18,
    ACTION_SNAP_ZONE_8       = 19,
    ACTION_TOGGLE_FLOAT      = 20,
    ACTION_TOGGLE_FULLSCREEN = 21,
    ACTION_GROW_LEFT         = 22,
    ACTION_GROW_RIGHT        = 23,
    ACTION_GROW_UP           = 24,
    ACTION_GROW_DOWN         = 25,
    ACTION_SHRINK_LEFT       = 26,
    ACTION_SHRINK_RIGHT      = 27,
    ACTION_SHRINK_UP         = 28,
    ACTION_SHRINK_DOWN       = 29,
    ACTION_RESET_LAYOUT      = 30,
    ACTION_QUIT              = 31,
    ACTION_SWAP_LEFT         = 32,
    ACTION_SWAP_RIGHT        = 33,
    ACTION_SWAP_UP           = 34,
    ACTION_SWAP_DOWN         = 35,
    ACTION_LAST_WINDOW       = 36,
    ACTION_STACK_PICKER      = 37,
    ACTION_EDIT_LAYOUT       = 38,
    ACTION_CLOSE_WINDOW         = 39,
    ACTION_MINIMIZE_WINDOW      = 40,
    ACTION_TOGGLE_MAXIMIZE      = 41,
    ACTION_TOGGLE_ALWAYS_ON_TOP = 42,
    ACTION_SEND_TO_NEXT_MONITOR = 43,
    ACTION_SEND_TO_PREV_MONITOR = 44,
    ACTION_TOGGLE_TITLE_BAR     = 45,
    ACTION_WORKSPACE_1          = 46, // Followed by those of the other workspaces
    ACTION_WORKSPACE_9          = 54,
    ACTION_SEND_TO_WORKSPACE_1  = 55,
    ACTION_SEND_TO_WORKSPACE_9  = 63,
    ACTION_NEXT_WORKSPACE       = 64,
    ACTION_PREV_WORKSPACE       = 65,
    ACTION_LAST_WORKSPACE       = 66,
    ACTION_SETTINGS             = 67,
    ACTION_COUNT                = 68
} HotkeyAction;

static_assert(ACTION_SNAP_ZONE_8 - ACTION_SNAP_ZONE_1 + 1 == CONFIG_MAX_ZONES,
              "one snap_zone_N action per zone");
static_assert(ACTION_WORKSPACE_9 - ACTION_WORKSPACE_1 + 1 == CONFIG_MAX_WORKSPACES &&
                  ACTION_SEND_TO_WORKSPACE_9 - ACTION_SEND_TO_WORKSPACE_1 + 1 == CONFIG_MAX_WORKSPACES,
              "one workspace_N and one send_to_workspace_N action per workspace");

typedef struct {
    UINT modifiers; // Bitmask of MOD_WIN | MOD_ALT | MOD_CONTROL | MOD_SHIFT
    UINT vk;        // Win32 virtual key code
    bool bound;
} KeyChord;

typedef struct {
    double x;
    double y;
    double w;
    double h;
    LONG   padding_px;
} ConfigZone;

typedef struct {
    wchar_t    name[64];
    size_t     zone_count;
    ConfigZone zones[CONFIG_MAX_ZONES];
    int        entry; // Its place among the [[layouts]] of the file, from 0
} ConfigCustomLayout;

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} ConfigColor;

typedef enum StackIndicatorStyle : int {
    STACK_STYLE_PILL  = 0,
    STACK_STYLE_BADGE = 0, // Alias for subtle pill style
    STACK_STYLE_TABS  = 1,
} StackIndicatorStyle;

typedef enum StackIndicatorPos : int {
    STACK_POS_LEFT         = 0,
    STACK_POS_RIGHT        = 1,
    STACK_POS_TOP_RIGHT    = 2,
    STACK_POS_TOP_LEFT     = 3,
    STACK_POS_BOTTOM_RIGHT = 4,
    STACK_POS_BOTTOM_LEFT  = 5,
} StackIndicatorPos;

// What happens to a tiled window that is dragged and dropped without the drag modifier
typedef enum DragRelease : int {
    DRAG_RELEASE_SNAP_BACK = 0,
    DRAG_RELEASE_FLOAT     = 1,
    DRAG_RELEASE_IGNORE    = 2,
} DragRelease;

// What WMStack puts back when it starts (%APPDATA%\wmstack\session.toml)
typedef enum RestoreSession : int {
    RESTORE_SESSION_OFF      = 0, // Windows are arranged by their order on screen, as before 0.6.0
    RESTORE_SESSION_RUNNING  = 1, // Windows that are still open go back to their zones, stacks and workspaces
    RESTORE_SESSION_REOPENED = 2, // Also windows that apps open again after a sign-out or restart
} RestoreSession;

constexpr UINT CONFIG_MAX_RESTORE_WAIT_S = 600;

typedef struct {
    bool                enabled;
    bool                autohide; // Fade out after a moment; otherwise stay on the selected zone
    StackIndicatorStyle style;
    StackIndicatorPos   position;
} ConfigStackIndicator;

typedef struct {
    bool        enabled;
    bool        autohide; // Show only after a WMStack action or focus change, then fade out
    int         thickness_px;
    bool        use_accent_color;
    ConfigColor custom_color;
    uint8_t     alpha;
} ConfigSelectionBorder;

typedef struct {
    bool    exclude_dialogs;
    size_t  process_count;
    wchar_t processes[CONFIG_MAX_EXCLUSIONS][CONFIG_EXCLUSION_LEN];
    size_t  class_count;
    wchar_t classes[CONFIG_MAX_EXCLUSIONS][CONFIG_EXCLUSION_LEN];
    size_t  title_count;
    wchar_t titles[CONFIG_MAX_EXCLUSIONS][CONFIG_EXCLUSION_LEN];
} ConfigExclusions;

typedef struct {
    double value;
    bool   is_percent;
    bool   specified;
} ConfigEdgePadding;

typedef struct {
    wchar_t process[CONFIG_EXCLUSION_LEN];
    wchar_t window_class[CONFIG_EXCLUSION_LEN];
    wchar_t title[CONFIG_EXCLUSION_LEN];
    int     zone;    // 1-based, 0 = unspecified
    int     monitor; // 1-based, 0 = unspecified
    char    layout[64];
    bool    float_window;
    bool    has_float;
    bool    hide_title_bar;
    bool    has_hide_title_bar;
    int     entry; // Its place among the [[rules]] of the file, from 0
} ConfigRule;

typedef struct {
    LONG              zone_gap_px;
    ConfigEdgePadding edge_padding;
} ConfigSpacing;

typedef struct {
    wchar_t               config_path[MAX_PATH];
    char                  default_layout[64];
    bool                  override_windows_snap;
    bool                  virtual_desktops;
    bool                  auto_arrange;
    bool                  watch_config;
    bool                  remember_layouts;
    RestoreSession        restore_session;
    UINT                  restore_session_wait_s; // How long reopened windows are waited for
    bool                  auto_tile_new;
    bool                  animations;
    int                   corner_radius; // 96-DPI pixels; -1 matches the Windows version
    LONG                  uniwindow_padding_px;
    double                resize_step;
    UINT                  drag_modifier_vk;
    DragRelease           drag_release;
    bool                  stack_behind; // Keep stacked windows behind the active one instead of hiding them
    bool                  hide_title_bars; // Of tiled windows; a rule can say otherwise for an app
    bool                  focus_follows_mouse;
    UINT                  focus_follows_mouse_delay_ms;
    UINT                  overlay_flash_ms;
    int                   overlay_card_margin_px;
    ConfigColor           inactive_fill;
    ConfigColor           inactive_border;
    ConfigColor           active_fill;
    ConfigColor           active_border;
    bool                  active_fill_accent;   // Use the Windows accent color instead of the RGB above
    bool                  active_border_accent; // Same, lightened
    ConfigSpacing         spacing;
    ConfigSelectionBorder selection_border;
    ConfigStackIndicator  stack_indicator;
    ConfigExclusions      exclusions;
    KeyChord              keybindings[ACTION_COUNT];
    size_t                custom_layout_count;
    ConfigCustomLayout    custom_layouts[CONFIG_MAX_CUSTOM_LAYOUTS];
    size_t                rule_count;
    ConfigRule            rules[CONFIG_MAX_RULES];
    uint64_t              file_hash; // Of the text it was read from
    size_t                diagnostic_count; // Unknown keys and unusable values found in the file
    char                  diagnostics[400]; // The first few, readable
} WMStackConfig;

typedef enum {
    KEY_BOOL,
    KEY_INT,
    KEY_NUMBER,
    KEY_TEXT,
    KEY_CHOICE,
    KEY_COLOR,
    KEY_COLOR_OR_ACCENT,
    KEY_LIST,
    KEY_PADDING,
    KEY_RADIUS,
    KEY_SESSION, // One of the choices, or true or false
} KeyKind;

typedef struct {
    const char *path;
    KeyKind     kind;
    double      min;
    double      max;
    const char *choices; // Separated by |
} KnownKey;

// Every setting except [keybindings], [[layouts]] and [[rules]]
const KnownKey *config_known_key(size_t index); // nullptr after the last one
const KnownKey *config_find_key(const char *path);

// A setting as the user would type it, without quotes, e.g. "8", "true" or "#141A24". Not for lists.
void config_value_text(const WMStackConfig *cfg, const char *path, char *out, size_t cap);
// The same text as TOML. False, with a reason, if the setting does not take it.
bool config_value_toml(const char *path, const char *text, char *out, size_t cap, char *err_buf, size_t err_cap);
void config_quote(const char *text, char *out, size_t cap); // As a TOML string

void config_set_defaults(WMStackConfig *cfg);
bool config_parse_keychord(const char *str, KeyChord *out_chord);
// "none" if it is not bound. False if the key has no name in wmstack.toml.
bool config_format_keychord(KeyChord chord, char *out, size_t cap);
const char *config_action_name(HotkeyAction action); // TOML key, e.g. "cycle_layout"

// Keeps only the conflicts the user has not been told about yet and remembers them in
// %APPDATA%\wmstack\shortcut-conflicts.txt. Returns whether any are left.
bool config_keep_new_conflicts(const WMStackConfig *cfg, bool conflicts[static ACTION_COUNT]);
bool config_load(const wchar_t *explicit_path, WMStackConfig *out_cfg, char *err_buf, size_t err_cap);

// Adds a [[layouts]] entry to the end of the config file under a new name, which is stored in
// `layout`. The rest of the file is left alone; nothing is written if the result would not parse.
bool config_append_layout(ConfigCustomLayout *layout, char *err_buf, size_t err_cap);

const WMStackConfig *config_get(void);
void config_set_current(const WMStackConfig *cfg);
const wchar_t *config_get_path(void);

#endif // WMSTACK_CONFIG_H
