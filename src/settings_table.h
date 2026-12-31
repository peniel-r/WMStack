#ifndef WMSTACK_SETTINGS_TABLE_H
#define WMSTACK_SETTINGS_TABLE_H

// What the Settings screen shows, in this order. tests/desktop_config.c checks that nothing is missing.

#include "config.h"

typedef enum {
    PAGE_LAYOUTS,
    PAGE_WINDOWS,
    PAGE_MOUSE,
    PAGE_APPEARANCE,
    PAGE_SHORTCUTS,
    PAGE_RULES,
    PAGE_EXCLUSIONS,
    PAGE_COUNT
} SettingsPage;

typedef struct {
    SettingsPage   page;
    const wchar_t *heading; // Starts a group
    const char    *path;
    const wchar_t *label;
    const wchar_t *help;
    double         step;    // For numbers
    const char    *choices; // value=Label|value=Label
} Setting;

static const Setting SETTINGS[] = {
    { PAGE_LAYOUTS, L"Default layout", "general.default_layout", L"Default layout",
      L"For monitors that have no layout yet. Choosing one also switches this monitor to it.", 0, nullptr },
    { PAGE_LAYOUTS, L"Sizes and spacing", "general.remember_layouts", L"Remember layouts",
      L"Keep each monitor's layout and zone sizes after a restart.", 0, nullptr },
    { PAGE_LAYOUTS, nullptr, "spacing.zone_gap_px", L"Gap between zones", L"In pixels. Has no effect on Uniwindow.", 1, nullptr },
    { PAGE_LAYOUTS, nullptr, "spacing.edge_padding", L"Space at the screen edges",
      L"In pixels, such as 12px, or as a share of the screen, such as 2%.", 0, nullptr },
    { PAGE_LAYOUTS, nullptr, "general.uniwindow_padding_px", L"Uniwindow padding",
      L"In pixels. Used while the space at the screen edges is 0px.", 5, nullptr },
    { PAGE_LAYOUTS, nullptr, "general.resize_step", L"Keyboard resize step",
      L"How far a shortcut moves the edge of a zone. 0.05 is 5% of the screen.", 0.01, nullptr },

    { PAGE_WINDOWS, L"Tiling", "general.auto_arrange", L"Arrange open windows",
      L"At the start, when the layout changes and when settings are applied.", 0, nullptr },
    { PAGE_WINDOWS, nullptr, "general.auto_tile_new", L"Tile new windows", L"Put each window you open in a zone.", 0, nullptr },
    { PAGE_WINDOWS, nullptr, "general.stacked_windows", L"Windows behind the active one",
      L"Hidden windows leave Alt+Tab and the taskbar. The others stay there, but can show through transparent windows.", 0,
      "hidden=Hidden|behind=Behind it" },
    { PAGE_WINDOWS, nullptr, "general.hide_title_bars", L"Hide title bars",
      L"Of tiled windows. Apps that draw their own title bar keep it.", 0, nullptr },
    { PAGE_WINDOWS, L"Windows features", "general.override_windows_snap", L"Override Windows Snap",
      L"Turn off Windows' own snapping while WMStack runs.", 0, nullptr },
    { PAGE_WINDOWS, nullptr, "general.virtual_desktops", L"Separate virtual desktops",
      L"Each desktop has its own layouts and stacks. Changing this clears all stacks.", 0, nullptr },
    { PAGE_WINDOWS, L"After a restart", "general.restore_session", L"Put windows back",
      L"Reopened windows are matched by app and title, so WMStack also saves window titles for that.", 0,
      "off=Off|running=Windows still open|reopened=Reopened windows too" },
    { PAGE_WINDOWS, nullptr, "general.restore_session_wait", L"Wait for reopened windows", L"In seconds.", 10, nullptr },
    { PAGE_WINDOWS, L"Configuration file", "general.watch_config", L"Apply the file when it is saved",
      L"Changes made on this screen are always applied at once.", 0, nullptr },

    { PAGE_MOUSE, L"Dragging", "general.drag_modifier", L"Key to show the zones", L"Hold it while you drag a window.", 0,
      "shift=Shift|ctrl=Ctrl|alt=Alt" },
    { PAGE_MOUSE, nullptr, "general.drag_without_modifier", L"Dragging without that key", L"What happens to a tiled window.", 0,
      "snap_back=Return to its zone|float=Float|ignore=Stay there" },
    { PAGE_MOUSE, L"Focus", "general.focus_follows_mouse", L"Focus follows the mouse",
      L"Focus the window under the mouse without a click.", 0, nullptr },
    { PAGE_MOUSE, nullptr, "general.focus_follows_mouse_delay_ms", L"Focus delay",
      L"How long the mouse has to rest on a window, in milliseconds.", 50, nullptr },

    { PAGE_APPEARANCE, L"General", "general.animations", L"Animations",
      L"Also off while \"Animation effects\" is off in Windows.", 0, nullptr },
    { PAGE_APPEARANCE, nullptr, "general.corner_radius", L"Corner radius",
      L"Of the border and the zones: auto matches Windows, or 0 to 32.", 0, nullptr },
    { PAGE_APPEARANCE, L"Selection border", "selection_border.enabled", L"Show the border", L"Around the selected zone.", 0, nullptr },
    { PAGE_APPEARANCE, nullptr, "selection_border.autohide", L"Hide it after a moment",
      L"It comes back when the focus changes or you use WMStack.", 0, nullptr },
    { PAGE_APPEARANCE, nullptr, "selection_border.thickness_px", L"Thickness", L"In pixels.", 1, nullptr },
    { PAGE_APPEARANCE, nullptr, "selection_border.color", L"Color", L"Of the border.", 0, nullptr },
    { PAGE_APPEARANCE, nullptr, "selection_border.alpha", L"Opacity", L"From 0, invisible, to 255.", 5, nullptr },
    { PAGE_APPEARANCE, L"Stack indicator", "stack_indicator.enabled", L"Show the indicator",
      L"When you switch windows in a stack or add one.", 0, nullptr },
    { PAGE_APPEARANCE, nullptr, "stack_indicator.autohide", L"Hide it after a moment",
      L"Otherwise it stays on the selected zone.", 0, nullptr },
    { PAGE_APPEARANCE, nullptr, "stack_indicator.style", L"Style", L"Click a tab to switch to its window.", 0, "pill=Pill|tabs=Tabs" },
    { PAGE_APPEARANCE, nullptr, "stack_indicator.position", L"Position", L"Tabs are always at the top or bottom.", 0,
      "left=Left|right=Right|top-left=Top left|top-right=Top right|bottom-left=Bottom left|bottom-right=Bottom right" },
    { PAGE_APPEARANCE, L"Zone preview", "overlay.flash_duration_ms", L"Preview time",
      L"How long the zones show after you switch layouts, in milliseconds.", 50, nullptr },
    { PAGE_APPEARANCE, nullptr, "overlay.card_margin_px", L"Space around zones", L"In pixels. Used while there is no other spacing.", 1, nullptr },
    { PAGE_APPEARANCE, nullptr, "overlay.active_fill", L"Target zone color", L"The zone a window would be dropped on.", 0, nullptr },
    { PAGE_APPEARANCE, nullptr, "overlay.active_alpha", L"Target zone opacity", L"From 0, invisible, to 255.", 5, nullptr },
    { PAGE_APPEARANCE, nullptr, "overlay.active_border", L"Target zone edge", L"Its color.", 0, nullptr },
    { PAGE_APPEARANCE, nullptr, "overlay.inactive_fill", L"Other zones color", L"All zones except the target.", 0, nullptr },
    { PAGE_APPEARANCE, nullptr, "overlay.inactive_alpha", L"Other zones opacity", L"From 0, invisible, to 255.", 5, nullptr },
    { PAGE_APPEARANCE, nullptr, "overlay.inactive_border", L"Other zones edge", L"Its color.", 0, nullptr },

    { PAGE_EXCLUSIONS, L"Dialogs", "exclusions.exclude_dialogs", L"Leave dialogs alone",
      L"Never tile dialogs, pop-ups and tooltips.", 0, nullptr },
    { PAGE_EXCLUSIONS, L"Programs", "exclusions.processes", L"Add a program", L"File name, such as Taskmgr.exe", 0, nullptr },
    { PAGE_EXCLUSIONS, L"Window titles", "exclusions.titles", L"Add a title", L"Part of a title, such as Picture-in-Picture", 0, nullptr },
    { PAGE_EXCLUSIONS, L"Window classes", "exclusions.classes", L"Add a window class", L"Such as ApplicationFrameWindow", 0, nullptr },
};
constexpr size_t SETTING_COUNT = sizeof(SETTINGS) / sizeof(SETTINGS[0]);

static const wchar_t *const ACTION_LABELS[ACTION_COUNT] = {
    [ACTION_MOVE_LEFT] = L"Move window left", [ACTION_MOVE_RIGHT] = L"Move window right",
    [ACTION_MOVE_UP] = L"Move window up", [ACTION_MOVE_DOWN] = L"Move window down",
    [ACTION_SELECT_LEFT] = L"Select zone to the left", [ACTION_SELECT_RIGHT] = L"Select zone to the right",
    [ACTION_SELECT_UP] = L"Select zone above", [ACTION_SELECT_DOWN] = L"Select zone below",
    [ACTION_CYCLE_PREV] = L"Previous window in the stack", [ACTION_CYCLE_NEXT] = L"Next window in the stack",
    [ACTION_CYCLE_LAYOUT] = L"Next layout",
    [ACTION_SNAP_ZONE_1] = L"Move window to zone 1", [ACTION_SNAP_ZONE_2] = L"Move window to zone 2",
    [ACTION_SNAP_ZONE_3] = L"Move window to zone 3", [ACTION_SNAP_ZONE_4] = L"Move window to zone 4",
    [ACTION_SNAP_ZONE_5] = L"Move window to zone 5", [ACTION_SNAP_ZONE_6] = L"Move window to zone 6",
    [ACTION_SNAP_ZONE_7] = L"Move window to zone 7", [ACTION_SNAP_ZONE_8] = L"Move window to zone 8",
    [ACTION_TOGGLE_FLOAT] = L"Float or tile window", [ACTION_TOGGLE_FULLSCREEN] = L"Fullscreen",
    [ACTION_GROW_LEFT] = L"Grow zone to the left", [ACTION_GROW_RIGHT] = L"Grow zone to the right",
    [ACTION_GROW_UP] = L"Grow zone upward", [ACTION_GROW_DOWN] = L"Grow zone downward",
    [ACTION_SHRINK_LEFT] = L"Shrink zone on the left", [ACTION_SHRINK_RIGHT] = L"Shrink zone on the right",
    [ACTION_SHRINK_UP] = L"Shrink zone at the top", [ACTION_SHRINK_DOWN] = L"Shrink zone at the bottom",
    [ACTION_RESET_LAYOUT] = L"Reset zone sizes", [ACTION_QUIT] = L"Quit WMStack",
    [ACTION_SWAP_LEFT] = L"Swap with the zone to the left", [ACTION_SWAP_RIGHT] = L"Swap with the zone to the right",
    [ACTION_SWAP_UP] = L"Swap with the zone above", [ACTION_SWAP_DOWN] = L"Swap with the zone below",
    [ACTION_LAST_WINDOW] = L"Previously focused window", [ACTION_STACK_PICKER] = L"Choose a window of the stack",
    [ACTION_EDIT_LAYOUT] = L"Edit layout", [ACTION_SETTINGS] = L"Settings",
    [ACTION_CLOSE_WINDOW] = L"Close window", [ACTION_MINIMIZE_WINDOW] = L"Minimize window",
    [ACTION_TOGGLE_MAXIMIZE] = L"Maximize or restore window", [ACTION_TOGGLE_ALWAYS_ON_TOP] = L"Keep window on top",
    [ACTION_TOGGLE_TITLE_BAR] = L"Show or hide title bar",
    [ACTION_SEND_TO_NEXT_MONITOR] = L"Send window to the next monitor",
    [ACTION_SEND_TO_PREV_MONITOR] = L"Send window to the previous monitor",
    [ACTION_WORKSPACE_1 + 0] = L"Workspace 1", [ACTION_WORKSPACE_1 + 1] = L"Workspace 2", [ACTION_WORKSPACE_1 + 2] = L"Workspace 3",
    [ACTION_WORKSPACE_1 + 3] = L"Workspace 4", [ACTION_WORKSPACE_1 + 4] = L"Workspace 5", [ACTION_WORKSPACE_1 + 5] = L"Workspace 6",
    [ACTION_WORKSPACE_1 + 6] = L"Workspace 7", [ACTION_WORKSPACE_1 + 7] = L"Workspace 8", [ACTION_WORKSPACE_1 + 8] = L"Workspace 9",
    [ACTION_SEND_TO_WORKSPACE_1 + 0] = L"Send window to workspace 1", [ACTION_SEND_TO_WORKSPACE_1 + 1] = L"Send window to workspace 2",
    [ACTION_SEND_TO_WORKSPACE_1 + 2] = L"Send window to workspace 3", [ACTION_SEND_TO_WORKSPACE_1 + 3] = L"Send window to workspace 4",
    [ACTION_SEND_TO_WORKSPACE_1 + 4] = L"Send window to workspace 5", [ACTION_SEND_TO_WORKSPACE_1 + 5] = L"Send window to workspace 6",
    [ACTION_SEND_TO_WORKSPACE_1 + 6] = L"Send window to workspace 7", [ACTION_SEND_TO_WORKSPACE_1 + 7] = L"Send window to workspace 8",
    [ACTION_SEND_TO_WORKSPACE_1 + 8] = L"Send window to workspace 9",
    [ACTION_NEXT_WORKSPACE] = L"Next workspace with windows", [ACTION_PREV_WORKSPACE] = L"Previous workspace with windows",
    [ACTION_LAST_WORKSPACE] = L"Last used workspace",
};

#endif // WMSTACK_SETTINGS_TABLE_H
