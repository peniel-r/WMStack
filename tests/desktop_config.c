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
        swprintf(path, MAX_PATH, L"%ls\\wmstack\\shortcut-conflicts.txt", temp_appdata);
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

// Returns whether the diagnostics mention `text`; every one of them counts
static bool reports(const char *toml, size_t count, const char *text) {
    WMStackConfig cfg = expect_config(text, toml, true);
    if (cfg.diagnostic_count != count || strstr(cfg.diagnostics, text) == nullptr) {
        fprintf(stderr, "%zu problems:\n%s\n", cfg.diagnostic_count, cfg.diagnostics);
        return false;
    }
    return true;
}

static void test_diagnostics(void) {
    CHECK(expect_config("nothing to report", "", true).diagnostic_count == 0);
    CHECK(reports("[general]\nauto_arange = true\n", 1, "line 2: unknown setting general.auto_arange"));
    CHECK(reports("[genral]\nauto_arrange = true\n", 1, "unknown section [genral]"));
    CHECK(reports("[general]\nresize_step = 0.9\n", 1, "general.resize_step must be a number from 0.01 to 0.25"));
    CHECK(reports("[general]\nanimations = \"yes\"\n", 1, "general.animations must be true or false"));
    CHECK(reports("[general]\nstacked_windows = \"below\"\n", 1, "general.stacked_windows has a value"));
    CHECK(reports("[general]\ndefault_layout = \"grid\"\n", 1, "no layout named \"grid\""));
    CHECK(reports("[keybindings]\nquit = \"Win+Nope\"\n", 1, "keybindings.quit is not a valid shortcut"));
    CHECK(reports("[keybindings]\nquit = \"Win+Alt+X\"\nreset_layout = \"Win+Alt+X\"\n", 1, "has the same shortcut as"));
    CHECK(reports("[[layouts]]\nname = \"A\"\nzones = [ { x = 0.5, y = 0, w = 0.6, h = 1 } ]\n", 1, "does not fit"));
    CHECK(reports("[[rules]]\nfloat = true\n", 1, "needs a process, class or title"));
    CHECK(reports("[general]\na = 1\nb = 1\nc = 1\nd = 1\ne = 1\n", 5, "general.c"));
    // Everything documented must be accepted: the file a new user gets, and the example
    WMStackConfig fresh = {};
    char error[256] = {};
    CHECK(config_load(nullptr, &fresh, error, sizeof(error)));
    if (fresh.diagnostic_count != 0) {
        fprintf(stderr, "%s\n", fresh.diagnostics);
    }
    CHECK(fresh.diagnostic_count == 0);
    CHECK(config_load(L"wmstack.toml", &fresh, error, sizeof(error)));
    if (fresh.diagnostic_count != 0) {
        fprintf(stderr, "%s\n", fresh.diagnostics);
    }
    CHECK(fresh.diagnostic_count == 0);
    puts("PASS problems are named, and the shipped configurations have none");
}

static void test_shortcut_conflicts(void) {
    WMStackConfig cfg = expect_config("own shortcut on a default of another action",
        "[keybindings]\ntoggle_float = \"Win+Alt+S\"\n", true);
    CHECK(cfg.diagnostic_count == 0);
    CHECK(cfg.keybindings[ACTION_TOGGLE_FLOAT].vk == 'S' && !cfg.keybindings[ACTION_STACK_PICKER].bound);
}

static void test_append_layout(void) {
    const char *original = "# My comment\r\n[general]\r\nauto_arrange = false\r\n[[layouts]]\r\nname = \"custom 1\"\r\n"
                           "zones = [ { x = 0, y = 0, w = 1, h = 1 } ]"; // No newline at the end
    WMStackConfig cfg = expect_config("existing layout", original, true);
    config_set_current(&cfg);
    ConfigCustomLayout layout = { .zone_count = 2, .zones = {
        { .x = 0.0, .y = 0.0, .w = 1.0 / 3.0, .h = 1.0 }, { .x = 1.0 / 3.0, .y = 0.0, .w = 2.0 / 3.0, .h = 1.0 } } };
    char error[256] = {};
    CHECK(config_append_layout(&layout, error, sizeof(error)));
    CHECK(wcscmp(layout.name, L"Custom 2") == 0);
    CHECK(config_load(config_path, &cfg, error, sizeof(error)));
    CHECK(cfg.diagnostic_count == 0 && !cfg.auto_arrange && cfg.custom_layout_count == 2);
    CHECK(wcscmp(cfg.custom_layouts[1].name, L"Custom 2") == 0 && cfg.custom_layouts[1].zone_count == 2);
    CHECK(cfg.custom_layouts[1].zones[1].x > 0.33333 && cfg.custom_layouts[1].zones[1].x < 0.33334);

    char  text[1024] = {};
    FILE *file = _wfopen(config_path, L"rb");
    CHECK(file != nullptr);
    fread(text, 1, sizeof(text) - 1, file);
    fclose(file);
    CHECK(strncmp(text, original, strlen(original)) == 0); // Untouched

    // A file that was broken in the meantime must not get any worse
    file = _wfopen(config_path, L"wb");
    CHECK(file != nullptr);
    fputs("[general\n", file);
    fclose(file);
    CHECK(!config_append_layout(&layout, error, sizeof(error)) && error[0] != '\0');
    file = _wfopen(config_path, L"rb");
    CHECK(file != nullptr);
    size_t size = fread(text, 1, sizeof(text) - 1, file);
    fclose(file);
    CHECK(size == strlen("[general\n"));
    puts("PASS a saved layout is added without touching the rest of the file");
}

static void test_conflicts_are_reported_once(void) {
    WMStackConfig cfg = {};
    config_set_defaults(&cfg);
    bool found[ACTION_COUNT] = { [ACTION_SNAP_ZONE_1] = true, [ACTION_CYCLE_NEXT] = true };
    CHECK(config_keep_new_conflicts(&cfg, found) && found[ACTION_SNAP_ZONE_1] && found[ACTION_CYCLE_NEXT]);
    CHECK(!config_keep_new_conflicts(&cfg, found)); // The next start
    CHECK(!found[ACTION_SNAP_ZONE_1] && !found[ACTION_CYCLE_NEXT]);

    memset(found, 0, sizeof(found));
    CHECK(!config_keep_new_conflicts(&cfg, found));
    found[ACTION_CYCLE_NEXT] = found[ACTION_QUIT] = true; // One known, one new
    CHECK(config_keep_new_conflicts(&cfg, found) && !found[ACTION_CYCLE_NEXT] && found[ACTION_QUIT]);

    found[ACTION_QUIT] = true;
    cfg.keybindings[ACTION_QUIT].vk = VK_F9; // Other keys, so a new conflict
    CHECK(config_keep_new_conflicts(&cfg, found) && found[ACTION_QUIT]);
    CHECK(!config_keep_new_conflicts(&cfg, found));
    puts("PASS a shortcut conflict is reported once, and again only for other keys");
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
    CHECK(looks.diagnostic_count == 2);
    WMStackConfig fresh = expect_config("new options default to hidden stacks and snapping back", "", true);
    CHECK(!fresh.stack_behind && fresh.drag_release == DRAG_RELEASE_SNAP_BACK && fresh.stack_indicator.autohide);
    fresh = expect_config("new options are read",
        "[general]\nstacked_windows = \"behind\"\ndrag_without_modifier = \"float\"\n"
        "[stack_indicator]\nautohide = false\n[keybindings]\nswap_left = \"Ctrl+Alt+J\"\n", true);
    CHECK(fresh.stack_behind && fresh.drag_release == DRAG_RELEASE_FLOAT && !fresh.stack_indicator.autohide);
    CHECK(fresh.keybindings[ACTION_SWAP_LEFT].vk == 'J' && fresh.diagnostic_count == 0);
    for (int i = ACTION_CLOSE_WINDOW; i <= ACTION_TOGGLE_TITLE_BAR; i++) {
        CHECK(!fresh.keybindings[i].bound); // Unknown to anyone who updates, so they must not take a shortcut
    }
    for (int i = ACTION_WORKSPACE_1; i < ACTION_COUNT; i++) {
        CHECK(!fresh.keybindings[i].bound);
    }
    WMStackConfig spaces = expect_config("workspaces can be given shortcuts",
        "[keybindings]\nworkspace_1 = \"Win+Alt+F1\"\nworkspace_9 = \"Win+Alt+F9\"\nsend_to_workspace_1 = \"Win+Shift+F1\"\n"
        "send_to_workspace_9 = \"Win+Shift+F9\"\nnext_workspace = \"Win+Alt+N\"\nprev_workspace = \"none\"\n"
        "last_workspace = \"Win+Alt+B\"\n", true);
    CHECK(spaces.keybindings[ACTION_WORKSPACE_1].vk == VK_F1 && spaces.keybindings[ACTION_WORKSPACE_9].vk == VK_F9);
    CHECK(spaces.keybindings[ACTION_SEND_TO_WORKSPACE_1].vk == VK_F1 &&
          spaces.keybindings[ACTION_SEND_TO_WORKSPACE_9].vk == VK_F9);
    CHECK(spaces.keybindings[ACTION_NEXT_WORKSPACE].vk == 'N' && !spaces.keybindings[ACTION_PREV_WORKSPACE].bound);
    CHECK(spaces.keybindings[ACTION_LAST_WORKSPACE].vk == 'B' && spaces.diagnostic_count == 0);
    WMStackConfig keys = expect_config("window actions can be given a shortcut",
        "[keybindings]\nclose_window = \"Win+Alt+W\"\nminimize_window = \"none\"\ntoggle_always_on_top = \"Win+Alt+T\"\n"
        "send_to_next_monitor = \"Win+Alt+O\"\n", true);
    CHECK(keys.keybindings[ACTION_CLOSE_WINDOW].vk == 'W' && keys.keybindings[ACTION_CLOSE_WINDOW].bound);
    CHECK(!keys.keybindings[ACTION_MINIMIZE_WINDOW].bound && keys.keybindings[ACTION_TOGGLE_ALWAYS_ON_TOP].vk == 'T');
    CHECK(keys.keybindings[ACTION_SEND_TO_NEXT_MONITOR].vk == 'O' && keys.diagnostic_count == 0);
    WMStackConfig bars = expect_config("title bars stay unless asked for", "[[rules]]\nprocess = \"a.exe\"\nzone = 1\n", true);
    CHECK(!bars.hide_title_bars && !bars.rules[0].hide_title_bar && !bars.rules[0].has_hide_title_bar);
    bars = expect_config("title bars can be hidden, for all or per app",
        "[general]\nhide_title_bars = true\n[[rules]]\nprocess = \"a.exe\"\nhide_title_bar = false\n"
        "[[rules]]\nprocess = \"b.exe\"\nhide_title_bar = true\n[keybindings]\ntoggle_title_bar = \"Win+Alt+T\"\n", true);
    CHECK(bars.hide_title_bars && bars.rule_count == 2 && bars.diagnostic_count == 0);
    CHECK(!bars.rules[0].hide_title_bar && bars.rules[0].has_hide_title_bar && bars.rules[1].hide_title_bar);
    CHECK(bars.keybindings[ACTION_TOGGLE_TITLE_BAR].vk == 'T');
    test_diagnostics();
    test_shortcut_conflicts();
    test_conflicts_are_reported_once();
    test_append_layout();
    puts("PASS all real desktop configuration regressions");
    return 0;
}
