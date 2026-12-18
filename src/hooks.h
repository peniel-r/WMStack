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

constexpr UINT WM_WMSTACK_HOTKEY = WM_APP + 0x42;

void hooks_disable_windows_snap(void);
void hooks_restore_windows_snap(void);
void hooks_set_override_windows_snap(bool enable);
bool hooks_get_override_windows_snap(void);
void hooks_set_drag_modifier(UINT vk);
bool hooks_set_focus_follows_mouse(bool enable, UINT delay_ms);
void hooks_restore_focus_follows_mouse(void);

bool hooks_init(bool override_windows_snap, UINT drag_modifier_vk);
void hooks_shutdown(void);

// Synchronize desktop state before managed operations; unknown identity fails closed.
bool hooks_sync_virtual_desktop(void);
void hooks_cancel_drag(void);

#endif // WMSTACK_HOOKS_H
