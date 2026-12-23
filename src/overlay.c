#include "overlay.h"
#include "config.h"
#include "desktops.h"
#include "hooks.h"
#include "zones.h"

#include <dwmapi.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const wchar_t *OVERLAY_CLASS_NAME = L"WMStackZoneOverlayClass";
static const wchar_t *BORDER_CLASS_NAME  = L"WMStackSelectionBorderClass";
static const wchar_t *BADGE_CLASS_NAME   = L"WMStackStackBadgeClass";
constexpr UINT_PTR    TIMER_LAYOUT_FLASH = 101;
constexpr UINT_PTR    TIMER_FG_SYNC      = 102;
constexpr UINT_PTR    TIMER_BADGE_HOLD   = 103;
constexpr UINT_PTR    TIMER_BADGE_FADE   = 104;
constexpr UINT_PTR    TIMER_BORDER_HOLD  = 105;
constexpr UINT_PTR    TIMER_BORDER_FADE  = 106;
constexpr UINT        FG_SYNC_INTERVAL_MS = 80;
constexpr UINT        REVEAL_HOLD_MS      = 950;
constexpr UINT        REVEAL_FADE_TICK_MS = 16;
constexpr int         REVEAL_FADE_STEP    = 14;
constexpr UINT        WM_REFRESH_BORDER   = WM_APP + 0x43;


static HWND      g_overlay_hwnd  = nullptr;
static HINSTANCE g_overlay_hinst = nullptr;
static bool      g_visible       = false;
static bool      g_flashing      = false;

static HMONITOR  g_cached_hmon   = nullptr;
static LayoutId  g_cached_layout = LAYOUT_SPLIT_50_50;
static int       g_cached_hover  = -2;
static RECT      g_cached_work   = {};

static HDC       g_mem_dc        = nullptr;
static HBITMAP   g_dib_bmp       = nullptr;
static HBITMAP   g_old_bmp       = nullptr;
static uint32_t *g_dib_pixels    = nullptr;
static int       g_dib_w         = 0;
static int       g_dib_h         = 0;

// Dedicated 2px topmost hollow-HRGN zone selection border (zero bitmap RAM).
// Shown only when a managed zone is focused or explicitly selected; hidden automatically
// whenever an unmanaged/excluded/floating window (Task Manager, dialogs, Start Menu) is active.
static HWND     g_border_hwnd        = nullptr;
static bool     g_border_visible     = false;
static RECT     g_border_cached_rc   = {};
static COLORREF g_border_cached_rgb  = 0xFFFFFFFFu;
static uint8_t  g_border_cached_a    = 0;
static int      g_border_cached_thk  = 0;
static HBRUSH   g_border_brush       = nullptr;

static HWND     g_badge_hwnd    = nullptr;
static bool     g_badge_visible = false;

// Show at full opacity, hold, then fade out. Shared by the stack indicator and the autohide border.
typedef struct {
    UINT_PTR hold_timer;
    UINT_PTR fade_timer;
    int      alpha;
    bool     active;
} Reveal;

static Reveal g_badge_reveal  = { .hold_timer = TIMER_BADGE_HOLD, .fade_timer = TIMER_BADGE_FADE };
static Reveal g_border_reveal = { .hold_timer = TIMER_BORDER_HOLD, .fade_timer = TIMER_BORDER_FADE };

static void reveal_stop(Reveal *r) {
    if (g_overlay_hwnd != nullptr) {
        KillTimer(g_overlay_hwnd, r->hold_timer);
        KillTimer(g_overlay_hwnd, r->fade_timer);
    }
    r->active = false;
}

static void reveal_start(Reveal *r) {
    reveal_stop(r);
    r->alpha  = 255;
    r->active = g_overlay_hwnd != nullptr &&
                SetTimer(g_overlay_hwnd, r->hold_timer, REVEAL_HOLD_MS, nullptr) != 0;
}

// Returns true when the timer belonged to this reveal and its alpha or active state changed
static bool reveal_on_timer(Reveal *r, UINT_PTR timer_id) {
    if (timer_id == r->hold_timer) {
        KillTimer(g_overlay_hwnd, r->hold_timer);
        SetTimer(g_overlay_hwnd, r->fade_timer, REVEAL_FADE_TICK_MS, nullptr);
        return false;
    }
    if (timer_id != r->fade_timer) {
        return false;
    }
    r->alpha -= REVEAL_FADE_STEP;
    if (r->alpha <= 0) {
        r->alpha = 0;
        reveal_stop(r);
    }
    return true;
}

static uint8_t border_effective_alpha(uint8_t alpha) {
    return config_get()->selection_border.autohide ? (uint8_t)(alpha * g_border_reveal.alpha / 255) : alpha;
}

static inline uint32_t make_premul_argb(uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
    uint32_t pr = ((uint32_t)r * a + 127u) / 255u;
    uint32_t pg = ((uint32_t)g * a + 127u) / 255u;
    uint32_t pb = ((uint32_t)b * a + 127u) / 255u;
    return ((uint32_t)a << 24) | (pr << 16) | (pg << 8) | pb;
}

static void free_dib_surface(void) {
    if (g_mem_dc != nullptr) {
        if (g_old_bmp != nullptr) {
            SelectObject(g_mem_dc, g_old_bmp);
            g_old_bmp = nullptr;
        }
        DeleteDC(g_mem_dc);
        g_mem_dc = nullptr;
    }
    if (g_dib_bmp != nullptr) {
        DeleteObject(g_dib_bmp);
        g_dib_bmp = nullptr;
    }
    g_dib_pixels = nullptr;
    g_dib_w      = 0;
    g_dib_h      = 0;
}

static bool ensure_dib_surface(int width, int height) {
    if (width <= 0 || height <= 0) {
        return false;
    }
    if (g_mem_dc != nullptr && g_dib_bmp != nullptr && g_dib_w == width && g_dib_h == height) {
        return true;
    }

    free_dib_surface();

    HDC screen_dc = GetDC(nullptr);
    if (screen_dc == nullptr) {
        return false;
    }

    g_mem_dc = CreateCompatibleDC(screen_dc);
    if (g_mem_dc == nullptr) {
        ReleaseDC(nullptr, screen_dc);
        return false;
    }

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = width;
    bmi.bmiHeader.biHeight      = -height; // Top-down DIB
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = nullptr;
    g_dib_bmp = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen_dc);

    if (g_dib_bmp == nullptr || bits == nullptr) {
        free_dib_surface();
        return false;
    }

    g_old_bmp    = (HBITMAP)SelectObject(g_mem_dc, g_dib_bmp);
    g_dib_pixels = (uint32_t *)bits;
    g_dib_w      = width;
    g_dib_h      = height;
    return true;
}

static void fill_rect_argb(RECT rc, uint32_t color) {
    int x0 = (rc.left < 0) ? 0 : rc.left;
    int y0 = (rc.top < 0) ? 0 : rc.top;
    int x1 = (rc.right > g_dib_w) ? g_dib_w : rc.right;
    int y1 = (rc.bottom > g_dib_h) ? g_dib_h : rc.bottom;

    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    for (int y = y0; y < y1; y++) {
        uint32_t *row = g_dib_pixels + (size_t)y * (size_t)g_dib_w;
        for (int x = x0; x < x1; x++) {
            row[x] = color;
        }
    }
}

static void stroke_rect_argb(RECT rc, int thickness, uint32_t color) {
    if (thickness <= 0) {
        return;
    }
    fill_rect_argb((RECT){ rc.left, rc.top, rc.right, rc.top + thickness }, color);
    fill_rect_argb((RECT){ rc.left, rc.bottom - thickness, rc.right, rc.bottom }, color);
    fill_rect_argb((RECT){ rc.left, rc.top + thickness, rc.left + thickness, rc.bottom - thickness }, color);
    fill_rect_argb((RECT){ rc.right - thickness, rc.top + thickness, rc.right, rc.bottom - thickness }, color);
}

static void fixup_gdi_text_alpha(RECT rc, uint32_t bg_premul) {
    int x0 = (rc.left < 0) ? 0 : rc.left;
    int y0 = (rc.top < 0) ? 0 : rc.top;
    int x1 = (rc.right > g_dib_w) ? g_dib_w : rc.right;
    int y1 = (rc.bottom > g_dib_h) ? g_dib_h : rc.bottom;

    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    uint32_t bg_a = (bg_premul >> 24) & 0xFFu;
    uint32_t bg_r = (bg_premul >> 16) & 0xFFu;
    uint32_t den  = (bg_r < 255u) ? (255u - bg_r) : 1u;

    for (int y = y0; y < y1; y++) {
        uint32_t *row = g_dib_pixels + (size_t)y * (size_t)g_dib_w;
        for (int x = x0; x < x1; x++) {
            uint32_t px = row[x];
            if ((px >> 24) == 0 && px != 0) {
                uint32_t out_r = (px >> 16) & 0xFFu;
                uint32_t num   = (out_r > bg_r) ? (out_r - bg_r) : 0u;
                uint32_t new_a = bg_a + ((255u - bg_a) * num + den / 2u) / den;
                if (new_a > 255u) {
                    new_a = 255u;
                }
                row[x] = (px & 0x00FFFFFFu) | (new_a << 24);
            }
        }
    }
}

static bool prepare_internal_window(HWND hwnd) {
    if (!config_get()->virtual_desktops) {
        return true;
    }
    GUID current = {};
    GUID owner = {};
    if (!desktops_get_current_id(&current)) {
        return false;
    }
    if (desktops_get_window_id(hwnd, &owner) && memcmp(&owner, &current, sizeof(current)) == 0) {
        return true;
    }
    return desktops_move_internal_window(hwnd, &current);
}

static void render_and_present(MonitorZones *mon, int hovered_zone_idx) {
    RECT work  = mon->work_area;
    int width  = work.right - work.left;
    int height = work.bottom - work.top;
    if (!ensure_dib_surface(width, height)) {
        return;
    }

    // Move window onto target monitor first so GetDpiForWindow reflects that display's DPI
    SetWindowPos(
        g_overlay_hwnd, HWND_TOPMOST,
        work.left, work.top, width, height,
        SWP_NOACTIVATE
    );

    UINT dpi = GetDpiForWindow(g_overlay_hwnd);
    if (dpi == 0) {
        dpi = 96;
    }

    memset(g_dib_pixels, 0, (size_t)width * (size_t)height * sizeof(uint32_t));

    const WMStackConfig *cfg = config_get();

    int margin       = MulDiv(cfg->overlay_card_margin_px, (int)dpi, 96);
    int border_norm  = MulDiv(2, (int)dpi, 96);
    int border_hover = MulDiv(4, (int)dpi, 96);
    if (border_norm < 1) {
        border_norm = 1;
    }
    if (border_hover < 2) {
        border_hover = 2;
    }

    uint32_t fill_inactive   = make_premul_argb(cfg->inactive_fill.a, cfg->inactive_fill.r, cfg->inactive_fill.g, cfg->inactive_fill.b);
    uint32_t border_inactive = make_premul_argb(cfg->inactive_border.a, cfg->inactive_border.r, cfg->inactive_border.g, cfg->inactive_border.b);
    uint32_t fill_active     = make_premul_argb(cfg->active_fill.a, cfg->active_fill.r, cfg->active_fill.g, cfg->active_fill.b);
    uint32_t border_active   = make_premul_argb(cfg->active_border.a, cfg->active_border.r, cfg->active_border.g, cfg->active_border.b);

    HFONT title_font = CreateFontW(
        -MulDiv(28, (int)dpi, 96), 0, 0, 0, FW_BOLD,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS,
        L"Segoe UI"
    );
    HFONT sub_font = CreateFontW(
        -MulDiv(13, (int)dpi, 96), 0, 0, 0, FW_SEMIBOLD,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS,
        L"Segoe UI"
    );

    SetBkMode(g_mem_dc, TRANSPARENT);
    SetTextColor(g_mem_dc, RGB(255, 255, 255));

    const wchar_t *layout_title = zones_layout_name(mon->layout);

    for (size_t i = 0; i < mon->zone_count; i++) {
        bool is_hovered = ((int)i == hovered_zone_idx);

        bool has_real_spacing = (mon->zones[i].rect.padding_px > 0) ||
                                (cfg->spacing.zone_gap_px > 0) ||
                                (cfg->spacing.edge_padding.value > 0.0);
        int card_margin = has_real_spacing ? 0 : margin;
        RECT zr = zones_compute_pixel_rect(work, mon->zones[i].rect);
        RECT card = {
            .left   = (zr.left - work.left) + card_margin,
            .top    = (zr.top - work.top) + card_margin,
            .right  = (zr.right - work.left) - card_margin,
            .bottom = (zr.bottom - work.top) - card_margin,
        };
        if (card.right <= card.left || card.bottom <= card.top) {
            continue;
        }

        uint32_t fill_col   = is_hovered ? fill_active : fill_inactive;
        uint32_t border_col = is_hovered ? border_active : border_inactive;
        int      b_thick    = is_hovered ? border_hover : border_norm;

        fill_rect_argb(card, fill_col);
        stroke_rect_argb(card, b_thick, border_col);

        RECT inner = {
            .left   = card.left + b_thick + 4,
            .top    = card.top + b_thick + 4,
            .right  = card.right - b_thick - 4,
            .bottom = card.bottom - b_thick - 4,
        };
        if (inner.right <= inner.left || inner.bottom <= inner.top) {
            continue;
        }

        int mid_y = (inner.top + inner.bottom) / 2;
        RECT num_rc = {
            .left   = inner.left,
            .top    = mid_y - MulDiv(34, (int)dpi, 96),
            .right  = inner.right,
            .bottom = mid_y + MulDiv(4, (int)dpi, 96),
        };
        RECT sub_rc = {
            .left   = inner.left,
            .top    = mid_y + MulDiv(6, (int)dpi, 96),
            .right  = inner.right,
            .bottom = mid_y + MulDiv(34, (int)dpi, 96),
        };

        wchar_t num_buf[32] = {};
        swprintf(num_buf, 32, L"%zu", i + 1);

        wchar_t sub_buf[128] = {};
        size_t stacked = mon->zones[i].count;
        swprintf(
            sub_buf, 128, L"%ls  |  %zu window%ls",
            layout_title, stacked, (stacked == 1) ? L"" : L"s"
        );

        HGDIOBJ prev_font = nullptr;
        if (title_font != nullptr) {
            prev_font = SelectObject(g_mem_dc, title_font);
        }
        DrawTextW(g_mem_dc, num_buf, -1, &num_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        if (sub_font != nullptr) {
            SelectObject(g_mem_dc, sub_font);
        }
        DrawTextW(g_mem_dc, sub_buf, -1, &sub_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        if (prev_font != nullptr) {
            SelectObject(g_mem_dc, prev_font);
        }

        fixup_gdi_text_alpha(inner, fill_col);
    }

    if (title_font != nullptr) {
        DeleteObject(title_font);
    }
    if (sub_font != nullptr) {
        DeleteObject(sub_font);
    }

    HDC screen_dc = GetDC(nullptr);
    if (screen_dc != nullptr) {
        POINT pt_dst = { work.left, work.top };
        SIZE  sz_wnd = { width, height };
        POINT pt_src = { 0, 0 };
        BLENDFUNCTION blend = {
            .BlendOp             = AC_SRC_OVER,
            .BlendFlags          = 0,
            .SourceConstantAlpha = 255,
            .AlphaFormat         = AC_SRC_ALPHA,
        };

        UpdateLayeredWindow(
            g_overlay_hwnd, screen_dc,
            &pt_dst, &sz_wnd,
            g_mem_dc, &pt_src,
            0, &blend, ULW_ALPHA
        );
        ReleaseDC(nullptr, screen_dc);
    }

    if (!g_visible) {
        ShowWindow(g_overlay_hwnd, SW_SHOWNOACTIVATE);
        SetWindowPos(
            g_overlay_hwnd, HWND_TOPMOST,
            0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE
        );
        g_visible = true;
    }
}

static COLORREF resolve_selection_border_rgb(uint8_t *out_alpha) {
    const WMStackConfig *cfg = config_get();
    uint8_t r = cfg->selection_border.custom_color.r;
    uint8_t g = cfg->selection_border.custom_color.g;
    uint8_t b = cfg->selection_border.custom_color.b;
    if (out_alpha != nullptr) {
        *out_alpha = cfg->selection_border.alpha;
    }

    if (cfg->selection_border.use_accent_color) {
        bool got_accent = false;

        // Windows 10/11 stores the live System Accent Color as ABGR DWORD here
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
            DWORD abgr = 0;
            DWORD size = sizeof(abgr);
            DWORD type = 0;
            if (RegQueryValueExW(key, L"AccentColor", nullptr, &type, (LPBYTE)&abgr, &size) == ERROR_SUCCESS &&
                type == REG_DWORD) {
                r          = (uint8_t)(abgr & 0xFFu);
                g          = (uint8_t)((abgr >> 8) & 0xFFu);
                b          = (uint8_t)((abgr >> 16) & 0xFFu);
                got_accent = true;
            }
            RegCloseKey(key);
        }

        if (!got_accent) {
            DWORD colorization = 0;
            BOOL opaque        = FALSE;
            if (SUCCEEDED(DwmGetColorizationColor(&colorization, &opaque))) {
                r = (uint8_t)((colorization >> 16) & 0xFFu);
                g = (uint8_t)((colorization >> 8) & 0xFFu);
                b = (uint8_t)(colorization & 0xFFu);
            } else {
                r = 0;
                g = 120;
                b = 215;
            }
        }
    }

    return RGB(r, g, b);
}

static HWND g_last_observed_fg = nullptr;
static HWND g_last_focused     = nullptr; // Survives cache invalidation, so a reload is not a focus change

// Set while an explicitly selected zone is outlined even though the focused window is unmanaged
static bool g_explicit_selection    = false;
static HWND g_explicit_selection_fg = nullptr;

static HWND get_foreground_root(void) {
    HWND fg   = GetForegroundWindow();
    HWND root = (fg != nullptr) ? GetAncestor(fg, GA_ROOT) : nullptr;
    return (root != nullptr) ? root : fg;
}

// The border belongs to the focused managed window. Floating, excluded and other unmanaged
// windows must never have it drawn over them, whichever event triggered the refresh.
static bool foreground_allows_border(HWND fg) {
    if (fg != nullptr && zones_find_window(fg, nullptr, nullptr, nullptr)) {
        g_explicit_selection = false;
        return true;
    }
    if (g_explicit_selection && fg != g_explicit_selection_fg) {
        g_explicit_selection = false;
    }
    return g_explicit_selection;
}

// A maximized or fullscreen window has left its zone, so an outline would cut across it
static bool g_border_overridden = false;

static bool focused_window_overrides_zone(void) {
    HWND     fg       = get_foreground_root();
    HMONITOR hmon     = nullptr;
    size_t   zone_idx = 0;
    return fg != nullptr && zones_find_window(fg, &hmon, &zone_idx, nullptr) &&
           zones_window_overrides_zone(fg, zones_get_monitor(hmon), zone_idx);
}

static bool is_overlay_internal_hwnd(HWND hwnd) {
    return hwnd == g_border_hwnd || hwnd == g_overlay_hwnd || hwnd == g_badge_hwnd;
}

// Returns the window the border goes directly below: the lowest visible one above the focused
// managed window. Usually that is the bottom of the topmost band. When the focused window is not
// on top (focus_follows_mouse does not raise it), floating and excluded windows covering it also
// cover the border. With no managed window focused, use the bottom of the topmost band.
static HWND find_border_insert_after(void) {
    HWND fg          = get_foreground_root();
    bool fg_managed  = fg != nullptr && zones_find_window(fg, nullptr, nullptr, nullptr);
    HWND above_fg    = nullptr;
    HWND low_topmost = nullptr;
    HWND cur         = GetTopWindow(nullptr);
    while (cur != nullptr) {
        if (fg_managed && cur == fg) {
            return (above_fg != nullptr) ? above_fg : HWND_TOPMOST;
        }
        bool topmost = (GetWindowLongPtrW(cur, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (!fg_managed && !topmost) {
            break; // Left the topmost band
        }
        if (!is_overlay_internal_hwnd(cur) && IsWindowVisible(cur)) {
            DWORD cloaked = 0;
            bool is_cloaked = SUCCEEDED(DwmGetWindowAttribute(cur, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
                              cloaked != 0;
            if (!is_cloaked) {
                above_fg = cur;
                if (topmost) {
                    low_topmost = cur;
                }
            }
        }
        cur = GetWindow(cur, GW_HWNDNEXT);
    }
    return (low_topmost != nullptr) ? low_topmost : HWND_TOPMOST;
}

static void sync_border_with_foreground(void) {
    if (!hooks_sync_virtual_desktop()) {
        return;
    }
    HWND fg = get_foreground_root();

    if (fg == g_last_observed_fg) {
        // Maximizing or entering fullscreen does not change the focus
        if (focused_window_overrides_zone() != g_border_overridden) {
            overlay_update_selection_border();
        }
        // Still keep the border below windows newly opened or raised above the focused one
        HWND insert_after = find_border_insert_after();
        if (g_border_visible && g_border_hwnd != nullptr) {
            SetWindowPos(
                g_border_hwnd, insert_after,
                0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE
            );
        }
        if (g_badge_visible && g_badge_hwnd != nullptr) {
            SetWindowPos(
                g_badge_hwnd, insert_after,
                0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE
            );
        }
        return;
    }

    g_last_observed_fg = fg;

    if (fg != nullptr && zones_find_window(fg, nullptr, nullptr, nullptr)) {
        zones_on_window_foreground(fg);
    }
    overlay_on_focus_changed(fg);
}

static LRESULT CALLBACK border_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps = {};
            HDC hdc = BeginPaint(hwnd, &ps);
            if (hdc != nullptr && g_border_brush != nullptr) {
                RECT client = {};
                GetClientRect(hwnd, &client);
                FillRect(hdc, &client, g_border_brush);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_DWMCOLORIZATIONCOLORCHANGED:
            PostMessageW(hwnd, WM_REFRESH_BORDER, 0, 0);
            return 0;

        case WM_REFRESH_BORDER:
            g_border_cached_rgb = 0xFFFFFFFFu;
            overlay_update_selection_border();
            return 0;

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static LRESULT CALLBACK overlay_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_ERASEBKGND:
            return 1;


        case WM_TIMER:
            if (wparam == TIMER_FG_SYNC) {
                sync_border_with_foreground();
                return 0;
            }
            if (wparam == TIMER_LAYOUT_FLASH) {
                KillTimer(hwnd, TIMER_LAYOUT_FLASH);
                if (g_flashing) {
                    g_flashing = false;
                    overlay_hide();
                }
                return 0;
            }
            if (reveal_on_timer(&g_border_reveal, wparam)) {
                if (!config_get()->selection_border.autohide) {
                    reveal_stop(&g_border_reveal); // Turned off by a config reload mid-fade
                } else if (!g_border_reveal.active) {
                    overlay_hide_selection_border();
                } else if (g_border_visible) {
                    g_border_cached_a = border_effective_alpha(config_get()->selection_border.alpha);
                    SetLayeredWindowAttributes(g_border_hwnd, 0, g_border_cached_a, LWA_ALPHA);
                }
                return 0;
            }
            if (reveal_on_timer(&g_badge_reveal, wparam)) {
                if (!g_badge_reveal.active) {
                    overlay_hide_stack_badges();
                } else {
                    BLENDFUNCTION blend = {
                        .BlendOp             = AC_SRC_OVER,
                        .BlendFlags          = 0,
                        .SourceConstantAlpha = (BYTE)g_badge_reveal.alpha,
                        .AlphaFormat         = AC_SRC_ALPHA,
                    };
                    if (g_badge_visible && g_badge_hwnd != nullptr) {
                        UpdateLayeredWindow(
                            g_badge_hwnd, nullptr,
                            nullptr, nullptr,
                            nullptr, nullptr,
                            0, &blend, ULW_ALPHA
                        );
                    }
                }
                return 0;
            }
            break;

        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

bool overlay_init(HINSTANCE hinstance) {
    if (g_overlay_hwnd != nullptr) {
        return true;
    }

    g_overlay_hinst = (hinstance != nullptr) ? hinstance : GetModuleHandleW(nullptr);

    WNDCLASSEXW wc = {
        .cbSize        = sizeof(WNDCLASSEXW),
        .style         = CS_HREDRAW | CS_VREDRAW,
        .lpfnWndProc   = overlay_wnd_proc,
        .hInstance     = g_overlay_hinst,
        .hCursor       = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW),
        .lpszClassName = OVERLAY_CLASS_NAME,
    };

    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    DWORD ex_style = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
                     WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;

    g_overlay_hwnd = CreateWindowExW(
        ex_style,
        OVERLAY_CLASS_NAME,
        L"WMStack Zone Preview",
        WS_POPUP,
        0, 0, 1, 1,
        nullptr, nullptr, g_overlay_hinst, nullptr
    );

    if (g_overlay_hwnd == nullptr) {
        return false;
    }

    zones_add_internal_window(g_overlay_hwnd);

    // Topmost hollow border guarantees instant visibility over the focused managed window;
    // it is hidden immediately whenever an unmanaged/floating/dialog window takes focus.
    DWORD border_ex_style = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
                            WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;

    WNDCLASSEXW bwc = {
        .cbSize        = sizeof(WNDCLASSEXW),
        .style         = CS_HREDRAW | CS_VREDRAW,
        .lpfnWndProc   = border_wnd_proc,
        .hInstance     = g_overlay_hinst,
        .hCursor       = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW),
        .lpszClassName = BORDER_CLASS_NAME,
    };
    if (RegisterClassExW(&bwc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
        g_border_hwnd = CreateWindowExW(
            border_ex_style,
            BORDER_CLASS_NAME,
            L"WMStack Selection Border",
            WS_POPUP,
            0, 0, 1, 1,
            nullptr, nullptr, g_overlay_hinst, nullptr
        );
        if (g_border_hwnd != nullptr) {
            zones_add_internal_window(g_border_hwnd);
        }
    }

    WNDCLASSEXW badge_wc = {
        .cbSize        = sizeof(WNDCLASSEXW),
        .style         = CS_HREDRAW | CS_VREDRAW,
        .lpfnWndProc   = overlay_wnd_proc,
        .hInstance     = g_overlay_hinst,
        .hCursor       = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW),
        .lpszClassName = BADGE_CLASS_NAME,
    };
    RegisterClassExW(&badge_wc);

    // Desktop reconciliation must keep running even when the optional border is unavailable.
    return SetTimer(g_overlay_hwnd, TIMER_FG_SYNC, FG_SYNC_INTERVAL_MS, nullptr) != 0;
}

void overlay_shutdown(void) {
    overlay_hide();
    overlay_hide_selection_border();
    overlay_hide_stack_badges();
    free_dib_surface();

    if (g_badge_hwnd != nullptr) {
        zones_remove_internal_window(g_badge_hwnd);
        DestroyWindow(g_badge_hwnd);
        g_badge_hwnd    = nullptr;
        g_badge_visible = false;
    }

    if (g_border_brush != nullptr) {
        DeleteObject(g_border_brush);
        g_border_brush = nullptr;
    }

    if (g_border_hwnd != nullptr) {
        zones_remove_internal_window(g_border_hwnd);
        DestroyWindow(g_border_hwnd);
        g_border_hwnd = nullptr;
    }

    if (g_overlay_hwnd != nullptr) {
        KillTimer(g_overlay_hwnd, TIMER_FG_SYNC);
        zones_remove_internal_window(g_overlay_hwnd);
        DestroyWindow(g_overlay_hwnd);
        g_overlay_hwnd = nullptr;
    }

    if (g_overlay_hinst != nullptr) {
        UnregisterClassW(BADGE_CLASS_NAME, g_overlay_hinst);
        UnregisterClassW(BORDER_CLASS_NAME, g_overlay_hinst);
        UnregisterClassW(OVERLAY_CLASS_NAME, g_overlay_hinst);
    }
}

HWND overlay_get_hwnd(void) {
    return g_overlay_hwnd;
}

bool overlay_is_visible(void) {
    return g_visible;
}

void overlay_show_zones(HMONITOR hmon, int hovered_zone_idx) {
    if (!hooks_sync_virtual_desktop() || g_overlay_hwnd == nullptr || hmon == nullptr) {
        return;
    }

    if (g_flashing) {
        KillTimer(g_overlay_hwnd, TIMER_LAYOUT_FLASH);
        g_flashing = false;
    }

    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr) {
        return;
    }

    if (g_visible &&
        g_cached_hmon == hmon &&
        g_cached_layout == mon->layout &&
        g_cached_hover == hovered_zone_idx &&
        EqualRect(&g_cached_work, &mon->work_area)) {
        return;
    }

    if (!prepare_internal_window(g_overlay_hwnd)) {
        overlay_hide();
        return;
    }

    g_cached_hmon   = hmon;
    g_cached_layout = mon->layout;
    g_cached_hover  = hovered_zone_idx;
    g_cached_work   = mon->work_area;

    render_and_present(mon, hovered_zone_idx);
}

void overlay_flash_layout(HMONITOR hmon) {
    if (!hooks_sync_virtual_desktop() || g_overlay_hwnd == nullptr || hmon == nullptr) {
        return;
    }

    // Force fresh render so new layout name and geometry always paint immediately
    g_cached_hover = -99;
    overlay_show_zones(hmon, -1);
    if (!g_visible) {
        return;
    }

    g_flashing = true;
    SetTimer(g_overlay_hwnd, TIMER_LAYOUT_FLASH, config_get()->overlay_flash_ms, nullptr);
}

// Hides the window only: a running reveal survives, so a momentary loss of the foreground while
// WMStack switches windows does not swallow the border the user just asked for.
static void hide_border_window(void) {
    if (g_border_hwnd == nullptr) {
        return;
    }
    if (g_border_visible) {
        ShowWindow(g_border_hwnd, SW_HIDE);
        g_border_visible = false;
    }
    g_border_cached_rc  = (RECT){};
    g_border_cached_rgb = 0xFFFFFFFFu;
    g_border_cached_a   = 0;
    g_border_cached_thk = 0;
}

void overlay_hide_selection_border(void) {
    reveal_stop(&g_border_reveal);
    hide_border_window();
}

void overlay_reveal_selection_border(void) {
    if (config_get()->selection_border.autohide) {
        reveal_start(&g_border_reveal);
    }
    overlay_update_selection_border();
}

void overlay_on_focus_changed(HWND focused) {
    if (focused == nullptr || focused == g_last_focused) {
        overlay_update_selection_border();
        return;
    }
    g_last_focused = focused;
    overlay_reveal_selection_border();
}

void overlay_update_selection_border(void) {
    if (!hooks_sync_virtual_desktop()) {
        overlay_hide_selection_border();
        overlay_hide_stack_badges();
        return;
    }
    if (g_border_hwnd == nullptr) {
        return;
    }

    const WMStackConfig *cfg = config_get();
    if (!cfg->selection_border.enabled) {
        hide_border_window();
        return;
    }

    RECT rc = {};
    g_border_overridden = focused_window_overrides_zone();
    if (g_border_overridden || !foreground_allows_border(get_foreground_root()) ||
        !zones_get_selected_zone(nullptr, nullptr, &rc)) {
        hide_border_window();
        return;
    }

    // With autohide, a refresh only keeps a running reveal up to date; it never starts one
    if (cfg->selection_border.autohide && !g_border_reveal.active) {
        hide_border_window();
        return;
    }

    if (!prepare_internal_window(g_border_hwnd)) {
        hide_border_window();
        return;
    }

    int width  = rc.right - rc.left;
    int height = rc.bottom - rc.top;
    int thick  = cfg->selection_border.thickness_px;
    if (width <= 0 || height <= 0) {
        hide_border_window();
        return;
    }
    if (thick < 1) {
        thick = 1;
    }

    uint8_t alpha     = 255;
    COLORREF rgb      = resolve_selection_border_rgb(&alpha);
    alpha             = border_effective_alpha(alpha);
    HWND insert_after = find_border_insert_after();

    bool geom_changed  = !g_border_visible || !EqualRect(&g_border_cached_rc, &rc) || g_border_cached_thk != thick;
    bool color_changed = !g_border_visible || g_border_cached_rgb != rgb;
    bool alpha_changed = !g_border_visible || g_border_cached_a != alpha;

    if (color_changed) {
        if (g_border_brush != nullptr) {
            DeleteObject(g_border_brush);
        }
        g_border_brush      = CreateSolidBrush(rgb);
        g_border_cached_rgb = rgb;
    }

    if (alpha_changed) {
        SetLayeredWindowAttributes(g_border_hwnd, 0, alpha, LWA_ALPHA);
        g_border_cached_a = alpha;
    }

    if (geom_changed) {
        SetWindowPos(
            g_border_hwnd, insert_after,
            rc.left, rc.top, width, height,
            SWP_NOACTIVATE
        );

        HRGN outer = CreateRectRgn(0, 0, width, height);
        HRGN inner = CreateRectRgn(thick, thick, width - thick, height - thick);
        if (outer != nullptr && inner != nullptr) {
            CombineRgn(outer, outer, inner, RGN_DIFF);
            DeleteObject(inner);
            SetWindowRgn(g_border_hwnd, outer, TRUE); // Window takes ownership of outer HRGN
        } else {
            if (outer != nullptr) DeleteObject(outer);
            if (inner != nullptr) DeleteObject(inner);
        }

        g_border_cached_rc  = rc;
        g_border_cached_thk = thick;
    } else {
        SetWindowPos(
            g_border_hwnd, insert_after,
            0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE
        );
    }

    if (!g_border_visible) {
        ShowWindow(g_border_hwnd, SW_SHOWNOACTIVATE);
        g_border_visible = true;
    }

    if (geom_changed || color_changed) {
        InvalidateRect(g_border_hwnd, nullptr, FALSE);
    }
}

void overlay_show_explicit_selection(void) {
    g_explicit_selection    = true;
    g_explicit_selection_fg = get_foreground_root();
    g_last_observed_fg      = g_explicit_selection_fg; // Keep the sync timer from overriding the selection
    overlay_update_selection_border();
}

static HWND get_or_create_badge_hwnd(void) {
    if (g_badge_hwnd != nullptr) {
        return g_badge_hwnd;
    }

    DWORD ex_style = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
                     WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    HWND hwnd = CreateWindowExW(
        ex_style,
        BADGE_CLASS_NAME,
        L"WMStack Stack Indicator",
        WS_POPUP,
        0, 0, 1, 1,
        nullptr, nullptr, g_overlay_hinst, nullptr
    );
    if (hwnd != nullptr) {
        zones_add_internal_window(hwnd);
        g_badge_hwnd = hwnd;
    }
    return hwnd;
}

static bool is_monitor_covered_by_fullscreen(const MonitorZones *mon) {
    if (mon == nullptr) {
        return false;
    }
    HWND fg = GetForegroundWindow();
    if (fg == nullptr) {
        return false;
    }
    HWND root = GetAncestor(fg, GA_ROOT);
    if (root != nullptr) {
        fg = root;
    }
    if (!IsWindow(fg) || fg == GetDesktopWindow() || fg == GetShellWindow() ||
        is_overlay_internal_hwnd(fg)) {
        return false;
    }
    if (MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST) != mon->handle) {
        return false;
    }

    RECT fg_rc = {};
    if (!GetWindowRect(fg, &fg_rc)) {
        return false;
    }
    return fg_rc.left <= mon->monitor_area.left &&
           fg_rc.top <= mon->monitor_area.top &&
           fg_rc.right >= mon->monitor_area.right &&
           fg_rc.bottom >= mon->monitor_area.bottom;
}

static HICON get_window_small_icon(HWND hwnd) {
    if (hwnd == nullptr || !IsWindow(hwnd)) {
        return nullptr;
    }
    HICON icon = nullptr;
    DWORD_PTR res = 0;
    if (SendMessageTimeoutW(hwnd, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 25, &res) && res != 0) {
        return (HICON)res;
    }
    if (SendMessageTimeoutW(hwnd, WM_GETICON, ICON_SMALL, 0, SMTO_ABORTIFHUNG, 25, &res) && res != 0) {
        return (HICON)res;
    }
    icon = (HICON)GetClassLongPtrW(hwnd, GCLP_HICONSM);
    if (icon != nullptr) {
        return icon;
    }
    if (SendMessageTimeoutW(hwnd, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG, 25, &res) && res != 0) {
        return (HICON)res;
    }
    return (HICON)GetClassLongPtrW(hwnd, GCLP_HICON);
}

static inline float clampf01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static inline float sdf_round_rect(float px, float py, float cx, float cy, float hx, float hy, float r) {
    float qx       = fabsf(px - cx) - (hx - r);
    float qy       = fabsf(py - cy) - (hy - r);
    float ox       = (qx > 0.0f) ? qx : 0.0f;
    float oy       = (qy > 0.0f) ? qy : 0.0f;
    float out_dist = sqrtf(ox * ox + oy * oy);
    float in_dist  = fminf(fmaxf(qx, qy), 0.0f);
    return out_dist + in_dist - r;
}

static inline uint32_t blend_premul_over(uint32_t dst, uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa) {
    if (sa == 0) {
        return dst;
    }
    uint32_t spr = ((uint32_t)sr * sa + 127u) / 255u;
    uint32_t spg = ((uint32_t)sg * sa + 127u) / 255u;
    uint32_t spb = ((uint32_t)sb * sa + 127u) / 255u;
    if (sa == 255u || (dst >> 24) == 0) {
        return ((uint32_t)sa << 24) | (spr << 16) | (spg << 8) | spb;
    }

    uint32_t inv = 255u - sa;
    uint32_t da  = (dst >> 24) & 0xFFu;
    uint32_t dpr = (dst >> 16) & 0xFFu;
    uint32_t dpg = (dst >> 8) & 0xFFu;
    uint32_t dpb = dst & 0xFFu;

    uint32_t oa  = sa  + (da  * inv + 127u) / 255u;
    uint32_t opr = spr + (dpr * inv + 127u) / 255u;
    uint32_t opg = spg + (dpg * inv + 127u) / 255u;
    uint32_t opb = spb + (dpb * inv + 127u) / 255u;
    if (oa > 255u) oa = 255u;
    if (opr > 255u) opr = 255u;
    if (opg > 255u) opg = 255u;
    if (opb > 255u) opb = 255u;
    return (oa << 24) | (opr << 16) | (opg << 8) | opb;
}

static void draw_aa_round_rect(
    uint32_t *pixels,
    int stride_w,
    int height,
    float x0,
    float y0,
    float x1,
    float y1,
    float radius,
    uint8_t r,
    uint8_t g,
    uint8_t b,
    uint8_t a
) {
    if (a == 0 || x1 <= x0 || y1 <= y0) {
        return;
    }
    float cx = (x0 + x1) * 0.5f;
    float cy = (y0 + y1) * 0.5f;
    float hx = (x1 - x0) * 0.5f;
    float hy = (y1 - y0) * 0.5f;
    float rr = fminf(radius, fminf(hx, hy));

    int ix0 = (int)floorf(x0) - 1;
    int iy0 = (int)floorf(y0) - 1;
    int ix1 = (int)ceilf(x1) + 1;
    int iy1 = (int)ceilf(y1) + 1;
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > stride_w) ix1 = stride_w;
    if (iy1 > height) iy1 = height;

    for (int y = iy0; y < iy1; y++) {
        uint32_t *row = pixels + (size_t)y * (size_t)stride_w;
        float py = (float)y + 0.5f;
        for (int x = ix0; x < ix1; x++) {
            float px  = (float)x + 0.5f;
            float d   = sdf_round_rect(px, py, cx, cy, hx, hy, rr);
            float cov = clampf01(0.5f - d);
            if (cov > 0.0f) {
                uint8_t ea = (uint8_t)(cov * (float)a + 0.5f);
                row[x] = blend_premul_over(row[x], r, g, b, ea);
            }
        }
    }
}

static void draw_aa_round_rect_border(
    uint32_t *pixels,
    int stride_w,
    int height,
    float x0,
    float y0,
    float x1,
    float y1,
    float radius,
    float thickness,
    uint8_t r,
    uint8_t g,
    uint8_t b,
    uint8_t a
) {
    if (a == 0 || thickness <= 0.0f || x1 <= x0 || y1 <= y0) {
        return;
    }
    float cx = (x0 + x1) * 0.5f;
    float cy = (y0 + y1) * 0.5f;
    float hx = (x1 - x0) * 0.5f;
    float hy = (y1 - y0) * 0.5f;
    float rr = fminf(radius, fminf(hx, hy));

    int ix0 = (int)floorf(x0) - 1;
    int iy0 = (int)floorf(y0) - 1;
    int ix1 = (int)ceilf(x1) + 1;
    int iy1 = (int)ceilf(y1) + 1;
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > stride_w) ix1 = stride_w;
    if (iy1 > height) iy1 = height;

    for (int y = iy0; y < iy1; y++) {
        uint32_t *row = pixels + (size_t)y * (size_t)stride_w;
        float py = (float)y + 0.5f;
        for (int x = ix0; x < ix1; x++) {
            float px    = (float)x + 0.5f;
            float d     = sdf_round_rect(px, py, cx, cy, hx, hy, rr);
            float outer = clampf01(0.5f - d);
            float inner = clampf01(0.5f - (d + thickness));
            float cov   = outer - inner;
            if (cov > 0.0f) {
                uint8_t ea = (uint8_t)(cov * (float)a + 0.5f);
                row[x] = blend_premul_over(row[x], r, g, b, ea);
            }
        }
    }
}

static void fill_rect_buf(uint32_t *pixels, int stride_w, int height, RECT rc, uint32_t color) {
    int x0 = (rc.left < 0) ? 0 : rc.left;
    int y0 = (rc.top < 0) ? 0 : rc.top;
    int x1 = (rc.right > stride_w) ? stride_w : rc.right;
    int y1 = (rc.bottom > height) ? height : rc.bottom;
    for (int y = y0; y < y1; y++) {
        uint32_t *row = pixels + (size_t)y * (size_t)stride_w;
        for (int x = x0; x < x1; x++) {
            row[x] = color;
        }
    }
}

static void stroke_rect_buf(uint32_t *pixels, int stride_w, int height, RECT rc, int thickness, uint32_t color) {
    if (thickness <= 0) {
        return;
    }
    fill_rect_buf(pixels, stride_w, height, (RECT){ rc.left, rc.top, rc.right, rc.top + thickness }, color);
    fill_rect_buf(pixels, stride_w, height, (RECT){ rc.left, rc.bottom - thickness, rc.right, rc.bottom }, color);
    fill_rect_buf(pixels, stride_w, height, (RECT){ rc.left, rc.top + thickness, rc.left + thickness, rc.bottom - thickness }, color);
    fill_rect_buf(pixels, stride_w, height, (RECT){ rc.right - thickness, rc.top + thickness, rc.right, rc.bottom - thickness }, color);
}

static void fixup_icon_alpha_buf(uint32_t *pixels, int stride_w, int height, RECT rc) {
    int x0 = (rc.left < 0) ? 0 : rc.left;
    int y0 = (rc.top < 0) ? 0 : rc.top;
    int x1 = (rc.right > stride_w) ? stride_w : rc.right;
    int y1 = (rc.bottom > height) ? height : rc.bottom;
    for (int y = y0; y < y1; y++) {
        uint32_t *row = pixels + (size_t)y * (size_t)stride_w;
        for (int x = x0; x < x1; x++) {
            uint32_t px = row[x];
            if ((px >> 24) == 0 && (px & 0x00FFFFFFu) != 0) {
                row[x] = px | 0xFF000000u;
            }
        }
    }
}

static void fixup_text_alpha_buf(uint32_t *pixels, int stride_w, int height, RECT rc, uint32_t bg_premul) {
    int x0 = (rc.left < 0) ? 0 : rc.left;
    int y0 = (rc.top < 0) ? 0 : rc.top;
    int x1 = (rc.right > stride_w) ? stride_w : rc.right;
    int y1 = (rc.bottom > height) ? height : rc.bottom;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    uint32_t bg_a = (bg_premul >> 24) & 0xFFu;
    uint32_t bg_r = (bg_premul >> 16) & 0xFFu;
    uint32_t den  = (bg_r < 255u) ? (255u - bg_r) : 1u;

    for (int y = y0; y < y1; y++) {
        uint32_t *row = pixels + (size_t)y * (size_t)stride_w;
        for (int x = x0; x < x1; x++) {
            uint32_t px = row[x];
            if ((px >> 24) == 0 && px != 0) {
                uint32_t out_r = (px >> 16) & 0xFFu;
                uint32_t num   = (out_r > bg_r) ? (out_r - bg_r) : 0u;
                uint32_t new_a = bg_a + ((255u - bg_a) * num + den / 2u) / den;
                if (new_a > 255u) new_a = 255u;
                row[x] = (px & 0x00FFFFFFu) | (new_a << 24);
            }
        }
    }
}

void overlay_hide_stack_badges(void) {
    reveal_stop(&g_badge_reveal);
    if (g_badge_visible && g_badge_hwnd != nullptr) {
        ShowWindow(g_badge_hwnd, SW_HIDE);
        g_badge_visible = false;
    }
}

void overlay_show_stack_indicator(HMONITOR hmon, size_t zone_idx) {
    if (!hooks_sync_virtual_desktop()) {
        overlay_hide_stack_badges();
        return;
    }

    const WMStackConfig *cfg = config_get();
    if (!cfg->stack_indicator.enabled) {
        overlay_hide_stack_badges();
        return;
    }

    MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr || !mon->connected || zone_idx >= mon->zone_count ||
        is_monitor_covered_by_fullscreen(mon)) {
        overlay_hide_stack_badges();
        return;
    }

    const ZoneStack *z = &mon->zones[zone_idx];
    if (z->count <= 1) {
        overlay_hide_stack_badges();
        return;
    }

    HWND badge_hwnd = get_or_create_badge_hwnd();
    if (badge_hwnd == nullptr || !prepare_internal_window(badge_hwnd)) {
        overlay_hide_stack_badges();
        return;
    }

    RECT work = mon->work_area;
    RECT zr   = zones_compute_pixel_rect(work, z->rect);
    int zone_w = zr.right - zr.left;
    int zone_h = zr.bottom - zr.top;
    if (zone_w <= 0 || zone_h <= 0) {
        overlay_hide_stack_badges();
        return;
    }

    // Move onto the target monitor first so GetDpiForWindow returns its real DPI
    HWND insert_after = find_border_insert_after();
    SetWindowPos(
        badge_hwnd, insert_after,
        zr.left, zr.top, 1, 1,
        SWP_NOACTIVATE | SWP_NOREDRAW
    );
    UINT dpi = GetDpiForWindow(badge_hwnd);
    if (dpi == 0) {
        dpi = 96;
    }
    float scale = (float)dpi / 96.0f;

    int win_x = 0;
    int win_y = 0;
    int win_w = 0;
    int win_h = 0;

    HDC screen_dc = GetDC(nullptr);
    if (screen_dc == nullptr) {
        return;
    }

    HDC mem_dc = CreateCompatibleDC(screen_dc);
    if (mem_dc == nullptr) {
        ReleaseDC(nullptr, screen_dc);
        return;
    }

    HBITMAP dib_bmp    = nullptr;
    HBITMAP old_bmp    = nullptr;
    uint32_t *pixels   = nullptr;
    bool rendered      = false;

    if (cfg->stack_indicator.style == STACK_STYLE_TABS) {
        int margin  = MulDiv(8, (int)dpi, 96);
        int strip_w = zone_w - margin * 2;
        int pill_h  = MulDiv(24, (int)dpi, 96);
        if (strip_w > 20 && pill_h > 0) {
            bool at_bottom = (cfg->stack_indicator.position == STACK_POS_BOTTOM_LEFT ||
                              cfg->stack_indicator.position == STACK_POS_BOTTOM_RIGHT);
            win_x = zr.left + margin;
            win_y = at_bottom ? (zr.bottom - margin - pill_h) : (zr.top + margin);
            win_w = strip_w;
            win_h = pill_h;

            BITMAPINFO bmi = {};
            bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth       = win_w;
            bmi.bmiHeader.biHeight      = -win_h;
            bmi.bmiHeader.biPlanes      = 1;
            bmi.bmiHeader.biBitCount    = 32;
            bmi.bmiHeader.biCompression = BI_RGB;

            void *bits = nullptr;
            dib_bmp = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (dib_bmp != nullptr && bits != nullptr) {
                old_bmp = (HBITMAP)SelectObject(mem_dc, dib_bmp);
                pixels  = (uint32_t *)bits;
                memset(pixels, 0, (size_t)win_w * (size_t)win_h * sizeof(uint32_t));

                HFONT font = CreateFontW(
                    -MulDiv(12, (int)dpi, 96), 0, 0, 0, FW_SEMIBOLD,
                    FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                    CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                    L"Segoe UI"
                );
                HGDIOBJ prev_font = (font != nullptr) ? SelectObject(mem_dc, font) : nullptr;
                SetBkMode(mem_dc, TRANSPARENT);

                uint32_t bg_norm   = make_premul_argb(215, 20, 26, 36);
                uint32_t bg_active = make_premul_argb(230, cfg->active_fill.r, cfg->active_fill.g, cfg->active_fill.b);
                uint32_t bd_norm   = make_premul_argb(220, cfg->inactive_border.r, cfg->inactive_border.g, cfg->inactive_border.b);
                uint32_t bd_active = make_premul_argb(255, cfg->active_border.r, cfg->active_border.g, cfg->active_border.b);

                int gap       = MulDiv(3, (int)dpi, 96);
                int total_gap = gap * (int)(z->count - 1);
                int tab_w     = (strip_w - total_gap) / (int)z->count;
                if (tab_w < MulDiv(24, (int)dpi, 96)) {
                    tab_w = MulDiv(24, (int)dpi, 96);
                }

                int icon_sz = MulDiv(16, (int)dpi, 96);
                int pad_x   = MulDiv(6, (int)dpi, 96);

                for (size_t w_idx = 0; w_idx < z->count; w_idx++) {
                    int tx = (int)w_idx * (tab_w + gap);
                    if (tx + tab_w > strip_w) {
                        break;
                    }
                    RECT tab_rc     = { tx, 0, tx + tab_w, pill_h };
                    bool active_tab = (w_idx == z->active_idx);
                    uint32_t fill   = active_tab ? bg_active : bg_norm;
                    uint32_t border = active_tab ? bd_active : bd_norm;

                    fill_rect_buf(pixels, win_w, win_h, tab_rc, fill);
                    stroke_rect_buf(pixels, win_w, win_h, tab_rc, 1, border);

                    int content_left = tab_rc.left + pad_x;
                    HICON icon = get_window_small_icon(z->windows[w_idx]);
                    if (icon != nullptr && tab_w >= icon_sz + pad_x * 2) {
                        int iy = (pill_h - icon_sz) / 2;
                        DrawIconEx(mem_dc, content_left, iy, icon, icon_sz, icon_sz, 0, nullptr, DI_NORMAL);
                        fixup_icon_alpha_buf(pixels, win_w, win_h, (RECT){ content_left, iy, content_left + icon_sz, iy + icon_sz });
                        content_left += icon_sz + MulDiv(4, (int)dpi, 96);
                    }

                    if (content_left + MulDiv(12, (int)dpi, 96) < tab_rc.right - pad_x) {
                        wchar_t title[64] = {};
                        if (GetWindowTextW(z->windows[w_idx], title, 64) <= 0) {
                            swprintf(title, 64, L"%zu", w_idx + 1);
                        }
                        RECT text_rc = { content_left, 0, tab_rc.right - pad_x, pill_h };
                        SetTextColor(mem_dc, RGB(242, 246, 252));
                        DrawTextW(mem_dc, title, -1, &text_rc,
                                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                        fixup_text_alpha_buf(pixels, win_w, win_h, text_rc, fill);
                    }
                }

                if (prev_font != nullptr) {
                    SelectObject(mem_dc, prev_font);
                }
                if (font != nullptr) {
                    DeleteObject(font);
                }
                rendered = true;
            }
        }
    } else {
        // Subtle vertical segmented capsule pill along the zone edge
        float pill_w     = 10.0f * scale;
        float bar_w      = 3.2f * scale;
        float active_h   = 18.0f * scale;
        float inactive_h = 10.0f * scale;
        float gap_y      = 4.5f * scale;
        float pad_y      = 5.0f * scale;
        float border_thk = fmaxf(1.0f, 1.0f * scale);

        float content_h = active_h + (float)(z->count - 1) * inactive_h + (float)(z->count - 1) * gap_y;
        float pill_h    = content_h + pad_y * 2.0f;

        float max_pill_h = fminf(180.0f * scale, (float)zone_h * 0.45f);
        if (pill_h > max_pill_h && max_pill_h > pad_y * 2.0f + 8.0f * scale) {
            float shrink = (max_pill_h - pad_y * 2.0f) / content_h;
            active_h   = fmaxf(4.0f * scale, active_h * shrink);
            inactive_h = fmaxf(2.5f * scale, inactive_h * shrink);
            gap_y      = fmaxf(2.0f * scale, gap_y * shrink);
            content_h  = active_h + (float)(z->count - 1) * inactive_h + (float)(z->count - 1) * gap_y;
            pill_h     = content_h + pad_y * 2.0f;
        }

        int aa_pad = 2;
        win_w = (int)ceilf(pill_w) + aa_pad * 2;
        win_h = (int)ceilf(pill_h) + aa_pad * 2;

        int inset = MulDiv(10, (int)dpi, 96);
        int edge_clamp = MulDiv(2, (int)dpi, 96);
        switch (cfg->stack_indicator.position) {
            case STACK_POS_RIGHT:
                win_x = zr.right - win_w / 2;
                win_y = (zr.top + zr.bottom - win_h) / 2;
                break;
            case STACK_POS_TOP_LEFT:
                win_x = zr.left + inset - aa_pad;
                win_y = zr.top + inset - aa_pad;
                break;
            case STACK_POS_TOP_RIGHT:
                win_x = zr.right - inset - win_w + aa_pad;
                win_y = zr.top + inset - aa_pad;
                break;
            case STACK_POS_BOTTOM_LEFT:
                win_x = zr.left + inset - aa_pad;
                win_y = zr.bottom - inset - win_h + aa_pad;
                break;
            case STACK_POS_BOTTOM_RIGHT:
                win_x = zr.right - inset - win_w + aa_pad;
                win_y = zr.bottom - inset - win_h + aa_pad;
                break;
            case STACK_POS_LEFT:
            default:
                win_x = zr.left - win_w / 2;
                win_y = (zr.top + zr.bottom - win_h) / 2;
                break;
        }

        if (win_x < work.left + edge_clamp) {
            win_x = work.left + edge_clamp;
        }
        if (win_x + win_w > work.right - edge_clamp) {
            win_x = work.right - edge_clamp - win_w;
        }
        if (win_y < work.top + edge_clamp) {
            win_y = work.top + edge_clamp;
        }
        if (win_y + win_h > work.bottom - edge_clamp) {
            win_y = work.bottom - edge_clamp - win_h;
        }

        BITMAPINFO bmi = {};
        bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth       = win_w;
        bmi.bmiHeader.biHeight      = -win_h;
        bmi.bmiHeader.biPlanes      = 1;
        bmi.bmiHeader.biBitCount    = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void *bits = nullptr;
        dib_bmp = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dib_bmp != nullptr && bits != nullptr) {
            old_bmp = (HBITMAP)SelectObject(mem_dc, dib_bmp);
            pixels  = (uint32_t *)bits;
            memset(pixels, 0, (size_t)win_w * (size_t)win_h * sizeof(uint32_t));

            float px0 = ((float)win_w - pill_w) * 0.5f;
            float py0 = ((float)win_h - pill_h) * 0.5f;
            float px1 = px0 + pill_w;
            float py1 = py0 + pill_h;
            float pr  = pill_w * 0.5f;

            // Dark translucent capsule body + crisp subtle rim
            draw_aa_round_rect(pixels, win_w, win_h, px0, py0, px1, py1, pr, 24, 27, 33, 228);
            draw_aa_round_rect_border(pixels, win_w, win_h, px0, py0, px1, py1, pr, border_thk, 118, 126, 140, 115);

            COLORREF accent_rgb = resolve_selection_border_rgb(nullptr);
            uint8_t ar = GetRValue(accent_rgb);
            uint8_t ag = GetGValue(accent_rgb);
            uint8_t ab = GetBValue(accent_rgb);

            float bx0 = ((float)win_w - bar_w) * 0.5f;
            float bx1 = bx0 + bar_w;
            float br  = bar_w * 0.5f;
            float cur_y = py0 + pad_y;

            for (size_t w_idx = 0; w_idx < z->count; w_idx++) {
                bool is_active = (w_idx == z->active_idx);
                float seg_h = is_active ? active_h : inactive_h;
                if (is_active) {
                    draw_aa_round_rect(pixels, win_w, win_h, bx0, cur_y, bx1, cur_y + seg_h, br, ar, ag, ab, 255);
                } else {
                    draw_aa_round_rect(pixels, win_w, win_h, bx0, cur_y, bx1, cur_y + seg_h, br, 206, 211, 220, 204);
                }
                cur_y += seg_h + gap_y;
            }

            rendered = true;
        }
    }

    if (rendered) {
        POINT pt_dst = { win_x, win_y };
        SIZE  sz_wnd = { win_w, win_h };
        POINT pt_src = { 0, 0 };
        BLENDFUNCTION blend = {
            .BlendOp             = AC_SRC_OVER,
            .BlendFlags          = 0,
            .SourceConstantAlpha = 255,
            .AlphaFormat         = AC_SRC_ALPHA,
        };
        UpdateLayeredWindow(
            badge_hwnd, screen_dc,
            &pt_dst, &sz_wnd,
            mem_dc, &pt_src,
            0, &blend, ULW_ALPHA
        );
        SetWindowPos(
            badge_hwnd, insert_after,
            win_x, win_y, win_w, win_h,
            SWP_NOACTIVATE
        );
        if (!g_badge_visible) {
            ShowWindow(badge_hwnd, SW_SHOWNOACTIVATE);
            g_badge_visible = true;
        }
        reveal_start(&g_badge_reveal);
    } else {
        overlay_hide_stack_badges();
    }

    if (old_bmp != nullptr) {
        SelectObject(mem_dc, old_bmp);
    }
    if (dib_bmp != nullptr) {
        DeleteObject(dib_bmp);
    }
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, screen_dc);
}

void overlay_show_stack_indicator_for_selected(void) {
    HMONITOR hmon   = nullptr;
    size_t zone_idx = 0;
    if (zones_get_selected_zone(&hmon, &zone_idx, nullptr)) {
        overlay_show_stack_indicator(hmon, zone_idx);
    }
}

void overlay_invalidate_cache(void) {
    g_cached_hmon       = nullptr;
    g_cached_hover      = -99;
    g_border_cached_rgb = 0xFFFFFFFFu;
    g_border_cached_thk = 0;
    g_last_observed_fg  = nullptr;
}

void overlay_hide(void) {
    if (g_overlay_hwnd == nullptr) {
        return;
    }

    if (g_flashing) {
        KillTimer(g_overlay_hwnd, TIMER_LAYOUT_FLASH);
        g_flashing = false;
    }

    if (g_visible) {
        ShowWindow(g_overlay_hwnd, SW_HIDE);
        g_visible = false;
    }

    // Release full-screen drag overlay DIB memory whenever hidden
    free_dib_surface();

    g_cached_hmon  = nullptr;
    g_cached_hover = -2;
}
