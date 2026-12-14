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
    ACTION_SNAP_ZONE_8  = 19,
    ACTION_QUIT         = 20,
    ACTION_COUNT        = 21
} HotkeyAction;

static_assert(ACTION_SNAP_ZONE_8 - ACTION_SNAP_ZONE_1 + 1 == CONFIG_MAX_ZONES,
              "one snap_zone_N action per zone");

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
} ConfigCustomLayout;

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} ConfigColor;

typedef struct {
    bool        enabled;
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
    LONG              zone_gap_px;
    ConfigEdgePadding edge_padding;
} ConfigSpacing;

typedef struct {
    wchar_t               config_path[MAX_PATH];
    char                  default_layout[64];
    bool                  override_windows_snap;
    bool                  virtual_desktops;
    bool                  auto_arrange;
    LONG                  uniwindow_padding_px;
    UINT                  drag_modifier_vk;
    UINT                  overlay_flash_ms;
    int                   overlay_card_margin_px;
    ConfigColor           inactive_fill;
    ConfigColor           inactive_border;
    ConfigColor           active_fill;
    ConfigColor           active_border;
    ConfigSpacing         spacing;
    ConfigSelectionBorder selection_border;
    ConfigExclusions      exclusions;
    KeyChord              keybindings[ACTION_COUNT];
    size_t                custom_layout_count;
    ConfigCustomLayout    custom_layouts[CONFIG_MAX_CUSTOM_LAYOUTS];
} WMStackConfig;

void config_set_defaults(WMStackConfig *cfg);
bool config_parse_keychord(const char *str, KeyChord *out_chord);
const char *config_action_name(HotkeyAction action); // TOML key, e.g. "cycle_layout"
bool config_load(const wchar_t *explicit_path, WMStackConfig *out_cfg, char *err_buf, size_t err_cap);

const WMStackConfig *config_get(void);
void config_set_current(const WMStackConfig *cfg);
const wchar_t *config_get_path(void);

#endif // WMSTACK_CONFIG_H
