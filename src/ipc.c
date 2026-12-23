#include "ipc.h"
#include "hooks.h"
#include "overlay.h"
#include "zones.h"

#include <aclapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HANDLE g_ipc_thread       = nullptr;
static HANDLE g_ipc_stop_event   = nullptr;
static HANDLE g_ipc_pipe         = INVALID_HANDLE_VALUE;
static DWORD  g_ipc_main_tid     = 0;

static void get_pipe_name(wchar_t *out, size_t cap) {
    DWORD session_id = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session_id);
    swprintf(out, cap, L"\\\\.\\pipe\\wmstack-%lu", session_id);
}

static IpcRequest *request_create(void) {
    IpcRequest *req = calloc(1, sizeof(*req));
    if (req == nullptr) {
        return nullptr;
    }
    req->refs       = 1;
    req->done_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (req->done_event == nullptr) {
        free(req);
        return nullptr;
    }
    return req;
}

static void request_release(IpcRequest *req) {
    if (InterlockedDecrement(&req->refs) == 0) {
        CloseHandle(req->done_event);
        free(req);
    }
}

// Append formatted text; on truncation the position stops at the terminator, never past the buffer
static size_t json_appendf(char *dst, size_t cap, size_t pos, const char *fmt, ...) {
    if (pos + 1 >= cap) {
        return pos;
    }
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(dst + pos, cap - pos, fmt, args);
    va_end(args);
    if (n < 0) {
        return pos;
    }
    return ((size_t)n < cap - pos) ? pos + (size_t)n : cap - 1;
}

static size_t json_append_escaped(char *dst, size_t cap, size_t pos, const char *s) {
    if (pos + 2 >= cap) {
        return pos;
    }
    dst[pos++] = '"';
    for (const unsigned char *p = (const unsigned char *)s; p != nullptr && *p != '\0'; p++) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') {
            if (pos + 2 >= cap) break;
            dst[pos++] = '\\';
            dst[pos++] = (char)c;
        } else if (c == '\n') {
            if (pos + 2 >= cap) break;
            dst[pos++] = '\\';
            dst[pos++] = 'n';
        } else if (c == '\r') {
            if (pos + 2 >= cap) break;
            dst[pos++] = '\\';
            dst[pos++] = 'r';
        } else if (c == '\t') {
            if (pos + 2 >= cap) break;
            dst[pos++] = '\\';
            dst[pos++] = 't';
        } else if (c < 0x20) {
            if (pos + 6 >= cap) break;
            pos += (size_t)snprintf(dst + pos, cap - pos, "\\u%04x", (unsigned)c);
        } else {
            if (pos + 1 >= cap) break;
            dst[pos++] = (char)c;
        }
    }
    if (pos + 1 < cap) {
        dst[pos++] = '"';
    }
    if (pos < cap) {
        dst[pos] = '\0';
    }
    return pos;
}

static size_t json_append_wide(char *dst, size_t cap, size_t pos, const wchar_t *ws) {
    char utf8[512] = {};
    if (ws != nullptr && ws[0] != L'\0') {
        WideCharToMultiByte(CP_UTF8, 0, ws, -1, utf8, sizeof(utf8), nullptr, nullptr);
        utf8[sizeof(utf8) - 1] = '\0';
    }
    return json_append_escaped(dst, cap, pos, utf8);
}

static bool json_extract_string(const char *json, const char *key, char *out, size_t cap) {
    if (json == nullptr || key == nullptr || out == nullptr || cap == 0) {
        return false;
    }
    out[0] = '\0';

    char pattern[64] = {};
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(json, pattern);
    if (p == nullptr) {
        return false;
    }
    p += strlen(pattern);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') {
        return false;
    }
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') {
        return false;
    }
    p++;

    size_t used = 0;
    while (*p != '\0' && *p != '"') {
        char ch = *p++;
        if (ch == '\\') {
            if (*p == '\0') break;
            char esc = *p++;
            switch (esc) {
                case 'n': ch = '\n'; break;
                case 'r': ch = '\r'; break;
                case 't': ch = '\t'; break;
                default:  ch = esc;  break;
            }
        }
        if (used + 1 < cap) {
            out[used++] = ch;
        }
    }
    out[used] = '\0';
    return (*p == '"');
}

static bool parse_direction(const char *arg, int *out_dx, int *out_dy) {
    if (arg == nullptr) return false;
    if (_stricmp(arg, "left") == 0)  { *out_dx = -1; *out_dy =  0; return true; }
    if (_stricmp(arg, "right") == 0) { *out_dx =  1; *out_dy =  0; return true; }
    if (_stricmp(arg, "up") == 0)    { *out_dx =  0; *out_dy = -1; return true; }
    if (_stricmp(arg, "down") == 0)  { *out_dx =  0; *out_dy =  1; return true; }
    return false;
}

static void build_query_reply(char *reply, size_t cap) {
    size_t pos = 0;
    pos = json_appendf(reply, cap, pos, "{\"monitors\":[");

    size_t slot_count   = zones_get_monitor_slot_count();
    bool   first_mon    = true;
    for (size_t m = 0; m < slot_count && pos + 64 < cap; m++) {
        MonitorZones *mon = zones_get_monitor_at(m);
        if (mon == nullptr || !mon->connected) {
            continue;
        }
        if (!first_mon) {
            pos = json_appendf(reply, cap, pos, ",");
        }
        first_mon = false;

        pos = json_appendf(reply, cap, pos, "{\"device\":");
        pos = json_append_wide(reply, cap, pos, mon->device_name);
        pos = json_appendf(reply, cap, pos, ",\"layout\":");
        pos = json_append_wide(reply, cap, pos, zones_layout_name(mon->layout));
        pos = json_appendf(reply, cap, pos, ",\"zones\":[");

        for (size_t z = 0; z < mon->zone_count && pos + 64 < cap; z++) {
            const ZoneStack *zs = &mon->zones[z];
            wchar_t title[256]  = {};
            if (zs->count > 0 && zs->active_idx < zs->count) {
                HWND hw = zs->windows[zs->active_idx];
                if (hw != nullptr && IsWindow(hw)) {
                    GetWindowTextW(hw, title, 256);
                }
            }
            if (z > 0) {
                pos = json_appendf(reply, cap, pos, ",");
            }
            pos = json_appendf(reply, cap, pos, "{\"count\":%zu,\"active\":", zs->count);
            pos = json_append_wide(reply, cap, pos, title);
            pos = json_appendf(reply, cap, pos, "}");
        }
        pos = json_appendf(reply, cap, pos, "]}");
    }

    json_appendf(reply, cap, pos, "]}\n");
}

static void dispatch_request(IpcRequest *req, void (*on_reload)(void)) {
    char cmd[64]  = {};
    char arg[128] = {};
    if (!json_extract_string(req->request, "cmd", cmd, sizeof(cmd))) {
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":false,\"error\":\"missing cmd\"}\n");
        return;
    }
    json_extract_string(req->request, "arg", arg, sizeof(arg));

    if (_stricmp(cmd, "query") == 0) {
        hooks_sync_virtual_desktop();
        build_query_reply(req->reply, sizeof(req->reply));
        return;
    }

    if (_stricmp(cmd, "reload") == 0) {
        if (on_reload != nullptr) {
            on_reload();
        }
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":true}\n");
        return;
    }

    if (_stricmp(cmd, "quit") == 0) {
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":true}\n");
        PostQuitMessage(0);
        return;
    }

    if (!hooks_sync_virtual_desktop()) {
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":false,\"error\":\"virtual desktop unavailable\"}\n");
        return;
    }

    HWND     active = GetForegroundWindow();
    HMONITOR hmon   = zones_get_target_monitor(active);

    bool ok        = true;
    const char *err = nullptr;

    if (_stricmp(cmd, "layout") == 0) {
        if (zones_set_layout_by_name(hmon, arg)) {
            overlay_update_selection_border();
            overlay_flash_layout(hmon);
        } else {
            ok  = false;
            err = "unknown layout";
        }
    } else if (_stricmp(cmd, "snap") == 0) {
        int z = atoi(arg);
        if (z >= 1 && z <= (int)CONFIG_MAX_ZONES) {
            zones_add_window(hmon, (size_t)(z - 1), active);
            overlay_update_selection_border();
        } else {
            ok  = false;
            err = "zone must be 1..8";
        }
    } else if (_stricmp(cmd, "cycle") == 0) {
        if (_stricmp(arg, "prev") == 0) {
            zones_cycle_active_stack(active, -1);
            overlay_update_selection_border();
        } else if (_stricmp(arg, "next") == 0) {
            zones_cycle_active_stack(active, 1);
            overlay_update_selection_border();
        } else if (_stricmp(arg, "layout") == 0) {
            zones_cycle_layout(hmon);
            overlay_update_selection_border();
            overlay_flash_layout(hmon);
        } else {
            ok  = false;
            err = "cycle expects prev, next, or layout";
        }
    } else if (_stricmp(cmd, "move") == 0) {
        int dx = 0, dy = 0;
        if (parse_direction(arg, &dx, &dy)) {
            zones_move_window_direction(active, dx, dy);
            overlay_update_selection_border();
        } else {
            ok  = false;
            err = "direction must be left, right, up, or down";
        }
    } else if (_stricmp(cmd, "select") == 0) {
        int dx = 0, dy = 0;
        if (parse_direction(arg, &dx, &dy)) {
            zones_select_direction(dx, dy);
            overlay_show_explicit_selection();
        } else {
            ok  = false;
            err = "direction must be left, right, up, or down";
        }
    } else if (_stricmp(cmd, "grow") == 0) {
        int dx = 0, dy = 0;
        if (parse_direction(arg, &dx, &dy)) {
            zones_resize_zone(hmon, dx, dy, true);
            overlay_update_selection_border();
        } else {
            ok  = false;
            err = "direction must be left, right, up, or down";
        }
    } else if (_stricmp(cmd, "shrink") == 0) {
        int dx = 0, dy = 0;
        if (parse_direction(arg, &dx, &dy)) {
            zones_resize_zone(hmon, dx, dy, false);
            overlay_update_selection_border();
        } else {
            ok  = false;
            err = "direction must be left, right, up, or down";
        }
    } else if (_stricmp(cmd, "reset") == 0 || _stricmp(cmd, "reset_layout") == 0) {
        zones_reset_layout(hmon);
        overlay_update_selection_border();
    } else if (_stricmp(cmd, "float") == 0 || _stricmp(cmd, "toggle_float") == 0) {
        zones_toggle_float(active);
        overlay_update_selection_border();
    } else if (_stricmp(cmd, "fullscreen") == 0 || _stricmp(cmd, "toggle_fullscreen") == 0) {
        zones_toggle_fullscreen(active);
        overlay_update_selection_border();
    } else if (_stricmp(cmd, "move_left") == 0)   { zones_move_window_direction(active, -1,  0); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "move_right") == 0)    { zones_move_window_direction(active,  1,  0); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "move_up") == 0)       { zones_move_window_direction(active,  0, -1); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "move_down") == 0)     { zones_move_window_direction(active,  0,  1); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "select_left") == 0)   { zones_select_direction(-1,  0); overlay_show_explicit_selection(); }
    else if (_stricmp(cmd, "select_right") == 0)  { zones_select_direction( 1,  0); overlay_show_explicit_selection(); }
    else if (_stricmp(cmd, "select_up") == 0)     { zones_select_direction( 0, -1); overlay_show_explicit_selection(); }
    else if (_stricmp(cmd, "select_down") == 0)   { zones_select_direction( 0,  1); overlay_show_explicit_selection(); }
    else if (_stricmp(cmd, "grow_left") == 0)     { zones_resize_zone(hmon, -1,  0, true);  overlay_update_selection_border(); }
    else if (_stricmp(cmd, "grow_right") == 0)    { zones_resize_zone(hmon,  1,  0, true);  overlay_update_selection_border(); }
    else if (_stricmp(cmd, "grow_up") == 0)       { zones_resize_zone(hmon,  0, -1, true);  overlay_update_selection_border(); }
    else if (_stricmp(cmd, "grow_down") == 0)     { zones_resize_zone(hmon,  0,  1, true);  overlay_update_selection_border(); }
    else if (_stricmp(cmd, "shrink_left") == 0)   { zones_resize_zone(hmon, -1,  0, false); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "shrink_right") == 0)  { zones_resize_zone(hmon,  1,  0, false); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "shrink_up") == 0)     { zones_resize_zone(hmon,  0, -1, false); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "shrink_down") == 0)   { zones_resize_zone(hmon,  0,  1, false); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "cycle_prev") == 0)    { zones_cycle_active_stack(active, -1); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "cycle_next") == 0)    { zones_cycle_active_stack(active,  1); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "cycle_layout") == 0)  { zones_cycle_layout(hmon); overlay_update_selection_border(); overlay_flash_layout(hmon); }
    else if (_strnicmp(cmd, "snap_zone_", 10) == 0 && cmd[10] >= '1' && cmd[10] <= '8' && cmd[11] == '\0') {
        zones_add_window(hmon, (size_t)(cmd[10] - '1'), active);
        overlay_update_selection_border();
    } else {
        ok  = false;
        err = "unknown command";
    }

    if (ok) {
        overlay_reveal_selection_border();
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":true}\n");
    } else {
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":false,\"error\":\"%s\"}\n",
                 err != nullptr ? err : "failed");
    }
}

void ipc_dispatch_request(IpcRequest *req, void (*on_reload)(void)) {
    if (req == nullptr) {
        return;
    }
    dispatch_request(req, on_reload);
    SetEvent(req->done_event);
    request_release(req);
}

static DWORD WINAPI ipc_server_thread([[maybe_unused]] LPVOID param) {
    HANDLE connect_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (connect_ev == nullptr) {
        return 0;
    }

    for (;;) {
        ResetEvent(connect_ev);
        OVERLAPPED ov = { .hEvent = connect_ev };
        BOOL connected = ConnectNamedPipe(g_ipc_pipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = { g_ipc_stop_event, connect_ev };
                DWORD wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (wr == WAIT_OBJECT_0) {
                    CancelIoEx(g_ipc_pipe, &ov);
                    break;
                }
                if (wr != WAIT_OBJECT_0 + 1) {
                    break;
                }
                DWORD dummy = 0;
                if (!GetOverlappedResult(g_ipc_pipe, &ov, &dummy, FALSE)) {
                    continue;
                }
            } else if (err != ERROR_PIPE_CONNECTED) {
                if (WaitForSingleObject(g_ipc_stop_event, 50) == WAIT_OBJECT_0) {
                    break;
                }
                continue;
            }
        }

        IpcRequest *req = request_create();
        if (req == nullptr) {
            DisconnectNamedPipe(g_ipc_pipe);
            continue;
        }
        size_t total = 0;
        while (total + 1 < sizeof(req->request)) {
            char  ch   = 0;
            DWORD read = 0;
            if (!ReadFile(g_ipc_pipe, &ch, 1, &read, nullptr) || read == 0) {
                break;
            }
            if (ch == '\n') {
                break;
            }
            if (ch != '\r') {
                req->request[total++] = ch;
            }
        }
        req->request[total] = '\0';

        bool stopping = false;
        if (total > 0 && g_ipc_main_tid != 0) {
            // The main thread holds its own reference: it may only get here after we time out
            InterlockedIncrement(&req->refs);
            if (PostThreadMessageW(g_ipc_main_tid, WM_WMSTACK_IPC, (WPARAM)req, 0)) {
                HANDLE waits[2] = { g_ipc_stop_event, req->done_event };
                DWORD wr = WaitForMultipleObjects(2, waits, FALSE, 5000);
                stopping = wr == WAIT_OBJECT_0;
                if (wr == WAIT_OBJECT_0 + 1) {
                    DWORD written = 0;
                    WriteFile(g_ipc_pipe, req->reply, (DWORD)strlen(req->reply), &written, nullptr);
                    FlushFileBuffers(g_ipc_pipe);
                }
            } else {
                request_release(req);
            }
        }
        request_release(req);

        DisconnectNamedPipe(g_ipc_pipe);
        if (stopping) {
            break;
        }
    }
    CloseHandle(connect_ev);
    return 0;
}

bool ipc_init(DWORD main_thread_id) {
    if (main_thread_id == 0) {
        return false;
    }

    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }

    BYTE token_buf[256] = {};
    DWORD needed        = 0;
    BOOL tok_ok = GetTokenInformation(token, TokenUser, token_buf, sizeof(token_buf), &needed);
    CloseHandle(token);
    if (!tok_ok) {
        return false;
    }

    TOKEN_USER *tu = (TOKEN_USER *)token_buf;
    EXPLICIT_ACCESSW ea = {
        .grfAccessPermissions = GENERIC_READ | GENERIC_WRITE,
        .grfAccessMode        = SET_ACCESS,
        .grfInheritance       = NO_INHERITANCE,
        .Trustee              = {
            .TrusteeForm = TRUSTEE_IS_SID,
            .TrusteeType = TRUSTEE_IS_USER,
            .ptstrName   = (LPWSTR)tu->User.Sid,
        },
    };

    PACL dacl = nullptr;
    if (SetEntriesInAclW(1, &ea, nullptr, &dacl) != ERROR_SUCCESS) {
        return false;
    }

    SECURITY_DESCRIPTOR sd = {};
    if (!InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&sd, TRUE, dacl, FALSE)) {
        LocalFree(dacl);
        return false;
    }

    SECURITY_ATTRIBUTES sa = {
        .nLength              = sizeof(sa),
        .lpSecurityDescriptor = &sd,
        .bInheritHandle       = FALSE,
    };

    wchar_t pipe_name[64] = {};
    get_pipe_name(pipe_name, 64);

    HANDLE pipe = CreateNamedPipeW(
        pipe_name,
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 8192, 1024, 0, &sa
    );
    LocalFree(dacl);

    if (pipe == INVALID_HANDLE_VALUE) {
        return false;
    }

    HANDLE stop_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stop_ev == nullptr) {
        CloseHandle(pipe);
        return false;
    }

    g_ipc_main_tid   = main_thread_id;
    g_ipc_pipe       = pipe;
    g_ipc_stop_event = stop_ev;
    g_ipc_thread     = CreateThread(nullptr, 0, ipc_server_thread, nullptr, 0, nullptr);
    if (g_ipc_thread == nullptr) {
        CloseHandle(g_ipc_stop_event);
        CloseHandle(g_ipc_pipe);
        g_ipc_stop_event = nullptr;
        g_ipc_pipe       = INVALID_HANDLE_VALUE;
        g_ipc_main_tid   = 0;
        return false;
    }
    return true;
}

void ipc_shutdown(void) {
    if (g_ipc_stop_event != nullptr) {
        SetEvent(g_ipc_stop_event);
    }
    if (g_ipc_thread != nullptr) {
        WaitForSingleObject(g_ipc_thread, 3000);
        CloseHandle(g_ipc_thread);
        g_ipc_thread = nullptr;
    }
    if (g_ipc_stop_event != nullptr) {
        CloseHandle(g_ipc_stop_event);
        g_ipc_stop_event = nullptr;
    }
    if (g_ipc_pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(g_ipc_pipe);
        g_ipc_pipe = INVALID_HANDLE_VALUE;
    }
    g_ipc_main_tid = 0;
}

int ipc_client_main(int argc, char *argv[]) {
    if (argc < 3) {
        fputs("Usage: wmstack msg <layout|snap|cycle|move|select|grow|shrink|reset|float|fullscreen|reload|quit|query> [arg]\n", stderr);
        return 1;
    }

    const char *cmd = argv[2];
    const char *arg = (argc >= 4) ? argv[3] : "";

    char payload[1024] = {};
    size_t pos         = 0;
    pos += (size_t)snprintf(payload + pos, sizeof(payload) - pos, "{\"cmd\":");
    pos = json_append_escaped(payload, sizeof(payload), pos, cmd);
    if (arg[0] != '\0') {
        pos += (size_t)snprintf(payload + pos, sizeof(payload) - pos, ",\"arg\":");
        pos = json_append_escaped(payload, sizeof(payload), pos, arg);
    }
    snprintf(payload + pos, sizeof(payload) - pos, "}\n");

    wchar_t pipe_name[64] = {};
    get_pipe_name(pipe_name, 64);

    HANDLE pipe = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
        if (WaitNamedPipeW(pipe_name, 2000)) {
            pipe = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        }
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        puts("{\"ok\":false,\"error\":\"WMStack is not running\"}");
        fflush(stdout);
        return 1;
    }

    DWORD written = 0;
    BOOL  wok     = WriteFile(pipe, payload, (DWORD)strlen(payload), &written, nullptr);
    if (!wok) {
        CloseHandle(pipe);
        puts("{\"ok\":false,\"error\":\"failed to send command\"}");
        fflush(stdout);
        return 1;
    }

    char   reply[8192] = {};
    size_t total       = 0;
    while (total + 1 < sizeof(reply)) {
        DWORD read = 0;
        if (!ReadFile(pipe, reply + total, (DWORD)(sizeof(reply) - 1 - total), &read, nullptr) || read == 0) {
            break;
        }
        total += read;
        if (memchr(reply, '\n', total) != nullptr) {
            break;
        }
    }
    reply[total] = '\0';
    CloseHandle(pipe);

    if (total == 0) {
        puts("{\"ok\":false,\"error\":\"empty reply\"}");
        fflush(stdout);
        return 1;
    }

    fputs(reply, stdout);
    if (reply[total - 1] != '\n') {
        putchar('\n');
    }
    fflush(stdout);
    return (strstr(reply, "\"ok\":false") != nullptr) ? 1 : 0;
}
