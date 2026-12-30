#ifndef WMSTACK_OVERLAY_H
#define WMSTACK_OVERLAY_H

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

bool overlay_init(HINSTANCE hinstance);
void overlay_shutdown(void);

HWND overlay_get_hwnd(void);
bool overlay_is_visible(void);

void overlay_show_zones(HMONITOR hmon, int hovered_zone_idx);
void overlay_flash_layout(HMONITOR hmon);
void overlay_show_workspace(HMONITOR hmon); // After switching; an empty one shows its zones for a moment
void overlay_update_selection_border(void); // Refresh only; never brings back an autohidden border
void overlay_reveal_selection_border(void); // Refresh after a WMStack action; restarts the autohide timer
void overlay_track_selection_border(void);  // Refresh in place, without gliding: the zone follows the mouse
void overlay_request_sync(void);            // Something may have changed; look shortly, once per burst
COLORREF overlay_accent_color(void);
HICON overlay_window_icon(HWND hwnd);       // Belongs to the window
void overlay_on_focus_changed(HWND focused); // Reveal if another window took the focus, otherwise refresh
void overlay_show_explicit_selection(void); // Also outlines an empty zone while an unmanaged window is focused
void overlay_hide_selection_border(void);
void overlay_show_stack_indicator(HMONITOR hmon, size_t zone_idx);
void overlay_show_stack_indicator_for_selected(void);
void overlay_hide_stack_badges(void);
void overlay_invalidate_cache(void);
void overlay_hide(void);

#endif // WMSTACK_OVERLAY_H
