#include "overlay.h"
#include "config.h"
#include "desktops.h"
#include "hooks.h"
#include "zones.h"

#include <dwmapi.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const wchar_t *OVERLAY_CLASS_NAME = L"WMStackZoneOverlayClass";
static const wchar_t *BORDER_CLASS_NAME  = L"WMStackSelectionBorderClass";
constexpr UINT_PTR    TIMER_LAYOUT_FLASH = 101;
constexpr UINT_PTR    TIMER_FG_SYNC      = 102;
constexpr UINT        FG_SYNC_INTERVAL_MS = 80;
constexpr UINT        WM_REFRESH_BORDER   = WM_APP + 0x43;
constexpr UINT        WM_REFRESH_MONITORS = WM_APP + 0x44;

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

// Place the border at the BOTTOM of the WS_EX_TOPMOST band:
//   - Strictly ABOVE every normal managed window (0ms lag, immune to Foreground Lock)
//   - Strictly BELOW every other visible WS_EX_TOPMOST window (Always-on-Top Task Manager,
//     Start Menu, context menus, tooltips, drag preview overlay, etc.)
static HWND find_bottom_of_topmost_band(void) {
    HWND last_topmost = nullptr;
    HWND cur = GetTopWindow(nullptr);
    while (cur != nullptr) {
        if ((GetWindowLongPtrW(cur, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) {
            break; // Left the topmost band
        }
        if (cur != g_border_hwnd && IsWindowVisible(cur)) {
            DWORD cloaked = 0;
            bool is_cloaked = SUCCEEDED(DwmGetWindowAttribute(cur, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
                              cloaked != 0;
            if (!is_cloaked) {
                last_topmost = cur;
            }
        }
        cur = GetWindow(cur, GW_HWNDNEXT);
    }
    return (last_topmost != nullptr) ? last_topmost : HWND_TOPMOST;
}

static void sync_border_with_foreground(void) {
    if (!hooks_sync_virtual_desktop()) {
        return;
    }
    HWND fg = GetForegroundWindow();
    if (fg != nullptr) {
        HWND root = GetAncestor(fg, GA_ROOT);
        if (root != nullptr) {
            fg = root;
        }
    }

    if (fg == g_last_observed_fg) {
        // Still keep border below any newly opened WS_EX_TOPMOST window (e.g. Always-on-Top Task Manager)
        if (g_border_visible && g_border_hwnd != nullptr) {
            HWND insert_after = find_bottom_of_topmost_band();
            SetWindowPos(
                g_border_hwnd, insert_after,
                0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE
            );
        }
        return;
    }

    g_last_observed_fg = fg;

    if (fg != nullptr && zones_find_window(fg, nullptr, nullptr, nullptr)) {
        zones_on_window_foreground(fg);
        overlay_update_selection_border();
    } else {
        overlay_hide_selection_border();
    }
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

        case WM_DISPLAYCHANGE:
            PostMessageW(hwnd, WM_REFRESH_MONITORS, 0, 0);
            return 0;

        case WM_REFRESH_MONITORS:
            if (hooks_sync_virtual_desktop()) {
                zones_refresh_monitors();
                overlay_hide();
                overlay_invalidate_cache();
                overlay_update_selection_border();
            }
            return 0;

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

    // Desktop reconciliation must keep running even when the optional border is unavailable.
    return SetTimer(g_overlay_hwnd, TIMER_FG_SYNC, FG_SYNC_INTERVAL_MS, nullptr) != 0;
}

void overlay_shutdown(void) {
    overlay_hide();
    overlay_hide_selection_border();
    free_dib_surface();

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

void overlay_hide_selection_border(void) {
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

void overlay_update_selection_border(void) {
    if (!hooks_sync_virtual_desktop()) {
        overlay_hide_selection_border();
        return;
    }
    if (g_border_hwnd == nullptr) {
        return;
    }

    const WMStackConfig *cfg = config_get();
    if (!cfg->selection_border.enabled) {
        overlay_hide_selection_border();
        return;
    }

    RECT rc = {};
    if (!zones_get_selected_zone(nullptr, nullptr, &rc)) {
        overlay_hide_selection_border();
        return;
    }

    if (!prepare_internal_window(g_border_hwnd)) {
        overlay_hide_selection_border();
        return;
    }

    int width  = rc.right - rc.left;
    int height = rc.bottom - rc.top;
    int thick  = cfg->selection_border.thickness_px;
    if (width <= 0 || height <= 0) {
        overlay_hide_selection_border();
        return;
    }
    if (thick < 1) {
        thick = 1;
    }

    uint8_t alpha     = 255;
    COLORREF rgb      = resolve_selection_border_rgb(&alpha);
    HWND insert_after = find_bottom_of_topmost_band();

    // Update observed foreground so the UIPI sync timer knows about explicit selection changes
    HWND fg = GetForegroundWindow();
    if (fg != nullptr) {
        HWND root = GetAncestor(fg, GA_ROOT);
        if (root != nullptr) fg = root;
    }
    g_last_observed_fg = fg;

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
