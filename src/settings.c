#include "settings.h"
#include "config_edit.h"
#include "editor.h"
#include "hooks.h"
#include "icons.h"
#include "motion.h"
#include "overlay.h"
#include "panel.h"
#include "resource.h"
#include "settings_table.h"
#include "style.h"
#include "tray.h"

#include <dwmapi.h>
#include <math.h>
#include <shellscalingapi.h>
#include <stdio.h>
#include <string.h>
#include <windowsx.h>

static const wchar_t *SETTINGS_CLASS_NAME = L"WMStackSettingsClass";
constexpr UINT     WM_EDIT_LEFT    = WM_APP + 0x70; // The text field lost the focus
constexpr UINT_PTR IDT_SAVE        = 1;
constexpr UINT     SAVE_DELAY_MS   = 250; // Saving moves windows, so wait for the last click of a series
constexpr UINT     SWITCH_DELAY_MS = 150; // Until the switch has moved
constexpr UINT     LAYOUT_DELAY_MS = 420; // Until the preview has settled
constexpr int      NAV_W = 180, FOOTER_H = 40, CONTROL_W = 190, RESET_W = 72, SWITCH_W = 44, SWITCH_H = 22;
constexpr int      ICON = 16, NAV_ICON = 22;
constexpr size_t   MAX_ITEMS = 320;

typedef enum {
    ITEM_HEADING,
    ITEM_NOTE,
    ITEM_PREVIEW,
    ITEM_TILE,       // index: the layout
    ITEM_SETTING,
    ITEM_OWN_LAYOUT, // index: among the custom layouts
    ITEM_NEW_LAYOUT,
    ITEM_SHORTCUT,   // index: the action
    ITEM_RULE,       // index: the rule; the one after the last is not saved yet
    ITEM_RULE_FIELD,
    ITEM_RULE_ADD,
    ITEM_ENTRY,      // index: in a list
    ITEM_ENTRY_ADD,
} ItemKind;

typedef enum { RULE_PROCESS, RULE_CLASS, RULE_TITLE, RULE_ZONE, RULE_MONITOR, RULE_LAYOUT, RULE_FLOAT, RULE_BAR, RULE_REMOVE, RULE_FIELDS } RuleField;

typedef struct {
    ItemKind       kind;
    RECT           rc; // Before scrolling
    const Setting *setting;
    int            index;
    int            field;
    const wchar_t *text;
} Item;

typedef enum { CONTROL_NONE, CONTROL_SWITCH, CONTROL_MENU, CONTROL_NUMBER, CONTROL_FIELD, CONTROL_COLOR, CONTROL_BUTTON, CONTROL_SHORTCUT } Control;
typedef enum { PART_NONE, PART_BODY, PART_MINUS, PART_PLUS, PART_RESET } Part;

typedef struct {
    COLORREF back, nav, text, dim, plate, field, shape, error;
    bool     contrast;
} Theme;

typedef struct {
    uint32_t *pixels;
    int       width, height;
    RECT      clip;
} Canvas;

typedef struct {
    Spring edge[4]; // Left, top, right, bottom, in pixels of the preview
    bool   used;
    bool   leaving; // Shrinks into the zone that takes its place
} PreviewZone;

static struct {
    HWND         hwnd;
    HWND         previous; // Had the focus before
    HWND         edit;
    Item         edited;
    UINT         dpi;
    HMONITOR     monitor;    // The one that the preview is about
    HFONT        font, bold, small;
    SettingsPage page;
    Item         items[MAX_ITEMS];
    size_t       count;
    int          focus;      // -1: the list of pages
    bool         show_focus; // Once the keyboard is used
    int          hover;      // Item, or -1
    Part         hover_part;
    int          hover_page;
    int          scroll, content_h;
    char         pending_path[64]; // Changed on screen, not in the file yet
    char         pending_text[128];
    int          capturing;  // Action that waits for its shortcut, or 0
    Item         confirming; // Remove was clicked once
    bool         confirm;
    int          open_rule;  // -1: none
    bool         has_draft;
    ConfigRule   draft;
    wchar_t      message[256];
    bool         is_error;
    wchar_t      file_error[256];
    Spring       nav_y, ring_x, ring_y, knob;
    char         knob_path[64];
    PreviewZone  zones[MAX_ZONES_PER_LAYOUT];
    bool         animating;
    double       last_step;
} g = {};
static SettingsPage g_last_page = PAGE_LAYOUTS;
static void       (*g_reload)(void) = nullptr;

static const wchar_t *const PAGE_NAMES[PAGE_COUNT] = {
    L"Layouts", L"Windows", L"Mouse", L"Appearance", L"Shortcuts", L"Rules", L"Exclusions",
};
static const char *const PAGE_ICONS[PAGE_COUNT] = {
    "cell_layout", "window", "input-mouse-click-left", "format-fill-color", "configure-shortcuts", "dialog-filters", "dialog-cancel",
};

static int px(int dip) {
    return MulDiv(dip, (int)g.dpi, 96);
}

static void invalidate(void) {
    if (g.hwnd != nullptr) {
        InvalidateRect(g.hwnd, nullptr, FALSE);
    }
}

static void widen(const char *text, wchar_t *out, int cap) {
    out[0] = L'\0';
    MultiByteToWideChar(CP_UTF8, 0, text, -1, out, cap);
    out[cap - 1] = L'\0';
}

static void narrow(const wchar_t *text, char *out, int cap) {
    out[0] = '\0';
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out, cap, nullptr, nullptr);
    out[cap - 1] = '\0';
}

static void say(const char *text, bool is_error) {
    widen(text, g.message, 256);
    g.is_error = is_error;
    invalidate();
}

// ---------------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------------

static void value_of(const char *path, char *out, size_t cap) {
    if (strcmp(g.pending_path, path) == 0) {
        snprintf(out, cap, "%s", g.pending_text);
    } else {
        config_value_text(config_get(), path, out, cap);
    }
}

static const WMStackConfig *defaults(void) {
    static WMStackConfig cfg;
    static bool          ready = false;
    if (!ready) {
        config_set_defaults(&cfg);
        ready = true;
    }
    return &cfg;
}

static LayoutId chosen_layout(void) {
    char     name[128] = {};
    LayoutId layout    = LAYOUT_SPLIT_50_50;
    value_of("general.default_layout", name, sizeof(name));
    zones_find_layout(name, &layout);
    return layout;
}

static void layout_config_name(LayoutId layout, char *out, int cap) {
    static const char *const BUILTIN[LAYOUT_BUILTIN_COUNT] = {
        "split_50_50", "columns_3", "main_60_40", "grid_2x2", "uniwindow", "master_stack", "bsp",
    };
    if (layout >= 0 && layout < LAYOUT_BUILTIN_COUNT) {
        snprintf(out, (size_t)cap, "%s", BUILTIN[layout]);
    } else {
        narrow(zones_layout_name(layout), out, cap);
    }
}

static wchar_t (*list_of(WMStackConfig *cfg, const char *path, size_t **count))[CONFIG_EXCLUSION_LEN] {
    ConfigExclusions *e = &cfg->exclusions;
    if (strcmp(path, "exclusions.processes") == 0) {
        *count = &e->process_count;
        return e->processes;
    }
    if (strcmp(path, "exclusions.classes") == 0) {
        *count = &e->class_count;
        return e->classes;
    }
    *count = &e->title_count;
    return e->titles;
}

static ConfigRule rule_at(int index) {
    const WMStackConfig *cfg = config_get();
    return index >= 0 && (size_t)index < cfg->rule_count ? cfg->rules[index] : g.draft;
}

static Control control_of(const Item *item) {
    switch (item->kind) {
        case ITEM_SETTING: {
            const KnownKey *key = config_find_key(item->setting->path);
            if (item->setting->choices != nullptr) return CONTROL_MENU;
            switch (key->kind) {
                case KEY_BOOL:            return CONTROL_SWITCH;
                case KEY_INT:
                case KEY_NUMBER:          return CONTROL_NUMBER;
                case KEY_COLOR:
                case KEY_COLOR_OR_ACCENT: return CONTROL_COLOR;
                default:                  return CONTROL_FIELD;
            }
        }
        case ITEM_SHORTCUT:   return CONTROL_SHORTCUT;
        case ITEM_OWN_LAYOUT:
        case ITEM_ENTRY:      return CONTROL_BUTTON;
        case ITEM_ENTRY_ADD:  return CONTROL_FIELD;
        case ITEM_RULE_FIELD:
            return item->field <= RULE_TITLE ? CONTROL_FIELD : item->field == RULE_REMOVE ? CONTROL_BUTTON : CONTROL_MENU;
        default:              return CONTROL_NONE;
    }
}

static bool can_focus(const Item *item) {
    return item->kind != ITEM_HEADING && item->kind != ITEM_NOTE && item->kind != ITEM_PREVIEW;
}

static bool same_item(const Item *a, const Item *b) {
    return a->kind == b->kind && a->setting == b->setting && a->index == b->index && a->field == b->field;
}

static bool is_default(const Item *item) {
    if (item->kind == ITEM_SHORTCUT) {
        KeyChord now = config_get()->keybindings[item->index], then = defaults()->keybindings[item->index];
        return now.bound == then.bound && (!now.bound || (now.vk == then.vk && now.modifiers == then.modifiers));
    }
    if (item->kind != ITEM_SETTING) {
        return true;
    }
    char now[128] = {}, then[128] = {};
    value_of(item->setting->path, now, sizeof(now));
    config_value_text(defaults(), item->setting->path, then, sizeof(then));
    return _stricmp(now, then) == 0;
}

// The label for `value` in value=Label|value=Label
static void choice_label(const char *choices, const char *value, wchar_t *out, int cap) {
    size_t len = strlen(value);
    widen(value, out, cap);
    for (const char *c = choices; c != nullptr; c = strchr(c, '|') != nullptr ? strchr(c, '|') + 1 : nullptr) {
        if (strncmp(c, value, len) == 0 && c[len] == '=') {
            char label[64] = {};
            snprintf(label, sizeof(label), "%.*s", (int)strcspn(c + len + 1, "|"), c + len + 1);
            widen(label, out, cap);
            return;
        }
    }
}

static void control_text(const Item *item, wchar_t *out, int cap) {
    char text[256] = {};
    out[0] = L'\0';
    if (item->kind == ITEM_SETTING) {
        value_of(item->setting->path, text, sizeof(text));
        if (item->setting->choices != nullptr) {
            choice_label(item->setting->choices, text, out, cap);
        } else if (_stricmp(text, "accent") == 0) {
            wcsncpy(out, L"Windows accent", (size_t)cap - 1);
        } else {
            widen(text, out, cap);
        }
    } else if (item->kind == ITEM_SHORTCUT) {
        KeyChord chord = config_get()->keybindings[item->index];
        config_format_keychord(chord, text, sizeof(text));
        widen(g.capturing == item->index ? "Press the keys..." : chord.bound ? text : "None", out, cap);
    } else if (item->kind == ITEM_OWN_LAYOUT || item->kind == ITEM_ENTRY || (item->kind == ITEM_RULE_FIELD && item->field == RULE_REMOVE)) {
        widen(g.confirm && same_item(item, &g.confirming) ? "Remove: click again" : "Remove", out, cap);
    } else if (item->kind == ITEM_RULE_FIELD) {
        ConfigRule rule = rule_at(item->index);
        switch (item->field) {
            case RULE_PROCESS: wcsncpy(out, rule.process, (size_t)cap - 1); break;
            case RULE_CLASS:   wcsncpy(out, rule.window_class, (size_t)cap - 1); break;
            case RULE_TITLE:   wcsncpy(out, rule.title, (size_t)cap - 1); break;
            case RULE_ZONE:    rule.zone > 0 ? swprintf(out, (size_t)cap, L"Zone %d", rule.zone) : swprintf(out, (size_t)cap, L"Any"); break;
            case RULE_MONITOR: rule.monitor > 0 ? swprintf(out, (size_t)cap, L"Monitor %d", rule.monitor) : swprintf(out, (size_t)cap, L"Any"); break;
            case RULE_LAYOUT: {
                LayoutId layout = LAYOUT_SPLIT_50_50;
                if (rule.layout[0] == '\0') {
                    wcsncpy(out, L"Do not switch", (size_t)cap - 1);
                } else if (zones_find_layout(rule.layout, &layout)) {
                    wcsncpy(out, zones_layout_name(layout), (size_t)cap - 1);
                } else {
                    widen(rule.layout, out, cap);
                }
                break;
            }
            case RULE_FLOAT: wcsncpy(out, !rule.has_float ? L"Not set" : rule.float_window ? L"Yes" : L"No", (size_t)cap - 1); break;
            case RULE_BAR:   wcsncpy(out, !rule.has_hide_title_bar ? L"Not set" : rule.hide_title_bar ? L"Yes" : L"No", (size_t)cap - 1); break;
            default: break;
        }
    }
    out[cap - 1] = L'\0';
}

static void label_of(const Item *item, wchar_t *label, wchar_t *help, int cap) {
    static const wchar_t *const RULE_LABELS[RULE_FIELDS][2] = {
        { L"Program", L"File name, such as Code.exe (process)" },
        { L"Window class", L"Such as ConsoleWindowClass (class)" },
        { L"Title contains", L"Part of the window title (title)" },
        { L"Zone", L"Layouts that make room by themselves ignore it. (zone)" },
        { L"Monitor", L"Where new windows go. (monitor)" },
        { L"Layout", L"Switch the monitor to it when a new window opens. (layout)" },
        { L"Never tile", L"Let the window float. (float)" },
        { L"Hide title bar", L"Instead of what the Windows page says. (hide_title_bar)" },
        { L"Remove this rule", L"" },
    };
    label[0] = help[0] = L'\0';
    const WMStackConfig *cfg = config_get();
    switch (item->kind) {
        case ITEM_HEADING:
        case ITEM_NOTE:
            swprintf(label, (size_t)cap, L"%ls", item->text);
            break;
        case ITEM_SETTING:
        case ITEM_ENTRY_ADD: // The name in the file last, for those who edit it
            swprintf(label, (size_t)cap, L"%ls", item->setting->label);
            swprintf(help, (size_t)cap, L"%ls (%hs)", item->setting->help, strchr(item->setting->path, '.') + 1);
            break;
        case ITEM_SHORTCUT:
            swprintf(label, (size_t)cap, L"%ls", ACTION_LABELS[item->index]);
            swprintf(help, (size_t)cap, L"%hs", config_action_name((HotkeyAction)item->index));
            break;
        case ITEM_OWN_LAYOUT:
            swprintf(label, (size_t)cap, L"%ls", cfg->custom_layouts[item->index].name);
            swprintf(help, (size_t)cap, cfg->custom_layouts[item->index].zone_count == 1 ? L"%zu zone" : L"%zu zones",
                     cfg->custom_layouts[item->index].zone_count);
            break;
        case ITEM_NEW_LAYOUT: swprintf(label, (size_t)cap, L"New layout"); break;
        case ITEM_RULE_ADD:   swprintf(label, (size_t)cap, L"Add a rule"); break;
        case ITEM_RULE: {
            ConfigRule     rule = rule_at(item->index);
            const wchar_t *name = rule.process[0] != L'\0' ? rule.process : rule.window_class[0] != L'\0' ? rule.window_class : rule.title;
            swprintf(label, (size_t)cap, L"%ls", name[0] != L'\0' ? name : L"New rule");
            wchar_t part[4][80] = {};
            if (name[0] == L'\0') swprintf(part[0], 80, L"Saved once it has a program, window class or title. ");
            if (rule.has_float && rule.float_window) swprintf(part[0], 80, L"Never tiled. ");
            if (rule.zone > 0) swprintf(part[1], 80, L"Zone %d. ", rule.zone);
            if (rule.monitor > 0) swprintf(part[2], 80, L"Monitor %d. ", rule.monitor);
            if (rule.layout[0] != '\0') {
                wchar_t layout[64] = {};
                widen(rule.layout, layout, 64);
                swprintf(part[3], 80, L"Layout %ls. ", layout);
            }
            swprintf(help, (size_t)cap, L"%ls%ls%ls%ls", part[0], part[1], part[2], part[3]);
            break;
        }
        case ITEM_RULE_FIELD:
            swprintf(label, (size_t)cap, L"%ls", RULE_LABELS[item->field][0]);
            swprintf(help, (size_t)cap, L"%ls", RULE_LABELS[item->field][1]);
            break;
        case ITEM_ENTRY: {
            size_t *count = nullptr;
            wchar_t (*list)[CONFIG_EXCLUSION_LEN] = list_of((WMStackConfig *)cfg, item->setting->path, &count); // Only read
            swprintf(label, (size_t)cap, L"%ls", list[item->index]);
            break;
        }
        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// Where things are
// ---------------------------------------------------------------------------

static RECT content_area(void) {
    RECT rc = {};
    GetClientRect(g.hwnd, &rc);
    rc.left   = px(NAV_W);
    rc.bottom -= px(FOOTER_H);
    return rc;
}

static RECT on_screen(const Item *item) {
    RECT rc = item->rc;
    OffsetRect(&rc, 0, -g.scroll);
    return rc;
}

static RECT page_rect(int page) {
    int y = px(16) + page * px(40);
    return (RECT){ px(8), y, px(NAV_W - 8), y + px(36) };
}

static RECT control_rect(const Item *item) {
    RECT    rc = on_screen(item);
    Control c  = control_of(item);
    int     w  = c == CONTROL_SWITCH ? px(SWITCH_W) : px(CONTROL_W), h = c == CONTROL_SWITCH ? px(SWITCH_H) : px(32);
    int     y  = (rc.top + rc.bottom - h) / 2;
    return (RECT){ rc.right - px(12) - w, y, rc.right - px(12), y + h };
}

static RECT reset_rect(const Item *item) {
    RECT rc = on_screen(item);
    int  y  = (rc.top + rc.bottom - px(32)) / 2, right = rc.right - px(12 + CONTROL_W + 8);
    return (RECT){ right - px(RESET_W), y, right, y + px(32) };
}

static RECT preview_box(const Item *item) {
    RECT rc = on_screen(item);
    double aspect = 16.0 / 9.0;
    const MonitorZones *mon = zones_get_monitor(MonitorFromWindow(g.hwnd, MONITOR_DEFAULTTONEAREST));
    if (mon != nullptr && mon->work_area.bottom > mon->work_area.top) {
        aspect = (double)(mon->work_area.right - mon->work_area.left) / (mon->work_area.bottom - mon->work_area.top);
    }
    double w = (rc.bottom - rc.top) * aspect, most = (rc.right - rc.left) * 0.62;
    return (RECT){ rc.left, rc.top, rc.left + (LONG)fmin(w, most), rc.top + (LONG)(fmin(w, most) / aspect) };
}

static Item *add_item(ItemKind kind, const Setting *setting, int index, int field) {
    if (g.count >= MAX_ITEMS) {
        return &g.items[MAX_ITEMS - 1];
    }
    Item *item = &g.items[g.count++];
    *item = (Item){ .kind = kind, .setting = setting, .index = index, .field = field };
    return item;
}

static void add_heading(const wchar_t *text) {
    add_item(ITEM_HEADING, nullptr, 0, 0)->text = text;
}

static void list_items(void) {
    const WMStackConfig *cfg = config_get();
    g.count = 0;
    if (g.page == PAGE_SHORTCUTS) {
        // The order of [keybindings]: by what they do, and those without a default at the end
        static const struct { const wchar_t *heading; HotkeyAction first, last; } GROUPS[] = {
            { L"Windows and zones", ACTION_MOVE_LEFT, ACTION_CYCLE_NEXT },
            { nullptr, ACTION_SNAP_ZONE_1, ACTION_TOGGLE_FULLSCREEN },
            { nullptr, ACTION_SWAP_LEFT, ACTION_STACK_PICKER },
            { nullptr, ACTION_CLOSE_WINDOW, ACTION_TOGGLE_TITLE_BAR },
            { L"Layout", ACTION_CYCLE_LAYOUT, ACTION_CYCLE_LAYOUT },
            { nullptr, ACTION_EDIT_LAYOUT, ACTION_EDIT_LAYOUT },
            { nullptr, ACTION_GROW_LEFT, ACTION_RESET_LAYOUT },
            { L"Workspaces", ACTION_WORKSPACE_1, ACTION_LAST_WORKSPACE },
            { L"WMStack", ACTION_SETTINGS, ACTION_SETTINGS },
            { nullptr, ACTION_QUIT, ACTION_QUIT },
        };
        for (size_t i = 0; i < sizeof(GROUPS) / sizeof(GROUPS[0]); i++) {
            if (GROUPS[i].heading != nullptr) add_heading(GROUPS[i].heading);
            for (int a = GROUPS[i].first; a <= (int)GROUPS[i].last; a++) {
                add_item(ITEM_SHORTCUT, nullptr, a, 0);
            }
        }
        return;
    }
    if (g.page == PAGE_RULES) {
        add_item(ITEM_NOTE, nullptr, 0, 0)->text = L"Place or float the windows of an app. The first rule that matches a window is used.";
        int total = (int)cfg->rule_count + (g.has_draft ? 1 : 0);
        for (int i = 0; i < total; i++) {
            add_item(ITEM_RULE, nullptr, i, 0);
            for (int f = 0; i == g.open_rule && f < RULE_FIELDS; f++) {
                add_item(ITEM_RULE_FIELD, nullptr, i, f);
            }
        }
        if (!g.has_draft && cfg->rule_count < CONFIG_MAX_RULES) {
            add_item(ITEM_RULE_ADD, nullptr, 0, 0);
        }
        return;
    }
    for (size_t i = 0; i < SETTING_COUNT; i++) {
        const Setting *s = &SETTINGS[i];
        if (s->page != g.page) {
            continue;
        }
        if (s->heading != nullptr) add_heading(s->heading);
        if (strcmp(s->path, "general.default_layout") == 0) {
            add_item(ITEM_PREVIEW, s, 0, 0);
            for (size_t l = 0; l < zones_get_layout_count(); l++) {
                add_item(ITEM_TILE, s, (int)l, 0);
            }
            for (size_t l = 0; l < cfg->custom_layout_count; l++) {
                if (l == 0) add_heading(L"Your layouts");
                add_item(ITEM_OWN_LAYOUT, nullptr, (int)l, 0);
            }
            add_item(ITEM_NEW_LAYOUT, nullptr, 0, 0);
        } else if (config_find_key(s->path)->kind == KEY_LIST) {
            size_t *count = nullptr;
            list_of((WMStackConfig *)cfg, s->path, &count);
            for (size_t e = 0; e < *count; e++) {
                add_item(ITEM_ENTRY, s, (int)e, 0);
            }
            add_item(ITEM_ENTRY_ADD, s, 0, 0);
        } else {
            add_item(ITEM_SETTING, s, 0, 0);
        }
    }
}

static int tile_columns(void) {
    RECT area = content_area();
    int  cols = (area.right - area.left - px(48)) / px(132);
    return cols < 1 ? 1 : cols;
}

static void place_edit(void);

static void set_scroll(int to) {
    RECT area = content_area();
    int  most = g.content_h - (area.bottom - area.top);
    g.scroll  = to > most ? most : to;
    if (g.scroll < 0) g.scroll = 0;
    SCROLLINFO info = { .cbSize = sizeof(info), .fMask = SIF_ALL | SIF_DISABLENOSCROLL, .nMax = g.content_h > 0 ? g.content_h - 1 : 0,
                        .nPage = (UINT)(area.bottom - area.top), .nPos = g.scroll };
    SetScrollInfo(g.hwnd, SB_VERT, &info, TRUE);
    place_edit();
    invalidate();
}

static int text_height(HDC dc, HFONT font, const wchar_t *text, int width) {
    RECT rc = { 0, 0, width, 0 };
    if (text[0] == L'\0') {
        return 0;
    }
    SelectObject(dc, font);
    DrawTextW(dc, text, -1, &rc, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    return rc.bottom;
}

static void build(void) {
    if (g.hwnd == nullptr) {
        return;
    }
    Item focused = g.focus >= 0 && (size_t)g.focus < g.count ? g.items[g.focus] : (Item){};
    int  focus   = g.focus;
    list_items();
    RECT area = content_area();
    int  left = area.left + px(24), right = area.right - px(24), y = px(8);
    int  cols = tile_columns(), tile = 0;
    HDC     dc  = GetDC(g.hwnd);
    HGDIOBJ old = SelectObject(dc, g.font);
    for (size_t i = 0; i < g.count; i++) {
        Item *item = &g.items[i];
        int   h    = px(40);
        if (item->kind == ITEM_TILE) {
            int w = (right - left) / cols, x = left + (tile % cols) * w;
            item->rc = (RECT){ x, y, x + w, y + px(104) };
            tile++;
            if (tile % cols == 0 || i + 1 == g.count || g.items[i + 1].kind != ITEM_TILE) {
                y += px(104);
            }
            continue;
        }
        if (item->kind == ITEM_PREVIEW) {
            h = px(190);
        } else if (item->kind != ITEM_HEADING && item->kind != ITEM_NEW_LAYOUT && item->kind != ITEM_RULE_ADD) {
            wchar_t label[256] = {}, help[256] = {};
            label_of(item, label, help, 256);
            int width = right - left - px(12 + 12 + CONTROL_W + 16 + RESET_W);
            if (item->kind == ITEM_NOTE) width = right - left;
            int indent = item->kind == ITEM_RULE_FIELD ? px(24) : 0;
            h = text_height(dc, g.font, item->kind == ITEM_NOTE ? label : L"X", width) + text_height(dc, g.small, help, width - indent) + px(20);
            if (h < px(44)) h = px(44);
        }
        item->rc = (RECT){ left, y, right, y + h };
        y += h + (item->kind == ITEM_PREVIEW ? px(12) : 0);
    }
    SelectObject(dc, old);
    ReleaseDC(g.hwnd, dc);
    g.content_h = y + px(16);
    g.hover     = -1;
    if (focus >= 0) {
        g.focus = -1;
        for (size_t i = 0; i < g.count && g.focus < 0; i++) {
            if (same_item(&g.items[i], &focused)) g.focus = (int)i;
        }
        for (int i = focus < (int)g.count ? focus : (int)g.count - 1; i >= 0 && g.focus < 0; i--) { // It was removed
            if (can_focus(&g.items[i])) g.focus = i;
        }
    }
    set_scroll(g.scroll);
}

// ---------------------------------------------------------------------------
// Motion
// ---------------------------------------------------------------------------

static void snap(Spring *s, double to) {
    *s = (Spring){ .value = to, .target = to, .rate = 1.0 };
}

static void start_motion(void) {
    if (!g.animating) {
        g.animating = true;
        g.last_step = motion_now();
    }
    motion_request_frames();
}

static bool preview_target(LayoutId layout, size_t index, double out[static 4]) {
    Zone   zones[MAX_ZONES_PER_LAYOUT] = {};
    size_t count = zones_get_layout_zones(layout, zones);
    RECT   box   = {};
    for (size_t i = 0; i < g.count; i++) {
        if (g.items[i].kind == ITEM_PREVIEW) box = preview_box(&g.items[i]);
    }
    if (index >= count) {
        return false;
    }
    double w = box.right - box.left, h = box.bottom - box.top;
    out[0] = zones[index].x * w;
    out[1] = zones[index].y * h;
    out[2] = (zones[index].x + zones[index].w) * w;
    out[3] = (zones[index].y + zones[index].h) * h;
    return true;
}

static void aim_zone(PreviewZone *zone, const double to[static 4], bool animate) {
    double dx = fmax(fabs(to[0] - zone->edge[0].value), fabs(to[2] - zone->edge[2].value));
    double dy = fmax(fabs(to[1] - zone->edge[1].value), fabs(to[3] - zone->edge[3].value));
    SpringRates rates = motion_rates(dx, dy, g.dpi);
    for (int e = 0; e < 4; e++) {
        if (animate) {
            spring_aim(&zone->edge[e], to[e], e % 2 == 0 ? rates.x : rates.y);
        } else {
            snap(&zone->edge[e], to[e]);
        }
    }
}

static void aim_preview(LayoutId layout, bool animate) {
    PreviewZone before[MAX_ZONES_PER_LAYOUT];
    memcpy(before, g.zones, sizeof(before));
    double to[4] = {};
    for (size_t i = 0; i < MAX_ZONES_PER_LAYOUT; i++) {
        PreviewZone *zone = &g.zones[i];
        if (preview_target(layout, i, to)) {
            double x = (to[0] + to[2]) / 2.0, y = (to[1] + to[3]) / 2.0;
            for (size_t b = 0; !zone->used && animate && b < MAX_ZONES_PER_LAYOUT; b++) { // It splits off the zone that was there
                const Spring *e = before[b].edge;
                if (before[b].used && !before[b].leaving && x >= e[0].value && x <= e[2].value && y >= e[1].value && y <= e[3].value) {
                    *zone = before[b];
                }
            }
            aim_zone(zone, to, animate && zone->used);
            zone->used    = true;
            zone->leaving = false;
        } else if (zone->used && animate) {
            double x = (zone->edge[0].value + zone->edge[2].value) / 2.0, y = (zone->edge[1].value + zone->edge[3].value) / 2.0;
            for (size_t n = 0; preview_target(layout, n, to) && !(x >= to[0] && x <= to[2] && y >= to[1] && y <= to[3]); n++) {
            }
            zone->leaving = true;
            aim_zone(zone, to, true);
        } else {
            zone->used = false;
        }
    }
}

// Sends everything that moves to where it belongs now
static void aim(bool animate) {
    animate = animate && motion_enabled();
    RECT nav = page_rect((int)g.page);
    if (animate) {
        spring_aim(&g.nav_y, nav.top, motion_rates(0, nav.top - g.nav_y.value, g.dpi).y);
    } else {
        snap(&g.nav_y, nav.top);
    }
    if (g.page == PAGE_LAYOUTS) {
        LayoutId layout = chosen_layout();
        for (size_t i = 0; i < g.count; i++) {
            const Item *item = &g.items[i];
            if (item->kind != ITEM_TILE || item->index != (int)layout) continue;
            if (animate) {
                SpringRates rates = motion_rates(item->rc.left - g.ring_x.value, item->rc.top - g.ring_y.value, g.dpi);
                spring_aim(&g.ring_x, item->rc.left, rates.x);
                spring_aim(&g.ring_y, item->rc.top, rates.y);
            } else {
                snap(&g.ring_x, item->rc.left);
                snap(&g.ring_y, item->rc.top);
            }
        }
        aim_preview(layout, animate);
    }
    if (animate) {
        start_motion();
    }
    invalidate();
}

static bool step_spring(Spring *s, double elapsed) {
    if (spring_settled(s)) {
        return false;
    }
    spring_step(s, elapsed);
    return true;
}

bool settings_step(void) {
    if (g.hwnd == nullptr || !g.animating) {
        return false;
    }
    double now = motion_now(), elapsed = now - g.last_step;
    g.last_step = now;
    bool more = step_spring(&g.nav_y, elapsed);
    more |= step_spring(&g.ring_x, elapsed);
    more |= step_spring(&g.ring_y, elapsed);
    more |= step_spring(&g.knob, elapsed);
    for (size_t i = 0; i < MAX_ZONES_PER_LAYOUT; i++) {
        bool moves = false;
        for (int e = 0; e < 4; e++) {
            moves |= step_spring(&g.zones[i].edge[e], elapsed);
        }
        if (g.zones[i].leaving && !moves) {
            g.zones[i] = (PreviewZone){};
        }
        more |= moves;
    }
    g.animating = more;
    invalidate();
    return more;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

static Theme current_theme(void) {
    if (style_contrast_theme()) {
        COLORREF back = GetSysColor(COLOR_WINDOW), text = GetSysColor(COLOR_WINDOWTEXT);
        return (Theme){ back, back, text, text, back, back, text, text, true };
    }
    return panel_system_uses_dark()
        ? (Theme){ RGB(32, 34, 40), RGB(26, 28, 33), RGB(240, 242, 246), RGB(160, 166, 178), RGB(46, 49, 58), RGB(42, 45, 53),
                   RGB(122, 128, 142), RGB(255, 153, 164), false }
        : (Theme){ RGB(249, 249, 251), RGB(240, 241, 245), RGB(24, 26, 30), RGB(92, 98, 108), RGB(232, 234, 240), RGB(255, 255, 255),
                   RGB(134, 140, 152), RGB(180, 32, 24), false };
}

// The accent color where it can be told from the background, otherwise the text color
static COLORREF mark_color(const Theme *theme) {
    COLORREF accent = theme->contrast ? GetSysColor(COLOR_HIGHLIGHT) : overlay_accent_color();
    return style_contrast(accent, theme->back) >= 3.0 ? accent : theme->text;
}

// Smooth edges at any fraction of a pixel, which GDI cannot do. `stroke` 0 fills.
static void round_rect(Canvas *canvas, double l, double t, double r, double b, double radius, double stroke, COLORREF color) {
    int x0 = (int)fmax(floor(l), canvas->clip.left), x1 = (int)fmin(ceil(r), canvas->clip.right);
    int y0 = (int)fmax(floor(t), canvas->clip.top), y1 = (int)fmin(ceil(b), canvas->clip.bottom);
    double cx = (l + r) / 2.0, cy = (t + b) / 2.0, hx = (r - l) / 2.0, hy = (b - t) / 2.0;
    radius = fmin(radius, fmin(hx, hy));
    if (hx <= 0.0 || hy <= 0.0) {
        return;
    }
    const uint32_t cr = GetRValue(color), cg = GetGValue(color), cb = GetBValue(color);
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            double qx = fabs(x + 0.5 - cx) - hx + radius, qy = fabs(y + 0.5 - cy) - hy + radius;
            double d  = (qx > 0.0 && qy > 0.0 ? sqrt(qx * qx + qy * qy) : fmax(qx, qy)) - radius;
            double a  = fmin(fmax(0.5 - d, 0.0), 1.0);
            if (stroke > 0.0) {
                a *= fmin(fmax(0.5 + d + stroke, 0.0), 1.0);
            }
            if (a <= 0.0) {
                continue;
            }
            uint32_t *p = &canvas->pixels[y * canvas->width + x], under = *p, alpha = (uint32_t)(a * 256.0);
            uint32_t red   = (cr * alpha + ((under >> 16) & 0xFF) * (256 - alpha)) >> 8;
            uint32_t green = (cg * alpha + ((under >> 8) & 0xFF) * (256 - alpha)) >> 8;
            uint32_t blue  = (cb * alpha + (under & 0xFF) * (256 - alpha)) >> 8;
            *p = red << 16 | green << 8 | blue;
        }
    }
}

static void plate(Canvas *canvas, RECT rc, int radius, COLORREF color) {
    round_rect(canvas, rc.left, rc.top, rc.right, rc.bottom, px(radius), 0.0, color);
}

static void outline(Canvas *canvas, RECT rc, int radius, int stroke, COLORREF color) {
    round_rect(canvas, rc.left, rc.top, rc.right, rc.bottom, px(radius), stroke, color);
}

static void text(HDC dc, HFONT font, COLORREF color, const wchar_t *string, RECT rc, UINT flags) {
    SelectObject(dc, font);
    SetTextColor(dc, color);
    DrawTextW(dc, string, -1, &rc, flags | DT_NOPREFIX);
    GdiFlush(); // The canvas shares the pixels
}

constexpr UINT ONE_LINE = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;

// `otherwise` is shown where the icon cannot be drawn
static void icon(HDC dc, Canvas *canvas, const char *name, const wchar_t *otherwise, RECT box, COLORREF color) {
    if (!icons_draw(canvas->pixels, canvas->width, canvas->clip, name, box, ICON, g.dpi, color)) {
        text(dc, g.font, color, otherwise, box, DT_CENTER | ONE_LINE);
    }
}

// Both in the middle of `rc`, or the text alone
static void icon_and_text(HDC dc, Canvas *canvas, const char *name, const wchar_t *string, RECT rc, COLORREF color) {
    RECT size = {};
    SelectObject(dc, g.small);
    DrawTextW(dc, string, -1, &size, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    int  left = (rc.left + rc.right - size.right - px(ICON + 4)) / 2;
    RECT box  = { left, rc.top, left + px(ICON), rc.bottom };
    if (icons_draw(canvas->pixels, canvas->width, canvas->clip, name, box, ICON, g.dpi, color)) {
        text(dc, g.small, color, string, (RECT){ box.right + px(4), rc.top, rc.right, rc.bottom }, ONE_LINE);
    } else {
        text(dc, g.small, color, string, rc, DT_CENTER | ONE_LINE);
    }
}

static bool parse_color(const char *value, COLORREF *out) {
    unsigned rgb = 0;
    if (_stricmp(value, "accent") == 0) {
        *out = overlay_accent_color();
        return true;
    }
    if (sscanf(value, "#%6x", &rgb) != 1) {
        return false;
    }
    *out = RGB(rgb >> 16, (rgb >> 8) & 0xFF, rgb & 0xFF);
    return true;
}

static void draw_control(HDC dc, Canvas *canvas, const Item *item, Part hover, const Theme *theme) {
    Control control = control_of(item);
    RECT    rc      = control_rect(item);
    wchar_t value[256] = {};
    control_text(item, value, 256);
    if (control == CONTROL_SWITCH) {
        char now[16] = {};
        value_of(item->setting->path, now, sizeof(now));
        bool     on     = strcmp(now, "true") == 0;
        COLORREF mark   = mark_color(theme);
        double   radius = px(SWITCH_H) / 2.0, way = px(SWITCH_W - SWITCH_H);
        double   at     = strcmp(g.knob_path, item->setting->path) == 0 ? g.knob.value : on ? way : 0.0;
        double   inset  = px(4);
        if (on) {
            round_rect(canvas, rc.left, rc.top, rc.right, rc.bottom, radius, 0.0, mark);
        } else {
            round_rect(canvas, rc.left, rc.top, rc.right, rc.bottom, radius, px(1), theme->dim);
        }
        COLORREF knob = !on ? theme->dim : style_contrast(RGB(255, 255, 255), mark) >= 3.0 ? RGB(255, 255, 255) : RGB(0, 0, 0);
        round_rect(canvas, rc.left + at + inset, rc.top + inset, rc.left + at + px(SWITCH_H) - inset, rc.bottom - inset, radius, 0.0, knob);
        RECT label = { rc.left - px(48), rc.top, rc.left - px(8), rc.bottom };
        text(dc, g.small, theme->dim, on ? L"On" : L"Off", label, DT_RIGHT | ONE_LINE);
        return;
    }
    bool edited = g.edit != nullptr && same_item(item, &g.edited);
    plate(canvas, rc, 6, hover == PART_BODY && control != CONTROL_NUMBER ? theme->plate : theme->field);
    outline(canvas, rc, 6, edited || (item->kind == ITEM_SHORTCUT && g.capturing == item->index) ? px(2) : px(1),
            edited || (item->kind == ITEM_SHORTCUT && g.capturing == item->index) ? mark_color(theme) : theme->shape);
    RECT inner = { rc.left + px(12), rc.top, rc.right - px(12), rc.bottom };
    UINT align = DT_LEFT;
    if (control == CONTROL_NUMBER) {
        RECT minus = { rc.left, rc.top, rc.left + px(36), rc.bottom }, plus = { rc.right - px(36), rc.top, rc.right, rc.bottom };
        InflateRect(&minus, -px(4), -px(4));
        InflateRect(&plus, -px(4), -px(4));
        if (hover == PART_MINUS) plate(canvas, minus, 4, theme->plate);
        if (hover == PART_PLUS) plate(canvas, plus, 4, theme->plate);
        icon(dc, canvas, "list-remove", L"\u2212", minus, theme->text);
        icon(dc, canvas, "list-add", L"+", plus, theme->text);
        inner = (RECT){ minus.right, rc.top, plus.left, rc.bottom };
        align = DT_CENTER;
    } else if (control == CONTROL_MENU || control == CONTROL_COLOR) {
        RECT arrow = { rc.right - px(28), rc.top, rc.right - px(12), rc.bottom };
        icon(dc, canvas, "go-down", L"\u25BE", arrow, theme->dim);
        inner.right = arrow.left;
        COLORREF color = 0;
        char     code[64] = {};
        if (control == CONTROL_COLOR) {
            value_of(item->setting->path, code, sizeof(code));
            if (parse_color(code, &color)) {
                RECT swatch = { rc.left + px(8), rc.top + px(8), rc.left + px(24), rc.bottom - px(8) };
                plate(canvas, swatch, 4, color);
                outline(canvas, swatch, 4, px(1), theme->shape);
            }
            inner.left = rc.left + px(32);
        }
    } else if (control == CONTROL_BUTTON) {
        icon_and_text(dc, canvas, "edit-delete", value, rc, theme->text);
        return;
    }
    if (!edited) {
        text(dc, g.small, theme->text, value, inner, align | ONE_LINE);
    }
}

static void draw_layout_shape(Canvas *canvas, RECT area, LayoutId layout, COLORREF color) {
    Zone   zones[MAX_ZONES_PER_LAYOUT] = {};
    size_t count = zones_get_layout_zones(layout, zones);
    double w = area.right - area.left, h = area.bottom - area.top, gap = px(2);
    for (size_t i = 0; i < count; i++) {
        round_rect(canvas, area.left + zones[i].x * w + gap, area.top + zones[i].y * h + gap,
                   area.left + (zones[i].x + zones[i].w) * w - gap, area.top + (zones[i].y + zones[i].h) * h - gap, px(4), 0.0, color);
    }
}

static void draw_preview(HDC dc, Canvas *canvas, const Item *item, const Theme *theme) {
    RECT     box  = preview_box(item), rc = on_screen(item);
    COLORREF fill = mark_color(theme), label = theme->back;
    if (theme->contrast) {
        label = GetSysColor(COLOR_HIGHLIGHTTEXT);
    } else if (!style_text_on(fill, 255, &label)) {
        label = theme->back;
    }
    plate(canvas, box, 8, theme->plate);
    outline(canvas, box, 8, px(1), theme->shape);
    double inset = px(6), gap = px(3);
    double sx = (box.right - box.left - 2.0 * inset) / (box.right - box.left), sy = (box.bottom - box.top - 2.0 * inset) / (box.bottom - box.top);
    for (int pass = 0; pass < 2; pass++) { // Zones that go away are below the others
        for (int i = (int)MAX_ZONES_PER_LAYOUT - 1; i >= 0; i--) {
            const PreviewZone *zone = &g.zones[i];
            if (!zone->used || zone->leaving != (pass == 0)) {
                continue;
            }
            double l = box.left + inset + zone->edge[0].value * sx + gap, t = box.top + inset + zone->edge[1].value * sy + gap;
            double r = box.left + inset + zone->edge[2].value * sx - gap, b = box.top + inset + zone->edge[3].value * sy - gap;
            round_rect(canvas, l - gap, t - gap, r + gap, b + gap, px(6), 0.0, theme->plate); // Keeps it apart from what is below
            round_rect(canvas, l, t, r, b, px(6), 0.0, fill);
            if (pass == 1) {
                wchar_t number[4] = {};
                swprintf(number, 4, L"%d", i + 1);
                text(dc, g.bold, label, number, (RECT){ lround(l), lround(t), lround(r), lround(b) }, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
        }
    }
    LayoutId layout = chosen_layout(), shown = zones_get_layout(MonitorFromWindow(g.hwnd, MONITOR_DEFAULTTONEAREST));
    RECT     side   = { box.right + px(24), box.top + px(4), rc.right, box.top + px(28) };
    text(dc, g.bold, theme->text, zones_layout_name(layout), side, ONE_LINE);
    wchar_t about[400] = {};
    swprintf(about, 400, L"%ls%ls\n\nThis monitor shows %ls.", item->setting->help,
             zones_layout_is_dynamic(layout) ? L"\n\nThis layout makes room for each window you open." : L"",
             shown == layout && g.pending_path[0] == '\0' ? L"this layout" : zones_layout_name(shown));
    side = (RECT){ side.left, side.bottom + px(4), rc.right, rc.bottom };
    text(dc, g.small, theme->dim, about, side, DT_WORDBREAK | DT_END_ELLIPSIS);
}

static void draw_item(HDC dc, Canvas *canvas, int index, const Theme *theme) {
    const Item *item  = &g.items[index];
    RECT        rc    = on_screen(item);
    Part        hover = index == g.hover ? g.hover_part : PART_NONE;
    wchar_t label[256] = {}, help[256] = {};
    label_of(item, label, help, 256);
    switch (item->kind) {
        case ITEM_HEADING:
            rc.top += px(8);
            text(dc, g.bold, theme->text, label, rc, ONE_LINE);
            return;
        case ITEM_NOTE:
            rc.top += px(12);
            text(dc, g.small, theme->dim, label, rc, DT_WORDBREAK);
            return;
        case ITEM_PREVIEW:
            draw_preview(dc, canvas, item, theme);
            return;
        case ITEM_TILE: {
            if (hover != PART_NONE) {
                RECT mark = rc;
                InflateRect(&mark, -px(4), -px(4));
                plate(canvas, mark, 6, theme->plate);
            }
            RECT shape = { rc.left + px(16), rc.top + px(14), rc.right - px(16), rc.bottom - px(36) };
            bool chosen = item->index == (int)chosen_layout();
            draw_layout_shape(canvas, shape, (LayoutId)item->index, chosen ? mark_color(theme) : theme->shape);
            RECT name = { rc.left + px(8), rc.bottom - px(34), rc.right - px(8), rc.bottom - px(10) };
            text(dc, chosen ? g.bold : g.small, theme->text, zones_layout_name((LayoutId)item->index), name, DT_CENTER | ONE_LINE);
            break;
        }
        case ITEM_NEW_LAYOUT:
        case ITEM_RULE_ADD: {
            RECT button = { rc.left, rc.top + px(4), rc.left + px(CONTROL_W), rc.bottom - px(4) };
            plate(canvas, button, 6, hover != PART_NONE ? theme->plate : theme->field);
            outline(canvas, button, 6, px(1), theme->shape);
            icon_and_text(dc, canvas, "list-add", label, button, theme->text);
            break;
        }
        default: {
            if (item->kind == ITEM_RULE && hover != PART_NONE) {
                plate(canvas, rc, 6, theme->plate);
            }
            int  left  = rc.left + px(item->kind == ITEM_RULE_FIELD ? 36 : item->kind == ITEM_RULE ? 32 : 12);
            int  right = item->kind == ITEM_RULE ? rc.right - px(12) : reset_rect(item).left - px(8);
            RECT area  = { left, rc.top, right, rc.bottom };
            int  help_h = text_height(dc, g.small, help, area.right - area.left), line = text_height(dc, g.font, L"X", 100);
            int  top    = (rc.top + rc.bottom - help_h - line) / 2;
            text(dc, g.font, theme->text, label, (RECT){ left, top, right, top + line }, ONE_LINE);
            text(dc, g.small, theme->dim, help, (RECT){ left, top + line, right, rc.bottom }, DT_WORDBREAK);
            if (item->kind == ITEM_RULE) {
                bool open = item->index == g.open_rule;
                icon(dc, canvas, open ? "go-down" : "go-next", open ? L"\u25BE" : L"\u25B8",
                     (RECT){ rc.left + px(8), rc.top, rc.left + px(24), rc.bottom }, theme->dim);
            } else {
                draw_control(dc, canvas, item, hover, theme);
                if (!is_default(item)) {
                    RECT reset = reset_rect(item);
                    if (hover == PART_RESET) plate(canvas, reset, 6, theme->plate);
                    icon_and_text(dc, canvas, "edit-undo", L"Reset", reset, theme->dim);
                }
            }
            break;
        }
    }
    if (g.show_focus && index == g.focus) {
        outline(canvas, rc, 6, px(2), theme->text);
    }
}

static void draw(HDC dc, Canvas *canvas) {
    Theme  theme = current_theme();
    RECT   all   = { 0, 0, canvas->width, canvas->height }, area = content_area();
    HBRUSH brush = CreateSolidBrush(theme.back);
    FillRect(dc, &all, brush);
    DeleteObject(brush);
    RECT nav = { 0, 0, area.left, canvas->height };
    brush = CreateSolidBrush(theme.nav);
    FillRect(dc, &nav, brush);
    DeleteObject(brush);
    SetBkMode(dc, TRANSPARENT);
    GdiFlush();

    canvas->clip = all;
    double y = g.nav_y.value;
    round_rect(canvas, px(8), y, px(NAV_W - 8), y + px(36), px(6), 0.0, theme.plate);
    for (int p = 0; p < PAGE_COUNT; p++) {
        RECT rc = page_rect(p);
        if (p == g.hover_page && p != (int)g.page) plate(canvas, rc, 6, theme.plate);
        RECT box  = { rc.left + px(12), rc.top, rc.left + px(12 + NAV_ICON), rc.bottom };
        bool seen = icons_draw(canvas->pixels, canvas->width, canvas->clip, PAGE_ICONS[p], box, NAV_ICON, g.dpi, theme.text);
        text(dc, p == (int)g.page ? g.bold : g.font, theme.text, PAGE_NAMES[p],
             (RECT){ seen ? box.right + px(8) : rc.left + px(16), rc.top, rc.right, rc.bottom }, ONE_LINE);
        if (g.show_focus && g.focus < 0 && p == (int)g.page) outline(canvas, rc, 6, px(2), theme.text);
    }
    round_rect(canvas, px(8), y + px(10), px(11), y + px(26), px(2), 0.0, mark_color(&theme));
    if (theme.contrast) {
        RECT line = { area.left - px(1), 0, area.left, canvas->height };
        round_rect(canvas, line.left, line.top, line.right, line.bottom, 0.0, 0.0, theme.text);
    }

    canvas->clip = area;
    HRGN region = CreateRectRgnIndirect(&area);
    SelectClipRgn(dc, region);
    for (size_t i = 0; i < g.count; i++) {
        RECT rc = on_screen(&g.items[i]), seen = {};
        if (IntersectRect(&seen, &rc, &area)) {
            draw_item(dc, canvas, (int)i, &theme);
        }
    }
    if (g.page == PAGE_LAYOUTS) { // The mark glides from one layout to the next
        for (size_t i = 0; i < g.count; i++) {
            if (g.items[i].kind != ITEM_TILE) continue;
            double w = g.items[i].rc.right - g.items[i].rc.left, h = g.items[i].rc.bottom - g.items[i].rc.top;
            double x = g.ring_x.value, top = g.ring_y.value - g.scroll, in = px(4);
            round_rect(canvas, x + in, top + in, x + w - in, top + h - in, px(6), px(2), mark_color(&theme));
            break;
        }
    }
    SelectClipRgn(dc, nullptr);
    DeleteObject(region);

    canvas->clip = all;
    RECT line = { area.left, area.bottom, canvas->width, area.bottom + px(1) };
    round_rect(canvas, line.left, line.top, line.right, line.bottom, 0.0, 0.0, theme.contrast ? theme.text : theme.plate);
    RECT footer = { area.left + px(24), area.bottom, canvas->width - px(24), canvas->height };
    wchar_t hint[MAX_PATH + 32] = {};
    if (g.show_focus) {
        swprintf(hint, MAX_PATH + 32, L"Arrow keys: move    Enter: change    Delete: reset or remove    Ctrl+Tab: next page    Esc: close");
    } else {
        swprintf(hint, MAX_PATH + 32, L"Saved in %ls", config_get_path());
    }
    bool broken = g.file_error[0] != L'\0', said = g.message[0] != L'\0';
    bool     wrong = broken || (said && g.is_error);
    COLORREF color = wrong ? theme.error : theme.dim;
    RECT     state = { footer.left, footer.top, footer.left + px(ICON), footer.bottom };
    if ((wrong || wcscmp(g.message, L"Saved") == 0) &&
        icons_draw(canvas->pixels, canvas->width, canvas->clip, wrong ? "error" : "dialog-ok", state, ICON, g.dpi, color)) {
        footer.left = state.right + px(8);
    }
    text(dc, g.small, color, said && g.is_error ? g.message : broken ? g.file_error : said ? g.message : hint, footer, ONE_LINE);
}

static void paint(HWND hwnd) {
    PAINTSTRUCT ps     = {};
    HDC         screen = BeginPaint(hwnd, &ps);
    RECT        rc     = {};
    GetClientRect(hwnd, &rc);
    BITMAPINFO bmi = { .bmiHeader = { .biSize = sizeof(BITMAPINFOHEADER), .biWidth = rc.right, .biHeight = -rc.bottom,
                                      .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB } };
    void   *bits = nullptr;
    HDC     dc   = CreateCompatibleDC(screen);
    HBITMAP bmp  = rc.right > 0 && rc.bottom > 0 ? CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (dc != nullptr && bmp != nullptr) {
        HGDIOBJ old_bmp = SelectObject(dc, bmp), old_font = SelectObject(dc, g.font);
        Canvas  canvas  = { .pixels = bits, .width = rc.right, .height = rc.bottom };
        draw(dc, &canvas);
        BitBlt(screen, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, old_font);
        SelectObject(dc, old_bmp);
    }
    if (bmp != nullptr) DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

// ---------------------------------------------------------------------------
// Changing settings
// ---------------------------------------------------------------------------

static bool finish(bool saved, const char *error) {
    if (saved) {
        say("Saved", false);
        if (g_reload != nullptr) {
            g_reload(); // Leads to settings_config_changed()
        }
    } else {
        say(error, true);
        build();
        aim(true);
    }
    return saved;
}

static void save_pending(bool apply) {
    if (g.pending_path[0] == '\0') {
        return;
    }
    char path[64] = {}, value[128] = {}, error[256] = {};
    snprintf(path, sizeof(path), "%s", g.pending_path);
    snprintf(value, sizeof(value), "%s", g.pending_text);
    KillTimer(g.hwnd, IDT_SAVE);
    g.pending_path[0] = '\0';
    bool saved = config_edit_set(path, value, error, sizeof(error));
    if (!apply) {
        return;
    }
    if (finish(saved, error) && strcmp(path, "general.default_layout") == 0 && g.hwnd != nullptr) {
        hooks_begin_work();
        if (hooks_sync_virtual_desktop()) {
            zones_set_layout_by_name(MonitorFromWindow(g.hwnd, MONITOR_DEFAULTTONEAREST), value);
            overlay_update_selection_border();
        }
        hooks_end_work();
        invalidate();
    }
}

static void change(const char *path, const char *value, UINT delay) {
    if (g.pending_path[0] != '\0' && strcmp(g.pending_path, path) != 0) {
        save_pending(true);
    }
    snprintf(g.pending_path, sizeof(g.pending_path), "%s", path);
    snprintf(g.pending_text, sizeof(g.pending_text), "%s", value);
    g.message[0] = L'\0';
    SetTimer(g.hwnd, IDT_SAVE, delay, nullptr);
    invalidate();
}

static void change_list(const Setting *setting, int remove, const wchar_t *add) {
    static WMStackConfig cfg; // Large
    cfg = *config_get();
    size_t *count = nullptr;
    wchar_t (*list)[CONFIG_EXCLUSION_LEN] = list_of(&cfg, setting->path, &count);
    char error[256] = {};
    if (add != nullptr) {
        if (*count >= CONFIG_MAX_EXCLUSIONS) {
            finish(false, "A list can have up to 64 entries.");
            return;
        }
        wcsncpy(list[*count], add, CONFIG_EXCLUSION_LEN - 1);
        list[(*count)++][CONFIG_EXCLUSION_LEN - 1] = L'\0';
    } else if (remove >= 0 && (size_t)remove < *count) {
        memmove(list[remove], list[remove + 1], (*count - (size_t)remove - 1) * sizeof(list[0]));
        (*count)--;
    }
    finish(config_edit_set_list(setting->path, list, *count, error, sizeof(error)), error);
}

static void change_rule(int index, ConfigRule now) {
    const WMStackConfig *cfg = config_get();
    char error[256] = {};
    if ((size_t)index < cfg->rule_count) {
        ConfigRule was = cfg->rules[index];
        finish(config_edit_rule(&was, &now, error, sizeof(error)), error);
        return;
    }
    g.draft = now;
    if (now.process[0] != L'\0' || now.window_class[0] != L'\0' || now.title[0] != L'\0') {
        if (config_edit_rule(nullptr, &now, error, sizeof(error))) {
            g.has_draft = false;
            g.draft     = (ConfigRule){};
            finish(true, "");
        } else {
            finish(false, error);
        }
    }
    build();
}

static void set_shortcut(int action, KeyChord chord) {
    char error[256] = {};
    if (chord.bound) {
        char name[64] = {};
        if (!config_format_keychord(chord, name, sizeof(name))) {
            say("This key cannot be used in a shortcut.", true);
            return;
        }
        bool function_key = chord.vk >= VK_F1 && chord.vk <= VK_F24;
        if ((chord.modifiers & (MOD_WIN | MOD_ALT | MOD_CONTROL)) == 0 && !function_key) {
            say("Use this key together with Win, Alt or Ctrl, or you could no longer type it.", true);
            return;
        }
        for (int a = 1; a < ACTION_COUNT; a++) {
            KeyChord other = config_get()->keybindings[a];
            if (a != action && other.bound && other.vk == chord.vk && other.modifiers == chord.modifiers) {
                char label[96] = {};
                narrow(ACTION_LABELS[a], label, sizeof(label));
                snprintf(error, sizeof(error), "%s is already used for \"%s\". Change that one first.", name, label);
                say(error, true);
                return;
            }
        }
    }
    finish(config_edit_set_shortcut((HotkeyAction)action, chord, error, sizeof(error)), error);
}

static void stop_capture(void) {
    if (g.capturing != 0) {
        g.capturing = 0;
        hooks_capture_shortcut(nullptr);
        invalidate();
    }
}

static void close_edit(bool save) {
    if (g.edit == nullptr) {
        return;
    }
    HWND    edit = g.edit;
    Item    item = g.edited;
    wchar_t value[CONFIG_EXCLUSION_LEN] = {}, before[256] = {};
    GetWindowTextW(edit, value, CONFIG_EXCLUSION_LEN);
    g.edit = nullptr;
    bool had_focus = GetFocus() == edit;
    DestroyWindow(edit);
    if (had_focus) {
        SetFocus(g.hwnd);
    }
    invalidate();
    size_t len = wcslen(value), from = wcsspn(value, L" \t");
    while (len > from && (value[len - 1] == L' ' || value[len - 1] == L'\t')) {
        value[--len] = L'\0';
    }
    wchar_t *trimmed = value + from;
    if (item.kind == ITEM_SETTING) {
        char now[128] = {};
        value_of(item.setting->path, now, sizeof(now));
        widen(now, before, 256);
    } else {
        control_text(&item, before, 256);
    }
    if (!save || wcscmp(trimmed, before) == 0) {
        return;
    }
    if (item.kind == ITEM_SETTING) {
        char utf8[512] = {}, toml[512] = {}, error[256] = {};
        narrow(trimmed, utf8, sizeof(utf8));
        if (config_value_toml(item.setting->path, utf8, toml, sizeof(toml), error, sizeof(error))) {
            change(item.setting->path, utf8, 1);
        } else {
            say(error, true);
        }
    } else if (item.kind == ITEM_ENTRY_ADD) {
        change_list(item.setting, -1, trimmed);
    } else if (item.kind == ITEM_RULE_FIELD) {
        ConfigRule rule = rule_at(item.index);
        wchar_t   *to   = item.field == RULE_PROCESS ? rule.process : item.field == RULE_CLASS ? rule.window_class : rule.title;
        wcsncpy(to, trimmed, CONFIG_EXCLUSION_LEN - 1);
        to[CONFIG_EXCLUSION_LEN - 1] = L'\0';
        change_rule(item.index, rule);
    }
}

static RECT edit_rect(const Item *item) {
    RECT rc    = control_rect(item);
    int  side  = control_of(item) == CONTROL_NUMBER ? px(36) : control_of(item) == CONTROL_COLOR ? px(32) : px(10);
    HDC  dc    = GetDC(g.hwnd);
    HGDIOBJ old = SelectObject(dc, g.small);
    int  line  = text_height(dc, g.small, L"X", 100);
    SelectObject(dc, old);
    ReleaseDC(g.hwnd, dc);
    int y = (rc.top + rc.bottom - line) / 2;
    return (RECT){ rc.left + side, y, rc.right - side, y + line };
}

static void place_edit(void) {
    if (g.edit == nullptr) {
        return;
    }
    for (size_t i = 0; i < g.count; i++) {
        if (same_item(&g.items[i], &g.edited)) {
            RECT rc = edit_rect(&g.items[i]), area = content_area();
            bool seen = rc.top >= area.top && rc.bottom <= area.bottom;
            SetWindowPos(g.edit, nullptr, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                         SWP_NOZORDER | SWP_NOACTIVATE | (seen ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
            return;
        }
    }
    close_edit(false); // What it belongs to is gone
}

static void move_focus(int delta);

static LRESULT CALLBACK edit_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    WNDPROC original = (WNDPROC)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_KEYDOWN && (wparam == VK_RETURN || wparam == VK_ESCAPE || wparam == VK_TAB)) {
        bool back = GetKeyState(VK_SHIFT) < 0;
        close_edit(wparam != VK_ESCAPE);
        if (wparam == VK_TAB && g.hwnd != nullptr) {
            g.show_focus = true;
            move_focus(back ? -1 : 1);
        }
        return 0;
    }
    if (msg == WM_CHAR && (wparam == L'\r' || wparam == L'\t' || wparam == 27)) {
        return 0; // Would beep
    }
    return CallWindowProcW(original, hwnd, msg, wparam, lparam);
}

static void open_edit(const Item *item) {
    close_edit(true);
    wchar_t value[256] = {};
    if (item->kind == ITEM_SETTING) {
        char now[128] = {};
        value_of(item->setting->path, now, sizeof(now));
        widen(now, value, 256);
    } else {
        control_text(item, value, 256);
    }
    g.edited = *item;
    RECT  rc    = edit_rect(item);
    DWORD align = control_of(item) == CONTROL_NUMBER ? ES_CENTER : ES_LEFT;
    HWND  edit  = CreateWindowExW(0, L"EDIT", value, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | align, rc.left, rc.top, rc.right - rc.left,
                                  rc.bottom - rc.top, g.hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (edit == nullptr) {
        return;
    }
    SetWindowLongPtrW(edit, GWLP_USERDATA, SetWindowLongPtrW(edit, GWLP_WNDPROC, (LONG_PTR)edit_proc));
    SendMessageW(edit, WM_SETFONT, (WPARAM)g.small, FALSE);
    SendMessageW(edit, EM_SETLIMITTEXT, item->kind == ITEM_SETTING ? 60 : CONFIG_EXCLUSION_LEN - 1, 0);
    SendMessageW(edit, EM_SETSEL, 0, -1);
    g.edit = edit;
    SetFocus(edit);
    invalidate();
}

// Windows' own menu below a control. Returns the chosen line or -1.
static int choose(const Item *item, const wchar_t (*lines)[64], int count, int current, const COLORREF *colors) {
    bool  dark = tray_enable_dark_menus();
    HMENU menu = CreatePopupMenu();
    HBITMAP pictures[32] = {};
    for (int i = 0; menu != nullptr && i < count; i++) {
        AppendMenuW(menu, MF_STRING | (i == current ? MF_CHECKED : 0), (UINT_PTR)i + 1, lines[i]);
        if (colors != nullptr && colors[i] != CLR_INVALID && i < 32) {
            int        size = px(16);
            uint32_t  *bits = nullptr;
            BITMAPINFO bmi  = { .bmiHeader = { .biSize = sizeof(BITMAPINFOHEADER), .biWidth = size, .biHeight = -size, .biPlanes = 1, .biBitCount = 32 } };
            pictures[i] = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, (void **)&bits, nullptr, 0);
            for (int p = 0; pictures[i] != nullptr && p < size * size; p++) {
                bits[p] = 0xFF000000u | (uint32_t)GetRValue(colors[i]) << 16 | (uint32_t)GetGValue(colors[i]) << 8 | GetBValue(colors[i]);
            }
            MENUITEMINFOW info = { .cbSize = sizeof(info), .fMask = MIIM_BITMAP, .hbmpItem = pictures[i] };
            SetMenuItemInfoW(menu, (UINT)i + 1, FALSE, &info);
        }
    }
    (void)dark;
    RECT rc = control_rect(item);
    MapWindowPoints(g.hwnd, nullptr, (POINT *)&rc, 2);
    TPMPARAMS around = { .cbSize = sizeof(around), .rcExclude = rc };
    int chosen = menu != nullptr ? (int)TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_VERTICAL, rc.left, rc.bottom, g.hwnd, &around) : 0;
    DestroyMenu(menu);
    for (int i = 0; i < 32; i++) {
        if (pictures[i] != nullptr) DeleteObject(pictures[i]);
    }
    return g.hwnd != nullptr ? chosen - 1 : -1;
}

static void choose_value(const Item *item) {
    wchar_t lines[12][64] = {};
    char    values[12][32] = {}, now[128] = {};
    int     count = 0, current = -1;
    value_of(item->setting->path, now, sizeof(now));
    for (const char *c = item->setting->choices; c != nullptr && count < 12; count++) {
        snprintf(values[count], sizeof(values[0]), "%.*s", (int)strcspn(c, "="), c);
        choice_label(item->setting->choices, values[count], lines[count], 64);
        if (strcmp(values[count], now) == 0) current = count;
        c = strchr(c, '|') != nullptr ? strchr(c, '|') + 1 : nullptr;
    }
    int chosen = choose(item, lines, count, current, nullptr);
    if (chosen >= 0 && chosen != current) {
        change(item->setting->path, values[chosen], 1);
    }
}

static void choose_color(const Item *item) {
    static const struct { const wchar_t *name; const char *code; } COLORS[] = {
        { L"Blue", "#38BDF8" }, { L"Teal", "#2DD4BF" }, { L"Green", "#4ADE80" }, { L"Yellow", "#FACC15" }, { L"Orange", "#FB923C" },
        { L"Red", "#F87171" }, { L"Pink", "#F472B6" }, { L"Violet", "#A78BFA" }, { L"Gray", "#94A3B8" }, { L"White", "#FFFFFF" }, { L"Black", "#000000" },
    };
    constexpr int COLOR_COUNT = sizeof(COLORS) / sizeof(COLORS[0]);
    Item     chosen_item = *item; // The list may be rebuilt meanwhile
    wchar_t  lines[COLOR_COUNT + 2][64] = {};
    COLORREF colors[COLOR_COUNT + 2]    = {};
    char     now[64] = {};
    bool     accent  = config_find_key(item->setting->path)->kind == KEY_COLOR_OR_ACCENT;
    int      count   = 0, current = -1;
    value_of(item->setting->path, now, sizeof(now));
    swprintf(lines[count], 64, L"Enter a code...");
    colors[count++] = CLR_INVALID;
    if (accent) {
        if (_stricmp(now, "accent") == 0) current = count;
        swprintf(lines[count], 64, L"Windows accent");
        colors[count++] = overlay_accent_color();
    }
    int first = count;
    for (int i = 0; i < COLOR_COUNT; i++) {
        if (_stricmp(now, COLORS[i].code) == 0) current = count;
        swprintf(lines[count], 64, L"%ls", COLORS[i].name);
        parse_color(COLORS[i].code, &colors[count++]);
    }
    int chosen = choose(&chosen_item, lines, count, current, colors);
    if (chosen == 0) {
        open_edit(&chosen_item);
    } else if (chosen > 0 && chosen != current) {
        change(chosen_item.setting->path, chosen < first ? "accent" : COLORS[chosen - first].code, 1);
    }
}

static void choose_rule_value(const Item *item) {
    wchar_t    lines[MAX_LAYOUTS + 1][64] = {};
    Item       chosen_item = *item;
    ConfigRule rule        = rule_at(item->index);
    int        count = 1, current = 0;
    if (item->field == RULE_ZONE || item->field == RULE_MONITOR) {
        bool zone = item->field == RULE_ZONE;
        swprintf(lines[0], 64, L"Any");
        for (; count <= (zone ? (int)CONFIG_MAX_ZONES : (int)MAX_MONITORS); count++) {
            swprintf(lines[count], 64, zone ? L"Zone %d" : L"Monitor %d", count);
        }
        current = zone ? rule.zone : rule.monitor;
    } else if (item->field == RULE_LAYOUT) {
        LayoutId layout = LAYOUT_SPLIT_50_50;
        swprintf(lines[0], 64, L"Do not switch");
        for (; (size_t)count <= zones_get_layout_count(); count++) {
            swprintf(lines[count], 64, L"%ls", zones_layout_name((LayoutId)(count - 1)));
        }
        if (rule.layout[0] != '\0') current = zones_find_layout(rule.layout, &layout) ? (int)layout + 1 : -1;
    } else {
        swprintf(lines[0], 64, L"Not set");
        swprintf(lines[1], 64, L"Yes");
        swprintf(lines[2], 64, L"No");
        count = 3;
        bool has = item->field == RULE_FLOAT ? rule.has_float : rule.has_hide_title_bar;
        bool on  = item->field == RULE_FLOAT ? rule.float_window : rule.hide_title_bar;
        current  = !has ? 0 : on ? 1 : 2;
    }
    int chosen = choose(&chosen_item, lines, count, current, nullptr);
    if (chosen < 0 || chosen == current) {
        return;
    }
    switch (chosen_item.field) {
        case RULE_ZONE:    rule.zone = chosen; break;
        case RULE_MONITOR: rule.monitor = chosen; break;
        case RULE_LAYOUT:
            rule.layout[0] = '\0';
            if (chosen > 0) layout_config_name((LayoutId)(chosen - 1), rule.layout, sizeof(rule.layout));
            break;
        case RULE_FLOAT:
            rule.has_float    = chosen > 0;
            rule.float_window = chosen == 1;
            break;
        default:
            rule.has_hide_title_bar = chosen > 0;
            rule.hide_title_bar     = chosen == 1;
            break;
    }
    change_rule(chosen_item.index, rule);
}

static void step_number(const Item *item, int direction) {
    const KnownKey *key = config_find_key(item->setting->path);
    char now[64] = {};
    value_of(item->setting->path, now, sizeof(now));
    double value = strtod(now, nullptr) + direction * item->setting->step;
    value = fmin(fmax(value, key->min), key->max);
    snprintf(now, sizeof(now), "%g", round(value * 1000.0) / 1000.0);
    change(item->setting->path, now, SAVE_DELAY_MS);
}

static void toggle(const Item *item) {
    char now[16] = {};
    value_of(item->setting->path, now, sizeof(now));
    bool   on  = strcmp(now, "true") == 0;
    double way = px(SWITCH_W - SWITCH_H);
    if (strcmp(g.knob_path, item->setting->path) != 0) {
        snap(&g.knob, on ? way : 0.0);
        snprintf(g.knob_path, sizeof(g.knob_path), "%s", item->setting->path);
    }
    if (motion_enabled()) {
        spring_aim(&g.knob, on ? 0.0 : way, motion_rates(way, 0, g.dpi).x);
        start_motion();
    } else {
        snap(&g.knob, on ? 0.0 : way);
    }
    change(item->setting->path, on ? "false" : "true", SWITCH_DELAY_MS);
}

// The first time asks, the second time removes
static bool confirmed(const Item *item) {
    if (g.confirm && same_item(item, &g.confirming)) {
        g.confirm = false;
        return true;
    }
    g.confirm    = true;
    g.confirming = *item;
    invalidate();
    return false;
}

static void remove_item(const Item *item) {
    char error[256] = {};
    if (!confirmed(item)) {
        return;
    }
    if (item->kind == ITEM_ENTRY) {
        change_list(item->setting, item->index, nullptr);
    } else if (item->kind == ITEM_OWN_LAYOUT) {
        ConfigCustomLayout layout = config_get()->custom_layouts[item->index];
        finish(config_edit_remove_layout(&layout, error, sizeof(error)), error);
    } else {
        int index   = item->index;
        g.open_rule = -1;
        if ((size_t)index < config_get()->rule_count) {
            ConfigRule was = config_get()->rules[index];
            finish(config_edit_rule(&was, nullptr, error, sizeof(error)), error);
        } else {
            g.has_draft = false;
            g.draft     = (ConfigRule){};
            build();
        }
    }
}

static void reset_item(const Item *item) {
    if (is_default(item)) {
        return;
    }
    if (item->kind == ITEM_SHORTCUT) {
        set_shortcut(item->index, defaults()->keybindings[item->index]);
        return;
    }
    if (control_of(item) == CONTROL_SWITCH) {
        toggle(item);
        return;
    }
    char value[128] = {};
    config_value_text(defaults(), item->setting->path, value, sizeof(value));
    change(item->setting->path, value, 1);
}

static void activate(int index, Part part) {
    if (index < 0 || (size_t)index >= g.count) {
        return;
    }
    Item item = g.items[index]; // The list may be rebuilt
    if (g.confirm && !same_item(&item, &g.confirming)) {
        g.confirm = false;
        invalidate();
    }
    if (part == PART_RESET) {
        reset_item(&item);
        return;
    }
    switch (item.kind) {
        case ITEM_TILE: {
            char name[256] = {};
            layout_config_name((LayoutId)item.index, name, sizeof(name));
            change("general.default_layout", name, LAYOUT_DELAY_MS);
            aim(true);
            return;
        }
        case ITEM_NEW_LAYOUT:
            save_pending(true);
            if (hooks_sync_virtual_desktop()) {
                editor_open(MonitorFromWindow(g.hwnd, MONITOR_DEFAULTTONEAREST));
            }
            return;
        case ITEM_RULE:
            g.open_rule = g.open_rule == item.index ? -1 : item.index;
            build();
            return;
        case ITEM_RULE_ADD:
            g.has_draft = true;
            g.draft     = (ConfigRule){};
            g.open_rule = (int)config_get()->rule_count;
            build();
            return;
        default:
            break;
    }
    switch (control_of(&item)) {
        case CONTROL_SWITCH: toggle(&item); break;
        case CONTROL_MENU:
            if (item.kind == ITEM_RULE_FIELD) {
                choose_rule_value(&item);
            } else {
                choose_value(&item);
            }
            break;
        case CONTROL_NUMBER:
            if (part == PART_MINUS || part == PART_PLUS) {
                step_number(&item, part == PART_PLUS ? 1 : -1);
            } else {
                open_edit(&item);
            }
            break;
        case CONTROL_FIELD:  open_edit(&item); break;
        case CONTROL_COLOR:  choose_color(&item); break;
        case CONTROL_BUTTON: remove_item(&item); break;
        case CONTROL_SHORTCUT:
            g.capturing = item.index;
            hooks_capture_shortcut(g.hwnd);
            say("Press the new shortcut. Backspace removes it, Esc keeps it as it is.", false);
            break;
        default: break;
    }
}

static void captured(UINT modifiers, UINT vk) {
    int action = g.capturing;
    g.capturing = 0;
    g.message[0] = L'\0';
    invalidate();
    if (action == 0 || (vk == VK_ESCAPE && modifiers == 0)) {
        return;
    }
    if ((vk == VK_BACK || vk == VK_DELETE) && modifiers == 0) {
        set_shortcut(action, (KeyChord){});
        return;
    }
    set_shortcut(action, (KeyChord){ modifiers, vk, true });
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

static void show_page(int page) {
    close_edit(true);
    save_pending(true);
    stop_capture();
    if (g.hwnd == nullptr || page == (int)g.page) {
        return;
    }
    g.page = g_last_page = (SettingsPage)page;
    g.scroll       = 0;
    g.confirm      = false;
    g.message[0]   = L'\0';
    g.knob_path[0] = '\0';
    if (g.focus >= 0) {
        g.focus = 0;
    }
    memset(g.zones, 0, sizeof(g.zones));
    g.count = 0;
    build();
    if (page == PAGE_LAYOUTS) { // Its parts are where they belong; only the mark in the list of pages glides
        Spring nav = g.nav_y;
        aim(false);
        g.nav_y = nav;
    }
    if (motion_enabled()) {
        RECT to = page_rect(page);
        spring_aim(&g.nav_y, to.top, motion_rates(0, to.top - g.nav_y.value, g.dpi).y);
        start_motion();
    } else {
        aim(false);
    }
}

static void reveal(int index) {
    RECT area = content_area(), rc = g.items[index].rc;
    if (rc.top - px(40) < g.scroll) {
        set_scroll(rc.top - px(40)); // With the heading above it
    } else if (rc.bottom + px(8) > g.scroll + area.bottom - area.top) {
        set_scroll(rc.bottom + px(8) - (area.bottom - area.top));
    }
}

static void move_focus(int delta) {
    g.confirm = false;
    int at = g.focus;
    do {
        at += delta > 0 ? 1 : -1;
    } while (at >= 0 && at < (int)g.count && !can_focus(&g.items[at]));
    if (at < (int)g.count) {
        g.focus = at < 0 ? -1 : at;
    }
    if (g.focus >= 0) {
        reveal(g.focus);
    }
    invalidate();
}

static void press_key(WPARAM key) {
    bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
    if (key == VK_ESCAPE) {
        if (g.confirm) {
            g.confirm = false;
            invalidate();
        } else {
            PostMessageW(g.hwnd, WM_CLOSE, 0, 0);
        }
        return;
    }
    if (key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU || key == VK_LWIN || key == VK_RWIN) {
        return;
    }
    g.show_focus = true;
    invalidate();
    if (key == VK_TAB && ctrl) {
        show_page(((int)g.page + (shift ? PAGE_COUNT - 1 : 1)) % PAGE_COUNT);
        return;
    }
    if (key == VK_TAB) {
        move_focus(shift ? -1 : 1);
        return;
    }
    if (g.focus < 0) {
        if (key == VK_UP && g.page > 0) show_page((int)g.page - 1);
        if (key == VK_DOWN && g.page + 1 < PAGE_COUNT) show_page((int)g.page + 1);
        if (key == VK_RIGHT || key == VK_RETURN || key == VK_SPACE) move_focus(1);
        return;
    }
    const Item *item = &g.items[g.focus];
    RECT        area = content_area();
    if (item->kind == ITEM_TILE && (key == VK_UP || key == VK_DOWN)) {
        int to = g.focus + (key == VK_DOWN ? tile_columns() : -tile_columns());
        if (to >= 0 && to < (int)g.count && g.items[to].kind == ITEM_TILE) {
            g.focus = to;
            reveal(to);
            return;
        }
        while (g.focus >= 0 && g.focus < (int)g.count && g.items[g.focus].kind == ITEM_TILE) { // Past the last or first one
            int before = g.focus;
            move_focus(key == VK_DOWN ? 1 : -1);
            if (g.focus == before) break;
        }
        return;
    }
    switch (key) {
        case VK_UP:    move_focus(-1); break;
        case VK_DOWN:  move_focus(1); break;
        case VK_LEFT:
        case VK_RIGHT:
            if (item->kind == ITEM_TILE) {
                move_focus(key == VK_RIGHT ? 1 : -1);
            } else if (control_of(item) == CONTROL_NUMBER) {
                step_number(item, key == VK_RIGHT ? 1 : -1);
            } else if (key == VK_LEFT) {
                g.focus = -1;
            }
            break;
        case VK_PRIOR: set_scroll(g.scroll - (area.bottom - area.top)); break;
        case VK_NEXT:  set_scroll(g.scroll + (area.bottom - area.top)); break;
        case VK_HOME:  g.focus = -1; move_focus(1); break;
        case VK_END:   g.focus = (int)g.count; move_focus(-1); break;
        case VK_RETURN:
        case VK_SPACE: activate(g.focus, PART_BODY); break;
        case VK_DELETE:
            if (control_of(item) == CONTROL_BUTTON) {
                Item copy = *item;
                remove_item(&copy);
            } else {
                activate(g.focus, PART_RESET);
            }
            break;
        default: break;
    }
}

static bool hit(POINT pt, int *index, Part *part) {
    RECT area = content_area();
    if (!PtInRect(&area, pt)) {
        return false;
    }
    for (size_t i = 0; i < g.count; i++) {
        const Item *item = &g.items[i];
        RECT        rc   = on_screen(item);
        if (!can_focus(item) || !PtInRect(&rc, pt)) {
            continue;
        }
        *index = (int)i;
        *part  = PART_BODY;
        if (item->kind == ITEM_TILE || item->kind == ITEM_RULE) {
            return true;
        }
        if (item->kind == ITEM_NEW_LAYOUT || item->kind == ITEM_RULE_ADD) {
            return pt.x < rc.left + px(CONTROL_W);
        }
        RECT control = control_rect(item), reset = reset_rect(item);
        if (PtInRect(&reset, pt) && !is_default(item)) {
            *part = PART_RESET;
            return true;
        }
        if (control_of(item) == CONTROL_NUMBER) {
            if (pt.x < control.left + px(36)) *part = PART_MINUS;
            if (pt.x >= control.right - px(36)) *part = PART_PLUS;
        }
        return PtInRect(&control, pt);
    }
    return false;
}

static void update_hover(POINT pt) {
    int  index = -1, page = -1;
    Part part  = PART_NONE;
    if (!hit(pt, &index, &part)) {
        index = -1;
        part  = PART_NONE;
    }
    for (int p = 0; p < PAGE_COUNT; p++) {
        RECT rc = page_rect(p);
        if (PtInRect(&rc, pt)) page = p;
    }
    if (index != g.hover || part != g.hover_part || page != g.hover_page) {
        g.hover      = index;
        g.hover_part = part;
        g.hover_page = page;
        invalidate();
    }
}

static void make_fonts(void) {
    HFONT *fonts[3] = { &g.font, &g.bold, &g.small };
    for (int i = 0; i < 3; i++) {
        if (*fonts[i] != nullptr) DeleteObject(*fonts[i]);
        *fonts[i] = CreateFontW(-px(i == 2 ? 13 : 14), 0, 0, 0, i == 1 ? FW_SEMIBOLD : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    }
}

static void apply_theme(HWND hwnd) {
    BOOL dark = !style_contrast_theme() && tray_enable_dark_menus();
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    typedef HRESULT(WINAPI * SetWindowThemeFn)(HWND, LPCWSTR, LPCWSTR);
    HMODULE          uxtheme = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetWindowThemeFn set     = uxtheme != nullptr ? (SetWindowThemeFn)(void *)GetProcAddress(uxtheme, "SetWindowTheme") : nullptr;
    if (set != nullptr) {
        set(hwnd, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr); // The scroll bar
    }
}

static void destroy(bool apply) {
    HWND hwnd = g.hwnd;
    if (hwnd == nullptr) {
        return;
    }
    close_edit(apply);
    save_pending(apply);
    stop_capture();
    g.hwnd = nullptr;
    if (GetForegroundWindow() == hwnd && IsWindow(g.previous) && IsWindowVisible(g.previous)) {
        hooks_take_focus(g.previous);
    }
    zones_remove_internal_window(hwnd);
    DestroyWindow(hwnd);
    DeleteObject(g.font);
    DeleteObject(g.bold);
    DeleteObject(g.small);
    icons_close();
    g = (typeof(g)){};
    overlay_request_sync();
}

static LRESULT CALLBACK settings_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (hwnd != g.hwnd) {
        return DefWindowProcW(hwnd, msg, wparam, lparam); // Being created or destroyed
    }
    POINT pt = { GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            paint(hwnd);
            return 0;

        case WM_SIZE:
            if (wparam != SIZE_MINIMIZED) {
                build();
                aim(false);
            }
            return 0;

        case WM_MOVE: {
            HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            if (monitor != g.monitor && !IsIconic(hwnd)) { // It has a layout and shape of its own
                g.monitor = monitor;
                build();
                aim(false);
            }
            return 0;
        }

        case WM_GETMINMAXINFO:
            ((MINMAXINFO *)lparam)->ptMinTrackSize = (POINT){ px(740), px(440) };
            return 0;

        case WM_DPICHANGED: {
            const RECT *to = (const RECT *)lparam;
            close_edit(true);
            g.dpi          = HIWORD(wparam);
            g.knob_path[0] = '\0';
            make_fonts();
            SetWindowPos(hwnd, nullptr, to->left, to->top, to->right - to->left, to->bottom - to->top, SWP_NOZORDER | SWP_NOACTIVATE);
            build();
            aim(false);
            return 0;
        }

        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED:
        case WM_SETTINGCHANGE:
            if (msg != WM_THEMECHANGED) { // Which SetWindowTheme sends itself
                apply_theme(hwnd);
            }
            invalidate();
            break;

        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT track = { .cbSize = sizeof(track), .dwFlags = TME_LEAVE, .hwndTrack = hwnd };
            TrackMouseEvent(&track);
            update_hover(pt);
            return 0;
        }

        case WM_MOUSELEAVE:
            g.hover      = g.hover_page = -1;
            g.hover_part = PART_NONE;
            invalidate();
            return 0;

        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            int  index = -1;
            Part part  = PART_NONE;
            SetFocus(hwnd);
            close_edit(true);
            stop_capture();
            g.show_focus = false;
            update_hover(pt);
            if (g.hover_page >= 0) {
                g.focus = -1;
                show_page(g.hover_page);
            } else if (hit(pt, &index, &part)) {
                g.focus = index;
                activate(index, part);
            } else {
                g.confirm = false;
            }
            invalidate();
            return 0;
        }

        case WM_MOUSEWHEEL: {
            static int rest = 0; // Of touchpads, which send small steps
            rest += GET_WHEEL_DELTA_WPARAM(wparam) * px(100);
            int by = rest / WHEEL_DELTA;
            rest  -= by * WHEEL_DELTA;
            set_scroll(g.scroll - by);
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            update_hover(pt);
            return 0;
        }

        case WM_VSCROLL: {
            RECT       area = content_area();
            SCROLLINFO info = { .cbSize = sizeof(info), .fMask = SIF_TRACKPOS };
            GetScrollInfo(hwnd, SB_VERT, &info);
            switch (LOWORD(wparam)) {
                case SB_LINEUP:     set_scroll(g.scroll - px(40)); break;
                case SB_LINEDOWN:   set_scroll(g.scroll + px(40)); break;
                case SB_PAGEUP:     set_scroll(g.scroll - (area.bottom - area.top)); break;
                case SB_PAGEDOWN:   set_scroll(g.scroll + (area.bottom - area.top)); break;
                case SB_THUMBTRACK: set_scroll(info.nTrackPos); break;
                default: break;
            }
            return 0;
        }

        case WM_KEYDOWN:
            press_key(wparam);
            return 0;

        case WM_WMSTACK_CAPTURED:
            captured((UINT)wparam, (UINT)lparam);
            return 0;

        case WM_COMMAND:
            if (HIWORD(wparam) == EN_KILLFOCUS && (HWND)lparam == g.edit) {
                PostMessageW(hwnd, WM_EDIT_LEFT, 0, lparam);
            }
            return 0;

        case WM_EDIT_LEFT:
            if ((HWND)lparam == g.edit && GetFocus() != g.edit) {
                close_edit(true);
            }
            return 0;

        case WM_CTLCOLOREDIT: {
            static HBRUSH brush = nullptr;
            Theme theme = current_theme();
            if (brush != nullptr) DeleteObject(brush);
            brush = CreateSolidBrush(theme.field);
            SetTextColor((HDC)wparam, theme.text);
            SetBkColor((HDC)wparam, theme.field);
            return (LRESULT)brush;
        }

        case WM_TIMER:
            if (wparam == IDT_SAVE) {
                save_pending(true);
            }
            return 0;

        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE) {
                stop_capture();
            }
            break; // Gives the window the keyboard focus

        case WM_CLOSE:
            destroy(true);
            return 0;

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

void settings_init(void (*reload)(void)) {
    g_reload = reload;
}

void settings_config_changed(const char *error) {
    if (g.hwnd == nullptr) {
        return;
    }
    g.file_error[0] = L'\0';
    if (error != nullptr) {
        char message[320] = {};
        snprintf(message, sizeof(message), "wmstack.toml was not applied: %s", error);
        widen(message, g.file_error, 256);
    } else if (g.is_error) {
        g.message[0] = L'\0'; // What was wrong with the file is fixed
        g.is_error   = false;
    }
    if (g.has_draft && g.open_rule >= 0) {
        g.open_rule = (int)config_get()->rule_count; // Rules may have been added before it
    } else if (g.open_rule >= (int)config_get()->rule_count) {
        g.open_rule = -1;
    }
    if (g.pending_path[0] == '\0' && !g.animating) {
        g.knob_path[0] = '\0'; // The file says where it is
    }
    build();
    aim(true);
}

bool settings_open(HMONITOR hmon) {
    if (g.hwnd != nullptr) {
        DWORD cloaked = 0;
        DwmGetWindowAttribute(g.hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
        if (cloaked == 0) {
            if (IsIconic(g.hwnd)) ShowWindow(g.hwnd, SW_RESTORE);
            hooks_take_focus(g.hwnd);
            return true;
        }
        destroy(true); // On another virtual desktop: open it on this one
    }
    HINSTANCE   hinst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc    = {
        .cbSize        = sizeof(wc),
        .style         = CS_DBLCLKS,
        .lpfnWndProc   = settings_wnd_proc,
        .hInstance     = hinst,
        .hIcon         = LoadIconW(hinst, MAKEINTRESOURCEW(IDI_WMSTACK)),
        .hCursor       = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW),
        .lpszClassName = SETTINGS_CLASS_NAME,
    };
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    MONITORINFO info = { .cbSize = sizeof(info) };
    if (hmon == nullptr || !GetMonitorInfoW(hmon, &info)) {
        hmon = MonitorFromPoint((POINT){}, MONITOR_DEFAULTTOPRIMARY);
        GetMonitorInfoW(hmon, &info);
    }
    UINT dpi = 96, dpi_y = 96;
    GetDpiForMonitor(hmon, MDT_EFFECTIVE_DPI, &dpi, &dpi_y);
    int  work_w = info.rcWork.right - info.rcWork.left, work_h = info.rcWork.bottom - info.rcWork.top;
    int  w = (int)fmin(MulDiv(920, (int)dpi, 96), work_w), h = (int)fmin(MulDiv(760, (int)dpi, 96), work_h);
    HWND previous = GetForegroundWindow();
    HWND hwnd     = CreateWindowExW(0, SETTINGS_CLASS_NAME, L"WMStack Settings", WS_OVERLAPPEDWINDOW | WS_VSCROLL | WS_CLIPCHILDREN,
                                    info.rcWork.left + (work_w - w) / 2, info.rcWork.top + (work_h - h) / 2, w, h, nullptr, nullptr, hinst, nullptr);
    if (hwnd == nullptr) {
        return false;
    }
    g = (typeof(g)){ .hwnd = hwnd, .previous = previous, .dpi = dpi, .monitor = hmon, .page = g_last_page, .focus = -1, .hover = -1, .hover_page = -1, .open_rule = -1 };
    zones_add_internal_window(hwnd);
    make_fonts();
    apply_theme(hwnd);
    build();
    aim(false);
    // Not ShowWindow: the first one follows how WMStack itself was started, such as minimized
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_SHOWWINDOW);
    hooks_take_focus(hwnd);
    overlay_request_sync();
    return true;
}

void settings_toggle(HMONITOR hmon) {
    if (g.hwnd != nullptr && GetForegroundWindow() == g.hwnd) {
        destroy(true);
    } else {
        settings_open(hmon);
    }
}

void settings_close(void) {
    destroy(false);
}
