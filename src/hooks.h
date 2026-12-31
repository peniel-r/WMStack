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

// wparam: HotkeyAction. lparam: 1 if the key is being held down; call hooks_repeat_done() after it.
constexpr UINT WM_WMSTACK_HOTKEY = WM_APP + 0x42;

// Marks keystrokes sent by WMStack itself, which the keyboard hook lets through
constexpr ULONG_PTR WMSTACK_SYNTHETIC_TAG = 0x574D5354u; // 'WMST'

// Gives a window the keyboard focus, also after a shortcut that Windows did not see
bool hooks_take_focus(HWND hwnd);

void hooks_disable_windows_snap(void);
void hooks_restore_windows_snap(void);
void hooks_set_override_windows_snap(bool enable);
bool hooks_get_override_windows_snap(void);
void hooks_set_drag_modifier(UINT vk);
bool hooks_set_focus_follows_mouse(bool enable, UINT delay_ms);
void hooks_restore_focus_follows_mouse(void);

bool hooks_init(bool override_windows_snap, UINT drag_modifier_vk);
void hooks_shutdown(void);
// The next shortcut pressed goes to `hwnd` as WM_WMSTACK_CAPTURED (modifiers, key) instead of doing
// anything. nullptr stops waiting.
constexpr UINT WM_WMSTACK_CAPTURED = WM_APP + 0x43;
void hooks_capture_shortcut(HWND hwnd);
void hooks_apply_keybindings(void); // Take over the shortcuts of the current config
void hooks_repeat_done(void);

// Synchronize desktop state before managed operations; unknown identity fails closed.
bool hooks_sync_virtual_desktop(void);
void hooks_cancel_drag(void);

// Around anything that places windows: window events that arrive in between are handled at the end
void hooks_begin_work(void);
void hooks_end_work(void);
bool hooks_is_busy(void); // Timers that place or read windows wait until it is false

#endif // WMSTACK_HOOKS_H
