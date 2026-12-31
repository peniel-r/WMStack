#include "ipc.h"

#include <stdio.h>
#include <string.h>

void ipc_get_pipe_name(wchar_t *out, size_t cap) {
    DWORD session_id = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session_id);
    swprintf(out, cap, L"\\\\.\\pipe\\wmstack-%lu", session_id);
}

size_t ipc_json_append_escaped(char *dst, size_t cap, size_t pos, const char *s) {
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

void ipc_build_yasb_offline_reply(char *reply, size_t cap) {
    snprintf(reply, cap,
             "{\"online\":false,"
             "\"monitor\":0,\"monitor_count\":0,\"workspace\":0,\"device\":\"\","
             "\"layout\":\"Offline\",\"layout_short\":\"Off\","
             "\"layout_icon\":\"\xf3\xb0\x96\xad\","
             "\"zones_dots\":\"\xe2\x97\x8b\",\"zones_compact\":\"Offline\","
             "\"selected_zone\":0,\"zone_count\":0,"
             "\"stack_active\":0,\"stack_count\":0,\"total_windows\":0,"
             "\"mode_icon\":\"\xee\xaf\xb2\",\"stack_label\":\"--\","
             "\"badge\":\"Off\",\"floating\":false,\"fullscreen\":false,\"resized\":false,"
             "\"tooltip_layout\":\"WMStack is not running\\nUse the Apple menu to launch WMStack\","
             "\"tooltip_zones\":\"WMStack is offline\"}\n");
}

int ipc_client_main(int argc, char *argv[]) {
    // Accept both `wmstack msg <cmd> [arg]` and `wmstackc [msg] <cmd> [arg]`
    int cmd_idx = 2;
    if (argc >= 2 && _stricmp(argv[1], "msg") != 0) {
        cmd_idx = 1;
    }
    if (argc <= cmd_idx || strcmp(argv[cmd_idx], "--help") == 0 || strcmp(argv[cmd_idx], "-h") == 0) {
        fputs("Usage: wmstackc <layout|layout_picker|edit_layout|settings|snap|select_zone|stack_picker|cycle|move|select|swap|last|grow|shrink|reset|float|fullscreen|close|minimize|maximize|always_on_top|title_bar|send_to_monitor|workspace|send_to_workspace|session|reload|quit|query|yasb|subscribe> [arg] [--window <id>]\n", stderr);
        return (argc > cmd_idx) ? 0 : 1;
    }

    const char *cmd = argv[cmd_idx];
    const char *arg = "", *window = nullptr;
    for (int i = cmd_idx + 1; i < argc; i++) {
        if (strcmp(argv[i], "--window") == 0) {
            window = i + 1 < argc ? argv[++i] : "";
        } else if (arg[0] == '\0') {
            arg = argv[i];
        }
    }
    bool is_yasb    = (_stricmp(cmd, "yasb") == 0);

    if (!is_yasb && _stricmp(cmd, "query") != 0 && _stricmp(cmd, "subscribe") != 0) {
        // Grant the background WMStack tray process permission to focus popups or cycled windows
        AllowSetForegroundWindow(ASFW_ANY);
    }

    char payload[1024] = {};
    size_t pos         = 0;
    pos += (size_t)snprintf(payload + pos, sizeof(payload) - pos, "{\"cmd\":");
    pos = ipc_json_append_escaped(payload, sizeof(payload), pos, cmd);
    if (arg[0] != '\0') {
        pos += (size_t)snprintf(payload + pos, sizeof(payload) - pos, ",\"arg\":");
        pos = ipc_json_append_escaped(payload, sizeof(payload), pos, arg);
    }
    if (window != nullptr) {
        pos += (size_t)snprintf(payload + pos, sizeof(payload) - pos, ",\"window\":");
        pos = ipc_json_append_escaped(payload, sizeof(payload), pos, window);
    }
    snprintf(payload + pos, sizeof(payload) - pos, "}\n");

    wchar_t pipe_name[64] = {};
    ipc_get_pipe_name(pipe_name, 64);

    HANDLE pipe = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
        if (WaitNamedPipeW(pipe_name, is_yasb ? 400 : 2000)) {
            pipe = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        }
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        if (is_yasb) {
            char offline[1024] = {};
            ipc_build_yasb_offline_reply(offline, sizeof(offline));
            fputs(offline, stdout);
            fflush(stdout);
            return 0;
        }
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

    static char reply[sizeof(((IpcRequest *)nullptr)->reply)];
    size_t      total = 0;
    if (_stricmp(cmd, "subscribe") == 0) { // One line per change, until WMStack or the reader quits
        DWORD read = 0;
        bool  any  = false;
        while (ReadFile(pipe, reply, sizeof(reply), &read, nullptr) && read > 0) {
            any = true;
            if (fwrite(reply, 1, read, stdout) != read || fflush(stdout) != 0) {
                break;
            }
        }
        CloseHandle(pipe);
        return any ? 0 : 1;
    }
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

#ifdef WMSTACKC_STANDALONE
int main(int argc, char *argv[]) {
    return ipc_client_main(argc, argv);
}
#endif
