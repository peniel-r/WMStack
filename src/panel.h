#ifndef WMSTACK_PANEL_H
#define WMSTACK_PANEL_H

#include "zones.h"

// Small pop-up lists: the windows of a stack, or the layouts of a monitor. They close when they
// lose the focus.
bool panel_show_stack(HMONITOR hmon, size_t zone_idx); // False if there is nothing to choose from
bool panel_show_layouts(HMONITOR hmon, POINT anchor);  // Opens above the anchor (the tray icon)
void panel_close(void);                                // Gives the focus back
bool panel_is_open(void);
bool panel_step(void); // One frame of its fade; true while it needs more
bool panel_closed_just_now(void);                      // Clicking the tray icon again closed it
bool panel_handle_action(HotkeyAction action);         // True if the open panel used the shortcut
HWND panel_get_hwnd(void);

// 32-bit menu picture of a layout. The caller deletes it.
HBITMAP panel_create_layout_bitmap(LayoutId layout, int width, int height, bool dark);
bool panel_system_uses_dark(void);

#endif // WMSTACK_PANEL_H
