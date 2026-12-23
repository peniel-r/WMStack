// Link with src/config.c and the project's tomlc17 library (zig build test-desktops).
// All fixtures and any config fallback writes are confined to a temporary APPDATA.
#include "../src/config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL line %d: %s (Win32 %lu)\n", __LINE__, #expr, GetLastError()); \
        exit(1); \
    } \
} while (0)

static wchar_t temp_appdata[MAX_PATH];
static wchar_t config_path[MAX_PATH];
static wchar_t *saved_appdata;
static bool appdata_changed;

static void cleanup(void) {
    if (appdata_changed) {
        SetEnvironmentVariableW(L"APPDATA", saved_appdata);
    }
    free(saved_appdata);
    if (config_path[0] != L'\0') {
        DeleteFileW(config_path);
    }
    if (temp_appdata[0] != L'\0') {
        wchar_t path[MAX_PATH];
        swprintf(path, MAX_PATH, L"%ls\\wmstack\\wmstack.toml", temp_appdata);
        DeleteFileW(path);
        swprintf(path, MAX_PATH, L"%ls\\wmstack", temp_appdata);
        RemoveDirectoryW(path);
        RemoveDirectoryW(temp_appdata);
    }
}

static void isolate_config(void) {
    DWORD needed = GetEnvironmentVariableW(L"APPDATA", nullptr, 0);
    if (needed != 0) {
        saved_appdata = malloc((size_t)needed * sizeof(wchar_t));
        CHECK(saved_appdata != nullptr);
        CHECK(GetEnvironmentVariableW(L"APPDATA", saved_appdata, needed) == needed - 1);
    }
    wchar_t temp[MAX_PATH];
    DWORD length = GetTempPathW(MAX_PATH, temp);
    CHECK(length > 0 && length < MAX_PATH);
    CHECK(GetTempFileNameW(temp, L"wcf", 0, temp_appdata) != 0);
    CHECK(DeleteFileW(temp_appdata));
    CHECK(CreateDirectoryW(temp_appdata, nullptr));
    CHECK(wcslen(temp_appdata) + wcslen(L"\\wmstack\\wmstack.toml") < MAX_PATH);
    CHECK(SetEnvironmentVariableW(L"APPDATA", temp_appdata));
    appdata_changed = true;
    CHECK(swprintf(config_path, MAX_PATH, L"%ls\\desktop-config.toml", temp_appdata) > 0);
}

static WMStackConfig expect_config(const char *name, const char *toml, bool enabled) {
    HANDLE file = CreateFileW(config_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    DWORD written = 0;
    DWORD length = (DWORD)strlen(toml);
    bool wrote = WriteFile(file, toml, length, &written, nullptr) && written == length;
    CHECK(CloseHandle(file));
    CHECK(wrote);
    WMStackConfig cfg;
    memset(&cfg, 0xA5, sizeof(cfg));
    char error[512] = {};
    if (!config_load(config_path, &cfg, error, sizeof(error))) {
        fprintf(stderr, "FAIL %s: config_load: %s\n", name, error);
        exit(1);
    }
    CHECK(cfg.virtual_desktops == enabled);
    CHECK(wcscmp(cfg.config_path, config_path) == 0);
    printf("PASS %s\n", name);
    return cfg;
}

int main(void) {
    CHECK(atexit(cleanup) == 0);
    isolate_config();
    expect_config("missing general section defaults to desktop isolation", "", true);
    expect_config("omitted desktop option defaults enabled",
                  "[general]\nauto_arrange = false\n", true);
    expect_config("explicit desktop isolation true", "[general]\nvirtual_desktops = true\n", true);
    expect_config("explicit desktop isolation false", "[general]\nvirtual_desktops = false\n", false);
    expect_config("wrong option type retains the established default",
                  "[general]\nvirtual_desktops = \"false\"\n", true);
    CHECK(!expect_config("border autohide defaults off", "", true).selection_border.autohide);
    CHECK(expect_config("border autohide on", "[selection_border]\nautohide = true\n", true).selection_border.autohide);
    CHECK(!expect_config("focus follows mouse defaults off", "", true).focus_follows_mouse);
    WMStackConfig hover = expect_config("focus follows mouse on",
        "[general]\nfocus_follows_mouse = true\nfocus_follows_mouse_delay_ms = 300\n", true);
    CHECK(hover.focus_follows_mouse && hover.focus_follows_mouse_delay_ms == 300);
    CHECK(expect_config("out-of-range hover delay keeps the default",
        "[general]\nfocus_follows_mouse_delay_ms = 9000\n", true).focus_follows_mouse_delay_ms == 150);
    WMStackConfig looks = expect_config("animations and accent colors default on", "", true);
    CHECK(looks.animations && looks.corner_radius == -1);
    CHECK(looks.active_fill_accent && looks.active_border_accent);
    looks = expect_config("animations off, own corners and colors",
        "[general]\nanimations = false\ncorner_radius = 0\n"
        "[overlay]\nactive_fill = \"#0C70D4\"\nactive_border = \"accent\"\n", true);
    CHECK(!looks.animations && looks.corner_radius == 0);
    CHECK(!looks.active_fill_accent && looks.active_fill.r == 0x0C && looks.active_fill.b == 0xD4);
    CHECK(looks.active_border_accent);
    looks = expect_config("bad corner radius and color keep the defaults",
        "[general]\ncorner_radius = 99\n[overlay]\nactive_fill = \"blue\"\n", true);
    CHECK(looks.corner_radius == -1 && looks.active_fill_accent);
    puts("PASS all real desktop configuration regressions");
    return 0;
}
