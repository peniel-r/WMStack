#include "desktops.h"

#define COBJMACROS
#include <objbase.h>
#include <shobjidl.h>
#include <stdio.h>
#include <string.h>

static const wchar_t *VIRTUAL_DESKTOPS_KEY =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\VirtualDesktops";

static IVirtualDesktopManager *g_manager = nullptr;
static bool g_com_initialized = false;
// Once Explorer has reported CurrentVirtualDesktop, absence is no longer evidence
// of a session that has never switched. Keep this across live disable/re-enable.
static bool g_allow_primary_fallback = true;

typedef enum {
    DESKTOP_ID_ABSENT,
    DESKTOP_ID_VALID,
    DESKTOP_ID_INVALID,
} DesktopIdResult;

static bool valid_desktop_id(const GUID *id) {
    return id != nullptr && memcmp(id, &GUID_NULL, sizeof(*id)) != 0;
}

// COM cannot make an outgoing call while servicing an unreplied synchronous send.
static bool can_call_manager(void) {
    return g_manager != nullptr &&
           (InSendMessageEx(nullptr) & (ISMEX_SEND | ISMEX_CALLBACK)) == 0;
}

bool desktops_init(void) {
    if (g_manager != nullptr) {
        return true;
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) {
        return false;
    }
    g_com_initialized = true;

    hr = CoCreateInstance(&CLSID_VirtualDesktopManager, nullptr, CLSCTX_INPROC_SERVER,
                          &IID_IVirtualDesktopManager, (void **)&g_manager);
    if (FAILED(hr)) {
        desktops_shutdown();
        return false;
    }
    return true;
}

void desktops_shutdown(void) {
    if (g_manager != nullptr) {
        IVirtualDesktopManager_Release(g_manager);
        g_manager = nullptr;
    }
    if (g_com_initialized) {
        g_com_initialized = false;
        CoUninitialize();
    }
}

static DesktopIdResult read_current_id(const wchar_t *path, GUID *out) {
    HKEY key = nullptr;
    LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_QUERY_VALUE, &key);
    if (rc != ERROR_SUCCESS) {
        return (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND)
            ? DESKTOP_ID_ABSENT : DESKTOP_ID_INVALID;
    }

    GUID id = {};
    DWORD type = 0;
    DWORD size = sizeof(id);
    rc = RegQueryValueExW(key, L"CurrentVirtualDesktop", nullptr, &type, (BYTE *)&id, &size);
    RegCloseKey(key);

    if (rc == ERROR_FILE_NOT_FOUND || (rc == ERROR_SUCCESS && type == REG_BINARY && size == 0)) {
        return DESKTOP_ID_ABSENT;
    }
    if (rc != ERROR_SUCCESS || type != REG_BINARY || size != sizeof(id) || !valid_desktop_id(&id)) {
        return DESKTOP_ID_INVALID;
    }
    *out = id;
    return DESKTOP_ID_VALID;
}

static bool read_first_desktop_id(GUID *out) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, VIRTUAL_DESKTOPS_KEY, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }

    DWORD type = 0;
    DWORD capacity = 0;
    LONG rc = RegQueryValueExW(key, L"VirtualDesktopIDs", nullptr, &type, nullptr, &capacity);
    if (rc != ERROR_SUCCESS || type != REG_BINARY || capacity < sizeof(GUID) || capacity % sizeof(GUID) != 0) {
        RegCloseKey(key);
        return false;
    }

    GUID first = {};
    BYTE *buffer = (BYTE *)&first;
    if (capacity > sizeof(first)) {
        buffer = HeapAlloc(GetProcessHeap(), 0, capacity);
        if (buffer == nullptr) {
            RegCloseKey(key);
            return false;
        }
    }

    DWORD size = capacity;
    rc = RegQueryValueExW(key, L"VirtualDesktopIDs", nullptr, &type, buffer, &size);
    RegCloseKey(key);
    bool valid = rc == ERROR_SUCCESS && type == REG_BINARY && size == capacity;
    if (valid) {
        if (buffer != (BYTE *)&first) {
            memcpy(&first, buffer, sizeof(first));
        }
        valid = valid_desktop_id(&first);
    }
    if (buffer != (BYTE *)&first) {
        HeapFree(GetProcessHeap(), 0, buffer);
    }
    if (valid) {
        *out = first;
    }
    return valid;
}

bool desktops_get_current_id(GUID *out) {
    if (out == nullptr || g_manager == nullptr) {
        return false;
    }

    // Windows 11 persists this globally; Windows 10 persists it per session.
    // Neither depends on the foreground HWND, which may be shell or pinned.
    DesktopIdResult result = read_current_id(VIRTUAL_DESKTOPS_KEY, out);
    if (result != DESKTOP_ID_ABSENT) {
        g_allow_primary_fallback = false;
        return result == DESKTOP_ID_VALID;
    }

    DWORD session_id = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session_id)) {
        return false;
    }
    wchar_t session_path[256] = {};
    int n = swprintf(session_path, 256,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SessionInfo\\%lu\\VirtualDesktops",
                     session_id);
    if (n < 0 || n >= 256) {
        return false;
    }
    result = read_current_id(session_path, out);
    if (result != DESKTOP_ID_ABSENT) {
        g_allow_primary_fallback = false;
        return result == DESKTOP_ID_VALID;
    }

    // Explorer writes CurrentVirtualDesktop only after the session's first switch.
    // Only an absent/empty value allows PowerToys' primary-desktop fallback.
    return g_allow_primary_fallback && read_first_desktop_id(out);
}

// Windows 11 keeps the current desktop in the first key, Windows 10 in the second
static struct {
    HKEY   key;
    HANDLE event;
    HANDLE wait;
} g_watches[2] = {};
static HWND g_watch_hwnd = nullptr;
static UINT g_watch_msg  = 0;

static bool arm_watch(size_t i) {
    return RegNotifyChangeKeyValue(g_watches[i].key, FALSE,
                                   REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC,
                                   g_watches[i].event, TRUE) == ERROR_SUCCESS;
}

static VOID CALLBACK watch_callback(PVOID context, [[maybe_unused]] BOOLEAN timed_out) {
    arm_watch((size_t)(uintptr_t)context); // First, so a change right after this one is not missed
    PostMessageW(g_watch_hwnd, g_watch_msg, 0, 0);
}

bool desktops_watch(HWND notify, UINT msg) {
    desktops_unwatch();
    g_watch_hwnd = notify;
    g_watch_msg  = msg;

    DWORD session_id = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session_id);
    wchar_t session_path[256] = {};
    swprintf(session_path, 256,
             L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SessionInfo\\%lu\\VirtualDesktops", session_id);
    const wchar_t *paths[2] = { VIRTUAL_DESKTOPS_KEY, session_path };
    bool any = false;
    for (size_t i = 0; i < 2; i++) {
        if (RegOpenKeyExW(HKEY_CURRENT_USER, paths[i], 0, KEY_NOTIFY, &g_watches[i].key) != ERROR_SUCCESS) {
            g_watches[i].key = nullptr;
            continue;
        }
        g_watches[i].event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (g_watches[i].event != nullptr && arm_watch(i) &&
            RegisterWaitForSingleObject(&g_watches[i].wait, g_watches[i].event, watch_callback,
                                        (PVOID)(uintptr_t)i, INFINITE, WT_EXECUTEDEFAULT)) {
            GUID id = {};
            any |= read_current_id(paths[i], &id) == DESKTOP_ID_VALID;
        }
    }
    return any;
}

void desktops_unwatch(void) {
    for (size_t i = 0; i < 2; i++) {
        if (g_watches[i].wait != nullptr) {
            UnregisterWaitEx(g_watches[i].wait, INVALID_HANDLE_VALUE); // Waits for a running callback
        }
        if (g_watches[i].key != nullptr) {
            RegCloseKey(g_watches[i].key);
        }
        if (g_watches[i].event != nullptr) {
            CloseHandle(g_watches[i].event);
        }
        g_watches[i] = (typeof(g_watches[i])){};
    }
}

bool desktops_get_window_id(HWND hwnd, GUID *out) {
    if (hwnd == nullptr || out == nullptr || !can_call_manager()) {
        return false;
    }
    GUID id = {};
    HRESULT hr = IVirtualDesktopManager_GetWindowDesktopId(g_manager, hwnd, &id);
    if (FAILED(hr) || !valid_desktop_id(&id)) {
        return false;
    }
    *out = id;
    return true;
}

bool desktops_is_window_current(HWND hwnd) {
    if (hwnd == nullptr || !can_call_manager()) {
        return false;
    }
    BOOL current = FALSE;
    return SUCCEEDED(IVirtualDesktopManager_IsWindowOnCurrentVirtualDesktop(g_manager, hwnd, &current)) && current;
}

bool desktops_move_internal_window(HWND hwnd, const GUID *id) {
    if (hwnd == nullptr || !valid_desktop_id(id) || !can_call_manager()) {
        return false;
    }
    DWORD process_id = 0;
    if (GetWindowThreadProcessId(hwnd, &process_id) == 0 || process_id != GetCurrentProcessId()) {
        return false;
    }
    return SUCCEEDED(IVirtualDesktopManager_MoveWindowToDesktop(g_manager, hwnd, id));
}
