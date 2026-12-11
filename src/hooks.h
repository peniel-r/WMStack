#ifndef WMSTACK_HOOKS_H
#define WMSTACK_HOOKS_H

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

typedef enum HotkeyId : int {
    HK_NONE         = 0,
    HK_SNAP_LEFT    = 1,
    HK_SNAP_RIGHT   = 2,
    HK_CYCLE_PREV   = 3,
    HK_CYCLE_NEXT   = 4,
    HK_CYCLE_LAYOUT = 5,
    HK_SNAP_ZONE_1  = 6,
    HK_SNAP_ZONE_2  = 7,
    HK_SNAP_ZONE_3  = 8,
    HK_SNAP_ZONE_4  = 9,
    HK_QUIT         = 10,
} HotkeyId;

constexpr UINT WM_WMSTACK_HOTKEY = WM_APP + 0x42;

void hooks_disable_windows_snap(void);
void hooks_restore_windows_snap(void);
void hooks_set_override_windows_snap(bool enable);
bool hooks_get_override_windows_snap(void);
void hooks_set_drag_modifier(UINT vk);

bool hooks_init(bool override_windows_snap, UINT drag_modifier_vk);
void hooks_shutdown(void);

#endif // WMSTACK_HOOKS_H
