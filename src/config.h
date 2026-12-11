#ifndef WMSTACK_CONFIG_H
#define WMSTACK_CONFIG_H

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
#include <stddef.h>
#include <stdint.h>

constexpr size_t CONFIG_MAX_CUSTOM_LAYOUTS = 11;
constexpr size_t CONFIG_MAX_ZONES          = 8;

typedef struct {
    double x;
    double y;
    double w;
    double h;
    LONG   padding_px;
} ConfigZone;

typedef struct {
    wchar_t    name[64];
    size_t     zone_count;
    ConfigZone zones[CONFIG_MAX_ZONES];
} ConfigCustomLayout;

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} ConfigColor;

typedef struct {
    wchar_t            config_path[MAX_PATH];
    char               default_layout[64];
    bool               override_windows_snap;
    LONG               uniwindow_padding_px;
    UINT               drag_modifier_vk;
    UINT               overlay_flash_ms;
    int                overlay_card_margin_px;
    ConfigColor        inactive_fill;
    ConfigColor        inactive_border;
    ConfigColor        active_fill;
    ConfigColor        active_border;
    size_t             custom_layout_count;
    ConfigCustomLayout custom_layouts[CONFIG_MAX_CUSTOM_LAYOUTS];
} WMStackConfig;

void config_set_defaults(WMStackConfig *cfg);
bool config_load(const wchar_t *explicit_path, WMStackConfig *out_cfg, char *err_buf, size_t err_cap);

const WMStackConfig *config_get(void);
void config_set_current(const WMStackConfig *cfg);
const wchar_t *config_get_path(void);

#endif // WMSTACK_CONFIG_H
