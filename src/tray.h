#ifndef WMSTACK_TRAY_H
#define WMSTACK_TRAY_H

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

constexpr UINT WM_WMSTACK_CONFIG_CHANGED = WM_APP + 0x53;

typedef struct {
    void (*on_reload_config)(void);
    void (*on_auto_reload_config)(void);
    void (*on_emergency_restore)(void);
    void (*on_end_session)(void); // Windows signs out or shuts down; on_emergency_restore if not set
} TrayCallbacks;

bool tray_init(HINSTANCE hinstance, const char *version, TrayCallbacks callbacks);
void tray_shutdown(void);

bool tray_enable_dark_menus(void); // Menus follow the app theme from now on; true if that is dark
HWND tray_get_hwnd(void);
void tray_notify(const wchar_t *title, const wchar_t *message, bool is_error);

#endif // WMSTACK_TRAY_H
