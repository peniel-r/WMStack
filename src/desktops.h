#ifndef WMSTACK_DESKTOPS_H
#define WMSTACK_DESKTOPS_H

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

bool desktops_init(void);
void desktops_shutdown(void);
bool desktops_get_current_id(GUID *out);
bool desktops_get_window_id(HWND hwnd, GUID *out);
bool desktops_is_window_current(HWND hwnd);
bool desktops_move_internal_window(HWND hwnd, const GUID *id);

// Post `msg` to `notify` whenever Explorer records a desktop switch. Returns false while it is not
// known where Explorer does so, which can be the case until the first switch of a session.
bool desktops_watch(HWND notify, UINT msg);
void desktops_unwatch(void);

#endif // WMSTACK_DESKTOPS_H
