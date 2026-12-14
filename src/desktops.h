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

#endif // WMSTACK_DESKTOPS_H
