#include "overlay.h"
#include "config.h"
#include "desktops.h"
#include "hooks.h"
#include "ipc.h"
#include "motion.h"
#include "panel.h"
#include "settings.h"
#include "style.h"
#include "zones.h"

#include <dwmapi.h>
#include <math.h>
#include <shellscalingapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const wchar_t *OVERLAY_CLASS_NAME = L"WMStackZoneOverlayClass";
static const wchar_t *BORDER_CLASS_NAME  = L"WMStackSelectionBorderClass";
static const wchar_t *HIGHLIGHT_CLASS_NAME = L"WMStackZoneHighlightClass";
static const wchar_t *BADGE_CLASS_NAME   = L"WMStackStackBadgeClass";
constexpr UINT_PTR    TIMER_LAYOUT_FLASH = 101;
constexpr UINT_PTR    TIMER_FG_SYNC      = 102;
constexpr UINT_PTR    TIMER_BADGE_HOLD   = 103;
constexpr UINT_PTR    TIMER_BADGE_FADE   = 104;
constexpr UINT_PTR    TIMER_BORDER_HOLD  = 105;
constexpr UINT_PTR    TIMER_BORDER_FADE  = 106;
constexpr UINT_PTR    TIMER_SYNC_SOON    = 107;
constexpr UINT        SYNC_SOON_MS        = 40;
constexpr UINT        FG_SYNC_INTERVAL_MS = 1000; // Events do the work; this only catches what they miss
constexpr UINT        FG_SYNC_FALLBACK_MS = 150;  // While desktop switches cannot be watched
constexpr UINT        FG_SYNC_SETTLE_MS   = 80;   // For a moment after a desktop switch
constexpr int         SETTLE_TICKS        = 8;
constexpr int         WATCH_RETRY_TICKS   = 14;
constexpr UINT        WM_DESKTOP_SWITCHED = WM_APP + 0x44;
constexpr UINT        REVEAL_HOLD_MS      = 950;
constexpr UINT        REVEAL_FADE_TICK_MS = 16;
constexpr double      REVEAL_FADE_MS      = 300.0;
constexpr double      OVERLAY_FADE_MS     = 150.0;
constexpr UINT        WM_REFRESH_BORDER   = WM_APP + 0x43;


static HWND      g_overlay_hwnd  = nullptr;
static HINSTANCE g_overlay_hinst = nullptr;
static bool      g_visible       = false; // False as soon as it starts to fade out
static bool      g_on_screen     = false;
static bool      g_flashing      = false;

static HMONITOR  g_cached_hmon   = nullptr;
static LayoutId  g_cached_layout = LAYOUT_SPLIT_50_50;
static int       g_cached_hover  = -2;
static RECT      g_cached_work   = {};
static size_t    g_cached_count  = 0;
static Zone      g_cached_zones[MAX_ZONES_PER_LAYOUT] = {};

static HDC       g_mem_dc        = nullptr;
static HBITMAP   g_dib_bmp       = nullptr;
static HBITMAP   g_old_bmp       = nullptr;
static uint32_t *g_dib_pixels    = nullptr;
static int       g_dib_w         = 0;
static int       g_dib_h         = 0;

// Opacity that eases to a new value
typedef struct {
    double from;
    double to;
    double value;
    double start;
} Fade;

static void fade_to(Fade *f, double to) {
    if (!motion_enabled()) {
        *f = (Fade){ .from = to, .to = to, .value = to };
    } else if (f->to != to) {
        *f = (Fade){ .from = f->value, .to = to, .value = f->value, .start = motion_now() };
        motion_request_frames();
    }
}

static bool fade_step(Fade *f) {
    if (f->value == f->to) {
        return false;
    }
    double p = (motion_now() - f->start) / OVERLAY_FADE_MS;
    f->value = (p >= 1.0) ? f->to : f->from + (f->to - f->from) * (p * (2.0 - p));
    return f->value != f->to;
}

// Rectangle whose edges spring to a new position, from wherever they currently are
typedef struct {
    RECT   to;
    RECT   value;
    Spring left, top, right, bottom;
    double last; // When the springs were stepped
} Glide;

static Glide glide_at(RECT rc) {
    return (Glide){
        .to     = rc,
        .value  = rc,
        .left   = { .value = rc.left, .target = rc.left },
        .top    = { .value = rc.top, .target = rc.top },
        .right  = { .value = rc.right, .target = rc.right },
        .bottom = { .value = rc.bottom, .target = rc.bottom },
    };
}

static double longer(double a, double b) {
    return fabs(a) > fabs(b) ? a : b;
}

static void glide_to(Glide *g, RECT to, UINT dpi) {
    if (!motion_enabled()) {
        *g = glide_at(to);
    } else if (!EqualRect(&g->to, &to)) {
        if (EqualRect(&g->value, &g->to)) { // At rest
            *g      = glide_at(g->value);
            g->last = motion_now();
        }
        g->to = to;
        SpringRates rates = motion_rates(longer(to.left - g->left.value, to.right - g->right.value),
                                         longer(to.top - g->top.value, to.bottom - g->bottom.value), dpi);
        spring_aim(&g->left, to.left, rates.x);
        spring_aim(&g->right, to.right, rates.x);
        spring_aim(&g->top, to.top, rates.y);
        spring_aim(&g->bottom, to.bottom, rates.y);
        motion_request_frames();
    }
}

static bool glide_step(Glide *g) {
    if (EqualRect(&g->value, &g->to)) {
        return false;
    }
    double now  = motion_now(), elapsed = now - g->last;
    g->last     = now;
    spring_step(&g->left, elapsed);
    spring_step(&g->top, elapsed);
    spring_step(&g->right, elapsed);
    spring_step(&g->bottom, elapsed);
    g->value = (RECT){ lround(g->left.value), lround(g->top.value), lround(g->right.value), lround(g->bottom.value) };
    // Edges that turned around at different speeds must not cross
    if (g->value.right <= g->value.left) g->value.right = g->value.left + 1;
    if (g->value.bottom <= g->value.top) g->value.bottom = g->value.top + 1;
    return true;
}

static Fade g_overlay_fade = {};

// The card under the cursor. A plain window below the overlay, so sliding it between zones costs
// no repainting and the zone number stays readable on top.
static HWND   g_highlight_hwnd  = nullptr;
static bool   g_highlight_shown = false;
static Fade   g_highlight_fade  = {};
static Glide  g_highlight_glide = {};
static HBRUSH g_highlight_brush = nullptr;

// The selection border is four thin windows (top, bottom, left, right; the first two include the
// corners), so even a border around a 4K zone takes little memory and is cheap to move.
// Shown only when a managed zone is focused or explicitly selected; hidden automatically
// whenever an unmanaged/excluded/floating window (Task Manager, dialogs, Start Menu) is active.
constexpr size_t BORDER_STRIPS = 4;
typedef struct {
    RECT     rc;
    COLORREF rgb;
    int      thick;
    int      radius;
    bool     valid;
} BorderLook;

static HWND       g_border_hwnds[BORDER_STRIPS] = {};
static bool       g_border_visible  = false;
static uint8_t    g_border_cached_a = 0;
static HMONITOR   g_border_hmon     = nullptr;
static BorderLook g_border_drawn    = {};
static Glide      g_border_glide    = {};
static bool       g_border_in_place = false; // No glide for the next update
static bool       g_sync_pending    = false;
static bool       g_desktops_watched = false;
static int        g_settle_ticks     = 0;
static int        g_watch_retry      = 0;
static HWND     g_badge_hwnd    = nullptr;
static bool     g_badge_visible = false;
static bool     g_badge_hovered = false;

// What the stack indicator shows, to repaint a permanent one only when needed and to know which
// tab was clicked
typedef struct {
    HMONITOR hmon;
    size_t   zone_idx;
    size_t   count;
    size_t   active_idx;
    HWND     windows[MAX_STACK];
    RECT     rc;
    uint32_t titles; // Hash
    int      tab_step; // Distance between tabs; 0 for the pill
} BadgeLook;
static BadgeLook g_badge_look = {};

// Show at full opacity, hold, then fade out. Shared by the stack indicator and the autohide border.
typedef struct {
    UINT_PTR hold_timer;
    UINT_PTR fade_timer;
    double   fade_start;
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
        if (!motion_enabled()) {
            r->alpha = 0;
            reveal_stop(r);
            return true;
        }
        r->fade_start = motion_now();
        SetTimer(g_overlay_hwnd, r->fade_timer, REVEAL_FADE_TICK_MS, nullptr);
        return false;
    }
    if (timer_id != r->fade_timer) {
        return false;
    }
    double p = (motion_now() - r->fade_start) / REVEAL_FADE_MS;
    if (p >= 1.0) {
        r->alpha = 0;
        reveal_stop(r);
    } else {
        r->alpha = (int)(255.0 * (1.0 - p * p * (3.0 - 2.0 * p)));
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

static inline uint32_t scale_premul(uint32_t color, float k) {
    uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        out |= (uint32_t)((float)((color >> shift) & 0xFFu) * k + 0.5f) << shift;
    }
    return out;
}

static void paint_span(uint32_t *row, int width, int x0, int x1, uint32_t color) {
    if (x0 < 0) x0 = 0;
    if (x1 > width) x1 = width;
    for (int x = x0; x < x1; x++) {
        row[x] = color;
    }
}

// Rounded card with a border, in premultiplied colors. The card may reach outside the buffer.
// Only the corners are anti-aliased per pixel, which keeps full-screen cards cheap.
static void paint_card(uint32_t *pixels, int buf_w, int buf_h, RECT rc, int radius, int thick,
                       uint32_t fill, uint32_t border) {
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) {
        return;
    }
    int limit = (w < h ? w : h) / 2;
    if (radius > limit) radius = limit;
    if (thick > limit) thick = limit;

    float cx = (float)(rc.left + rc.right) * 0.5f, cy = (float)(rc.top + rc.bottom) * 0.5f;
    int y0 = rc.top < 0 ? 0 : rc.top;
    int y1 = rc.bottom > buf_h ? buf_h : rc.bottom;
    for (int y = y0; y < y1; y++) {
        uint32_t *row    = pixels + (size_t)y * (size_t)buf_w;
        bool edge_row    = y < rc.top + thick || y >= rc.bottom - thick;
        bool corner_row  = y < rc.top + radius || y >= rc.bottom - radius;
        int  side        = corner_row ? radius : 0;
        if (edge_row) {
            paint_span(row, buf_w, rc.left + side, rc.right - side, border);
        } else {
            int ring = thick > side ? thick : side;
            paint_span(row, buf_w, rc.left + side, rc.left + ring, border);
            paint_span(row, buf_w, rc.left + ring, rc.right - ring, fill);
            paint_span(row, buf_w, rc.right - ring, rc.right - side, border);
        }
        for (int i = 0; i < side * 2; i++) {
            int x = i < side ? rc.left + i : rc.right - side * 2 + i;
            if (x < 0 || x >= buf_w) {
                continue;
            }
            float d     = sdf_round_rect((float)x + 0.5f, (float)y + 0.5f, cx, cy,
                                         (float)w * 0.5f, (float)h * 0.5f, (float)radius);
            float outer = clampf01(0.5f - d);
            float inner = clampf01(0.5f - d - (float)thick);
            row[x] = scale_premul(border, outer - inner) + scale_premul(fill, inner);
        }
    }
}

static int corner_radius_px(UINT dpi) {
    static int system_radius = -1;
    if (system_radius < 0) {
        // Windows 11 rounds window corners by 8 DIPs, Windows 10 not at all
        typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOW *);
        OSVERSIONINFOW info = { .dwOSVersionInfoSize = sizeof(info) };
        RtlGetVersionFn get = (RtlGetVersionFn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
        system_radius = (get != nullptr && get(&info) == 0 && info.dwBuildNumber >= 22000) ? 8 : 0;
    }
    int radius = config_get()->corner_radius;
    return MulDiv(radius >= 0 ? radius : system_radius, (int)dpi, 96);
}

static UINT monitor_dpi(HMONITOR hmon) {
    UINT x = 96, y = 96;
    return SUCCEEDED(GetDpiForMonitor(hmon, MDT_EFFECTIVE_DPI, &x, &y)) ? x : 96;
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

// GDI knows no alpha, so the text is drawn white on black first and then used as a mask
static void draw_text_over(HDC dc, uint32_t *pixels, int buf_w, int buf_h, const wchar_t *text, RECT rc,
                           UINT format, COLORREF color) {
    RECT area = {}, buffer = { 0, 0, buf_w, buf_h };
    if (!IntersectRect(&area, &rc, &buffer)) {
        return;
    }
    size_t    w = (size_t)(area.right - area.left), h = (size_t)(area.bottom - area.top);
    uint32_t *saved = malloc(w * h * sizeof(uint32_t));
    if (saved == nullptr) {
        return;
    }
    GdiFlush();
    for (size_t y = 0; y < h; y++) {
        uint32_t *row = pixels + ((size_t)area.top + y) * (size_t)buf_w + area.left;
        memcpy(saved + y * w, row, w * sizeof(uint32_t));
        memset(row, 0, w * sizeof(uint32_t));
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    DrawTextW(dc, text, -1, &rc, format);
    GdiFlush();
    for (size_t y = 0; y < h; y++) {
        uint32_t *row = pixels + ((size_t)area.top + y) * (size_t)buf_w + area.left;
        for (size_t x = 0; x < w; x++) {
            row[x] = blend_premul_over(saved[y * w + x], GetRValue(color), GetGValue(color), GetBValue(color),
                                       (uint8_t)((row[x] >> 8) & 0xFFu));
        }
    }
    free(saved);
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

static COLORREF accent_rgb(void);

static ConfigColor system_color(int index) {
    COLORREF rgb = GetSysColor(index);
    return (ConfigColor){ GetRValue(rgb), GetGValue(rgb), GetBValue(rgb), 255 };
}

static ConfigColor inactive_fill_color(void) {
    return style_contrast_theme() ? system_color(COLOR_WINDOW) : config_get()->inactive_fill;
}

static ConfigColor inactive_border_color(void) {
    return style_contrast_theme() ? system_color(COLOR_WINDOWTEXT) : config_get()->inactive_border;
}

// The text color for `fill`, which becomes opaque if no text could be read on it otherwise.
// Contrast themes define theirs as `contrast_index`.
static COLORREF readable_text(ConfigColor *fill, int contrast_index) {
    if (style_contrast_theme()) {
        return GetSysColor(contrast_index);
    }
    COLORREF rgb = RGB(fill->r, fill->g, fill->b), text = STYLE_LIGHT_TEXT;
    if (!style_text_on(rgb, fill->a, &text)) {
        fill->a = 255;
        style_text_on(rgb, 255, &text);
    }
    return text;
}

static uint32_t premul(ConfigColor c) {
    return make_premul_argb(c.a, c.r, c.g, c.b);
}

static ConfigColor active_fill_color(void) {
    if (style_contrast_theme()) {
        return system_color(COLOR_HIGHLIGHT);
    }
    ConfigColor c = config_get()->active_fill;
    if (config_get()->active_fill_accent) {
        COLORREF rgb = accent_rgb();
        c = (ConfigColor){ GetRValue(rgb), GetGValue(rgb), GetBValue(rgb), c.a };
    }
    return c;
}

static ConfigColor active_border_color(void) {
    if (style_contrast_theme()) {
        return system_color(COLOR_HIGHLIGHTTEXT);
    }
    ConfigColor c = config_get()->active_border;
    if (config_get()->active_border_accent) {
        COLORREF rgb = accent_rgb();
        c = (ConfigColor){ (uint8_t)((GetRValue(rgb) + 255) / 2), (uint8_t)((GetGValue(rgb) + 255) / 2),
                           (uint8_t)((GetBValue(rgb) + 255) / 2), c.a };
    }
    return c;
}

// Screen rectangle of a zone's card
static RECT zone_card_rect(const MonitorZones *mon, size_t i, UINT dpi) {
    const WMStackConfig *cfg = config_get();
    RECT rc = zones_compute_pixel_rect(mon->work_area, mon->zones[i].rect);
    if (mon->zones[i].rect.padding_px <= 0 && cfg->spacing.zone_gap_px <= 0 &&
        cfg->spacing.edge_padding.value <= 0.0) {
        int margin = MulDiv(cfg->overlay_card_margin_px, (int)dpi, 96);
        InflateRect(&rc, -margin, -margin);
    }
    return rc;
}

static HFONT create_overlay_font(int size, int weight, UINT dpi) {
    return CreateFontW(
        -MulDiv(size, (int)dpi, 96), 0, 0, 0, weight,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS,
        L"Segoe UI"
    );
}

static void draw_zone_card(const MonitorZones *mon, size_t i, bool hovered, UINT dpi) {
    RECT card = zone_card_rect(mon, i, dpi);
    OffsetRect(&card, -mon->work_area.left, -mon->work_area.top);
    if (card.right <= card.left || card.bottom <= card.top) {
        return;
    }

    // The highlight window below supplies the hovered card's fill and border
    uint32_t fill   = 0;
    uint32_t border = 0;
    if (!hovered) {
        fill   = premul(inactive_fill_color());
        border = premul(inactive_border_color());
    }
    int thick = MulDiv(1, (int)dpi, 96);
    paint_card(g_dib_pixels, g_dib_w, g_dib_h, card, corner_radius_px(dpi), thick < 1 ? 1 : thick, fill, border);

    RECT inner = card;
    InflateRect(&inner, -(thick + 6), -(thick + 6));
    if (inner.right <= inner.left || inner.bottom <= inner.top) {
        return;
    }
    int mid_y   = (inner.top + inner.bottom) / 2;
    RECT num_rc = { inner.left, mid_y - MulDiv(34, (int)dpi, 96), inner.right, mid_y + MulDiv(4, (int)dpi, 96) };
    RECT sub_rc = { inner.left, mid_y + MulDiv(6, (int)dpi, 96), inner.right, mid_y + MulDiv(34, (int)dpi, 96) };

    wchar_t num_buf[32] = {};
    swprintf(num_buf, 32, L"%zu", i + 1);
    wchar_t sub_buf[128] = {};
    size_t stacked = mon->zones[i].count;
    int    used    = 0;
    if (mon->workspaces[mon->workspace].used) { // Not before the first switch
        used = swprintf(sub_buf, 128, L"Workspace %zu  |  ", mon->workspace + 1);
    }
    swprintf(sub_buf + used, (size_t)(128 - used), L"%ls  |  %zu window%ls", zones_layout_name(mon->layout), stacked,
             stacked == 1 ? L"" : L"s");

    HFONT title_font = create_overlay_font(28, FW_BOLD, dpi);
    HFONT sub_font   = create_overlay_font(13, FW_SEMIBOLD, dpi);
    HGDIOBJ prev     = SelectObject(g_mem_dc, sub_font);
    SIZE sub_size    = {};
    GetTextExtentPoint32W(g_mem_dc, sub_buf, (int)wcslen(sub_buf), &sub_size);

    // Where the desktop shows through too much to read the text, it gets a solid plate
    ConfigColor back = hovered ? active_fill_color() : inactive_fill_color();
    BYTE        seen = back.a;
    COLORREF    text = readable_text(&back, hovered ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT);
    if (back.a != seen) {
        int  half  = sub_size.cx / 2 + MulDiv(16, (int)dpi, 96), mid_x = (inner.left + inner.right) / 2;
        RECT plate = { mid_x - half, num_rc.top - MulDiv(8, (int)dpi, 96), mid_x + half, sub_rc.bottom + MulDiv(4, (int)dpi, 96) };
        if (IntersectRect(&plate, &plate, &inner)) {
            draw_aa_round_rect(g_dib_pixels, g_dib_w, g_dib_h, (float)plate.left, (float)plate.top, (float)plate.right,
                               (float)plate.bottom, (float)corner_radius_px(dpi), back.r, back.g, back.b, 255);
        }
    }
    constexpr UINT CENTERED = DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX;
    draw_text_over(g_mem_dc, g_dib_pixels, g_dib_w, g_dib_h, sub_buf, sub_rc, CENTERED, text);
    SelectObject(g_mem_dc, title_font);
    draw_text_over(g_mem_dc, g_dib_pixels, g_dib_w, g_dib_h, num_buf, num_rc, CENTERED, text);
    SelectObject(g_mem_dc, prev);
    DeleteObject(title_font);
    DeleteObject(sub_font);
}

static BYTE overlay_alpha(void) {
    return (BYTE)(g_overlay_fade.value * 255.0 + 0.5);
}

static void set_layered_alpha(HWND hwnd, BYTE alpha) {
    BLENDFUNCTION blend = {
        .BlendOp = AC_SRC_OVER, .SourceConstantAlpha = alpha, .AlphaFormat = AC_SRC_ALPHA,
    };
    UpdateLayeredWindow(hwnd, nullptr, nullptr, nullptr, nullptr, nullptr, 0, &blend, ULW_ALPHA);
}

// Uploads the overlay bitmap, or only `dirty` (in bitmap coordinates)
static void present_overlay(RECT work, const RECT *dirty) {
    POINT dst = { work.left, work.top }, src = {};
    SIZE size = { g_dib_w, g_dib_h };
    BLENDFUNCTION blend = {
        .BlendOp = AC_SRC_OVER, .SourceConstantAlpha = overlay_alpha(), .AlphaFormat = AC_SRC_ALPHA,
    };
    UPDATELAYEREDWINDOWINFO info = {
        .cbSize = sizeof(info), .pptDst = &dst, .psize = &size, .hdcSrc = g_mem_dc, .pptSrc = &src,
        .pblend = &blend, .dwFlags = ULW_ALPHA, .prcDirty = dirty,
    };
    UpdateLayeredWindowIndirect(g_overlay_hwnd, &info);
}

static void apply_highlight(void) {
    if (g_highlight_hwnd == nullptr) {
        return;
    }
    double opacity = g_highlight_fade.value * g_overlay_fade.value;
    if (opacity <= 0.0) {
        if (g_highlight_shown) {
            ShowWindow(g_highlight_hwnd, SW_HIDE);
            g_highlight_shown = false;
        }
        return;
    }
    RECT rc = g_highlight_glide.value;
    SetLayeredWindowAttributes(g_highlight_hwnd, 0, (BYTE)(active_fill_color().a * opacity + 0.5), LWA_ALPHA);
    SetWindowPos(g_highlight_hwnd, g_overlay_hwnd, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    g_highlight_shown = true;
}

static void color_highlight(void) {
    static ConfigColor shown_fill = {}, shown_edge = {};
    ConfigColor fill = active_fill_color(), edge = active_border_color();
    if (g_highlight_brush != nullptr && memcmp(&fill, &shown_fill, sizeof(fill)) == 0 &&
        memcmp(&edge, &shown_edge, sizeof(edge)) == 0) {
        return;
    }
    if (g_highlight_brush != nullptr) {
        DeleteObject(g_highlight_brush);
    }
    g_highlight_brush = CreateSolidBrush(RGB(fill.r, fill.g, fill.b));
    shown_fill        = fill;
    shown_edge        = edge;
    InvalidateRect(g_highlight_hwnd, nullptr, TRUE);
    COLORREF rim = RGB(edge.r, edge.g, edge.b); // Windows 11 draws the border; Windows 10 ignores it
    DwmSetWindowAttribute(g_highlight_hwnd, 34 /* DWMWA_BORDER_COLOR */, &rim, sizeof(rim));
}

static void move_highlight(const MonitorZones *mon, int zone_idx, UINT dpi) {
    if (g_highlight_hwnd == nullptr) {
        return;
    }
    if (zone_idx < 0 || !prepare_internal_window(g_highlight_hwnd)) {
        fade_to(&g_highlight_fade, 0.0);
        apply_highlight();
        return;
    }

    RECT card = zone_card_rect(mon, (size_t)zone_idx, dpi);
    color_highlight();
    if (!g_highlight_shown) {
        // Windows 11 rounds the corners; Windows 10 ignores this
        DWORD corners = corner_radius_px(96) > 0 ? 2u : 1u; // DWMWCP_ROUND : DWMWCP_DONOTROUND
        DwmSetWindowAttribute(g_highlight_hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corners, sizeof(corners));

        // Grow out of the zone's center
        RECT small = card;
        InflateRect(&small, -(card.right - card.left) / 24, -(card.bottom - card.top) / 24);
        g_highlight_glide = glide_at(small);
        g_highlight_fade  = (Fade){};
    }
    glide_to(&g_highlight_glide, card, dpi);
    fade_to(&g_highlight_fade, 1.0);
    apply_highlight();
}

static void render_and_present(MonitorZones *mon, int hovered_zone_idx) {
    RECT work = mon->work_area;
    if (!ensure_dib_surface(work.right - work.left, work.bottom - work.top)) {
        return;
    }
    UINT dpi = monitor_dpi(mon->handle);
    memset(g_dib_pixels, 0, (size_t)g_dib_w * (size_t)g_dib_h * sizeof(uint32_t));
    for (size_t i = 0; i < mon->zone_count; i++) {
        draw_zone_card(mon, i, (int)i == hovered_zone_idx, dpi);
    }

    g_visible = true;
    fade_to(&g_overlay_fade, 1.0);
    present_overlay(work, nullptr);
    if (!g_on_screen) {
        ShowWindow(g_overlay_hwnd, SW_SHOWNOACTIVATE);
        g_on_screen = true;
    }
    SetWindowPos(g_overlay_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    move_highlight(mon, hovered_zone_idx, dpi);
}

// The cursor moved to another zone: repaint just the cards that change
static void update_hovered_card(MonitorZones *mon, int old_idx, int new_idx) {
    UINT dpi = monitor_dpi(mon->handle);
    int changed[2] = { old_idx, new_idx };
    for (size_t c = 0; c < 2; c++) {
        if (changed[c] < 0 || (size_t)changed[c] >= mon->zone_count) {
            continue;
        }
        RECT dirty = zone_card_rect(mon, (size_t)changed[c], dpi);
        for (size_t i = 0; i < mon->zone_count; i++) {
            RECT other = zone_card_rect(mon, i, dpi), common = {};
            if ((int)i != changed[c] && IntersectRect(&common, &dirty, &other)) {
                render_and_present(mon, new_idx); // Overlapping custom zones
                return;
            }
        }
        OffsetRect(&dirty, -mon->work_area.left, -mon->work_area.top);
        draw_zone_card(mon, (size_t)changed[c], changed[c] == new_idx, dpi);
        present_overlay(mon->work_area, &dirty);
    }
    move_highlight(mon, new_idx, dpi);
}
static COLORREF accent_rgb(void) {
    if (style_contrast_theme()) {
        return GetSysColor(COLOR_HIGHLIGHT);
    }
    // Windows 10/11 stores the live System Accent Color as ABGR DWORD here
    DWORD abgr = 0;
    DWORD size = sizeof(abgr);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor",
                     RRF_RT_REG_DWORD, nullptr, &abgr, &size) == ERROR_SUCCESS) {
        return abgr & 0x00FFFFFFu; // Same byte order as COLORREF
    }
    DWORD argb  = 0;
    BOOL opaque = FALSE;
    if (SUCCEEDED(DwmGetColorizationColor(&argb, &opaque))) {
        return RGB((argb >> 16) & 0xFFu, (argb >> 8) & 0xFFu, argb & 0xFFu);
    }
    return RGB(0, 120, 215);
}

static COLORREF resolve_selection_border_rgb(uint8_t *out_alpha) {
    const ConfigSelectionBorder *cfg = &config_get()->selection_border;
    bool contrast = style_contrast_theme();
    if (out_alpha != nullptr) {
        *out_alpha = contrast ? 255 : cfg->alpha;
    }
    return cfg->use_accent_color || contrast ? accent_rgb()
                                 : RGB(cfg->custom_color.r, cfg->custom_color.g, cfg->custom_color.b);
}

// Draws the border at `look.rc`, or only changes its opacity if nothing else is different
static void draw_border(BorderLook look, uint8_t alpha) {
    look.valid = true;
    bool same = g_border_drawn.valid && EqualRect(&look.rc, &g_border_drawn.rc) && look.rgb == g_border_drawn.rgb &&
                look.thick == g_border_drawn.thick && look.radius == g_border_drawn.radius;
    if (same) {
        if (alpha != g_border_cached_a) {
            for (size_t i = 0; i < BORDER_STRIPS; i++) {
                set_layered_alpha(g_border_hwnds[i], alpha);
            }
            g_border_cached_a = alpha;
        }
        return;
    }

    RECT rc    = look.rc;
    int height = rc.bottom - rc.top;
    int band   = look.radius > look.thick ? look.radius : look.thick;
    if (band > (height - 1) / 2) {
        band = (height - 1) / 2;
    }
    RECT strips[BORDER_STRIPS] = {
        { rc.left, rc.top, rc.right, rc.top + band },
        { rc.left, rc.bottom - band, rc.right, rc.bottom },
        { rc.left, rc.top + band, rc.left + look.thick, rc.bottom - band },
        { rc.right - look.thick, rc.top + band, rc.right, rc.bottom - band },
    };
    uint32_t color = make_premul_argb(255, GetRValue(look.rgb), GetGValue(look.rgb), GetBValue(look.rgb));

    HDC dc = CreateCompatibleDC(nullptr);
    for (size_t i = 0; dc != nullptr && i < BORDER_STRIPS; i++) {
        SIZE size = { strips[i].right - strips[i].left, strips[i].bottom - strips[i].top };
        BITMAPINFO bmi = { .bmiHeader = {
            .biSize = sizeof(BITMAPINFOHEADER), .biWidth = size.cx, .biHeight = -size.cy,
            .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB,
        } };
        void *bits  = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bmp == nullptr) {
            continue;
        }
        RECT card = rc;
        OffsetRect(&card, -strips[i].left, -strips[i].top);
        paint_card(bits, size.cx, size.cy, card, look.radius, look.thick, 0, color);

        HGDIOBJ old = SelectObject(dc, bmp);
        POINT dst   = { strips[i].left, strips[i].top }, src = {};
        BLENDFUNCTION blend = {
            .BlendOp = AC_SRC_OVER, .SourceConstantAlpha = alpha, .AlphaFormat = AC_SRC_ALPHA,
        };
        UpdateLayeredWindow(g_border_hwnds[i], nullptr, &dst, &size, dc, &src, 0, &blend, ULW_ALPHA);
        SelectObject(dc, old);
        DeleteObject(bmp);
    }
    DeleteDC(dc);
    g_border_drawn    = look;
    g_border_cached_a = alpha;
}

// Windows refuses to stack below some shell windows; go to the top then, not nowhere
static void stack_below(HWND hwnd, HWND insert_after) {
    if (!SetWindowPos(hwnd, insert_after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) {
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

static void restack_border(HWND insert_after) {
    for (size_t i = 0; i < BORDER_STRIPS; i++) {
        stack_below(g_border_hwnds[i], insert_after);
    }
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
    for (size_t i = 0; i < BORDER_STRIPS; i++) {
        if (hwnd == g_border_hwnds[i]) {
            return true;
        }
    }
    return hwnd == g_overlay_hwnd || hwnd == g_badge_hwnd || hwnd == g_highlight_hwnd;
}

// Returns the window the border goes directly below: the lowest visible one above the focused
// window `fg`. Usually that is the bottom of the topmost band. When the focused window is not
// on top (focus_follows_mouse does not raise it), floating and excluded windows covering it also
// cover the border. With no managed window focused, use the bottom of the topmost band.
static HWND find_insert_after(HWND fg) {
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

static HWND find_border_insert_after(void) {
    return find_insert_after(get_foreground_root());
}

// The stack indicator belongs to a zone, so it stays right above that zone's active window
static HWND find_badge_insert_after(const ZoneStack *z) {
    return find_insert_after(z->count > 0 ? z->windows[z->active_idx] : nullptr);
}

static void restack_badge(void) {
    const MonitorZones *mon = zones_get_monitor(g_badge_look.hmon);
    if (g_badge_visible && g_badge_hwnd != nullptr && mon != nullptr && g_badge_look.zone_idx < mon->zone_count) {
        stack_below(g_badge_hwnd, find_badge_insert_after(&mon->zones[g_badge_look.zone_idx]));
    }
}

// stack_indicator.autohide = false
static void update_permanent_badge(void) {
    const ConfigStackIndicator *cfg = &config_get()->stack_indicator;
    if (cfg->enabled && !cfg->autohide) {
        if (focused_window_overrides_zone()) {
            overlay_hide_stack_badges();
        } else {
            overlay_show_stack_indicator_for_selected();
        }
    } else if (g_badge_visible && !g_badge_reveal.active && !g_badge_hovered) {
        overlay_hide_stack_badges(); // It was permanent until the configuration changed
    }
}

static void sync_border_with_foreground(void);

static void set_sync_interval(void) {
    UINT ms = g_settle_ticks > 0 ? FG_SYNC_SETTLE_MS : g_desktops_watched ? FG_SYNC_INTERVAL_MS : FG_SYNC_FALLBACK_MS;
    SetTimer(g_overlay_hwnd, TIMER_FG_SYNC, ms, nullptr);
}

static void watch_desktops(void) {
    g_desktops_watched = desktops_watch(g_overlay_hwnd, WM_DESKTOP_SWITCHED);
    g_watch_retry      = 0;
}

static void on_sync_tick(void) {
    if (g_settle_ticks > 0 && --g_settle_ticks == 0) {
        set_sync_interval();
    }
    if (!g_desktops_watched && ++g_watch_retry >= WATCH_RETRY_TICKS) {
        watch_desktops();
        set_sync_interval();
    }
    sync_border_with_foreground();
}

static void follow_foreground(void) {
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
        if (g_border_visible) {
            restack_border(insert_after);
        }
        update_permanent_badge();
        restack_badge();
        return;
    }

    g_last_observed_fg = fg;

    if (fg != nullptr && zones_find_window(fg, nullptr, nullptr, nullptr)) {
        zones_on_window_foreground(fg);
    }
    overlay_on_focus_changed(fg);
}

static void sync_border_with_foreground(void) {
    ipc_notify_change();
    hooks_begin_work();
    follow_foreground();
    hooks_end_work(); // An app that maximized itself gets its title bar back
}

void overlay_request_sync(void) {
    if (!g_sync_pending && g_overlay_hwnd != nullptr) {
        g_sync_pending = SetTimer(g_overlay_hwnd, TIMER_SYNC_SOON, SYNC_SOON_MS, nullptr) != 0;
    }
}

static LRESULT CALLBACK border_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_DWMCOLORIZATIONCOLORCHANGED:
        case WM_SYSCOLORCHANGE: // A contrast theme was turned on, off or changed
        case WM_THEMECHANGED:
            if (hwnd == g_border_hwnds[0]) { // All four get it
                PostMessageW(hwnd, WM_REFRESH_BORDER, 0, 0);
            }
            return 0;

        case WM_REFRESH_BORDER: {
            // Everything else uses these colors too
            BadgeLook badge = g_badge_look;
            g_badge_look    = (BadgeLook){};
            if (g_badge_visible) {
                overlay_show_stack_indicator(badge.hmon, badge.zone_idx);
            }
            MonitorZones *mon = g_visible ? zones_get_monitor(g_cached_hmon) : nullptr;
            if (mon != nullptr) {
                render_and_present(mon, g_cached_hover);
            }
            overlay_update_selection_border();
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static LRESULT CALLBACK highlight_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_ERASEBKGND: {
            RECT client = {};
            GetClientRect(hwnd, &client);
            if (g_highlight_brush != nullptr) {
                FillRect((HDC)wparam, &client, g_highlight_brush);
            }
            return 1;
        }

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// One frame of everything this file and the pickers animate; returns true while there is more to come
static bool overlay_step(void) {
    bool more = panel_step();
    more |= settings_step();
    if (g_border_visible && glide_step(&g_border_glide)) {
        BorderLook look = g_border_drawn;
        look.rc         = g_border_glide.value;
        draw_border(look, g_border_cached_a);
        more = true;
    }
    if (g_on_screen) {
        BYTE before = overlay_alpha();
        more |= fade_step(&g_overlay_fade);
        more |= fade_step(&g_highlight_fade);
        more |= glide_step(&g_highlight_glide);
        if (overlay_alpha() != before) {
            set_layered_alpha(g_overlay_hwnd, overlay_alpha());
        }
        apply_highlight();
        if (!g_visible && g_overlay_fade.value <= 0.0) {
            ShowWindow(g_overlay_hwnd, SW_HIDE);
            g_on_screen = false;
        }
    }
    return more;
}

static LRESULT CALLBACK overlay_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_ERASEBKGND:
            return 1;

        case WM_DESKTOP_SWITCHED: // Explorer may still be moving windows and focus around
            g_settle_ticks = SETTLE_TICKS;
            set_sync_interval();
            sync_border_with_foreground();
            return 0;

        case WM_TIMER:
            if (wparam == TIMER_FG_SYNC) {
                on_sync_tick();
                return 0;
            }
            if (wparam == TIMER_SYNC_SOON) {
                KillTimer(hwnd, TIMER_SYNC_SOON);
                g_sync_pending = false;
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
                    uint8_t alpha = 255;
                    resolve_selection_border_rgb(&alpha);
                    draw_border(g_border_drawn, border_effective_alpha(alpha));
                }
                return 0;
            }
            if (reveal_on_timer(&g_badge_reveal, wparam)) {
                if (!g_badge_reveal.active) {
                    overlay_hide_stack_badges();
                } else {
                    if (g_badge_visible && g_badge_hwnd != nullptr) {
                        set_layered_alpha(g_badge_hwnd, (BYTE)g_badge_reveal.alpha);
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

// Restarts the time until the stack indicator fades, or keeps it when it should stay
static void hold_badge(void) {
    if (g_badge_hwnd != nullptr) {
        set_layered_alpha(g_badge_hwnd, 255);
    }
    if (config_get()->stack_indicator.autohide && !g_badge_hovered) {
        reveal_start(&g_badge_reveal);
    } else {
        reveal_stop(&g_badge_reveal);
    }
}

static HWND badge_tab_at(int x) {
    if (g_badge_look.tab_step <= 0 || x < 0) {
        return nullptr;
    }
    size_t i = (size_t)(x / g_badge_look.tab_step);
    return i < g_badge_look.count ? g_badge_look.windows[i] : nullptr;
}

// Tabs take clicks; the pill lets them through to the window below
static LRESULT CALLBACK badge_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_NCHITTEST:
            return g_badge_look.tab_step > 0 ? HTCLIENT : HTTRANSPARENT;

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_ERASEBKGND:
            return 1;

        case WM_MOUSEMOVE:
            if (!g_badge_hovered) {
                TRACKMOUSEEVENT track = { .cbSize = sizeof(track), .dwFlags = TME_LEAVE, .hwndTrack = hwnd };
                g_badge_hovered = TrackMouseEvent(&track) != 0;
                hold_badge(); // Do not fade away under the cursor
            }
            return 0;

        case WM_MOUSELEAVE:
            g_badge_hovered = false;
            if (g_badge_visible) {
                hold_badge();
            }
            return 0;

        case WM_LBUTTONUP: {
            HWND     target   = badge_tab_at((short)LOWORD(lparam));
            HMONITOR hmon     = nullptr;
            size_t   zone_idx = 0;
            hooks_begin_work();
            if (hooks_sync_virtual_desktop() && target != nullptr && zones_activate_window(target) &&
                zones_find_window(target, &hmon, &zone_idx, nullptr)) {
                overlay_reveal_selection_border();
                overlay_show_stack_indicator(hmon, zone_idx);
            }
            hooks_end_work();
            return 0;
        }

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

    motion_init(); // Without it everything still works, just not animated
    motion_set_ui_step(overlay_step);

    WNDCLASSEXW hwc = {
        .cbSize        = sizeof(WNDCLASSEXW),
        .style         = CS_HREDRAW | CS_VREDRAW,
        .lpfnWndProc   = highlight_wnd_proc,
        .hInstance     = g_overlay_hinst,
        .hCursor       = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW),
        .lpszClassName = HIGHLIGHT_CLASS_NAME,
    };
    if (RegisterClassExW(&hwc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
        g_highlight_hwnd = CreateWindowExW(
            ex_style, HIGHLIGHT_CLASS_NAME, L"WMStack Zone Highlight", WS_POPUP,
            0, 0, 1, 1, nullptr, nullptr, g_overlay_hinst, nullptr
        );
        if (g_highlight_hwnd != nullptr) {
            zones_add_internal_window(g_highlight_hwnd);
        }
    }

    // Topmost border windows guarantee instant visibility over the focused managed window;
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
        for (size_t i = 0; i < BORDER_STRIPS; i++) {
            g_border_hwnds[i] = CreateWindowExW(
                border_ex_style,
                BORDER_CLASS_NAME,
                L"WMStack Selection Border",
                WS_POPUP,
                0, 0, 1, 1,
                nullptr, nullptr, g_overlay_hinst, nullptr
            );
            if (g_border_hwnds[i] == nullptr) {
                break; // The border needs all four; see overlay_update_selection_border()
            }
            zones_add_internal_window(g_border_hwnds[i]);
        }
    }

    WNDCLASSEXW badge_wc = {
        .cbSize        = sizeof(WNDCLASSEXW),
        .style         = CS_HREDRAW | CS_VREDRAW,
        .lpfnWndProc   = badge_wnd_proc,
        .hInstance     = g_overlay_hinst,
        .hCursor       = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW),
        .lpszClassName = BADGE_CLASS_NAME,
    };
    RegisterClassExW(&badge_wc);

    // Desktop reconciliation must keep running even when the optional border is unavailable.
    watch_desktops();
    set_sync_interval();
    return true;
}

void overlay_shutdown(void) {
    desktops_unwatch();
    g_desktops_watched = false;
    motion_shutdown(); // First: from here on, hiding is immediate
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

    if (g_highlight_hwnd != nullptr) {
        zones_remove_internal_window(g_highlight_hwnd);
        DestroyWindow(g_highlight_hwnd);
        g_highlight_hwnd = nullptr;
    }
    if (g_highlight_brush != nullptr) {
        DeleteObject(g_highlight_brush);
        g_highlight_brush = nullptr;
    }

    for (size_t i = 0; i < BORDER_STRIPS; i++) {
        if (g_border_hwnds[i] != nullptr) {
            zones_remove_internal_window(g_border_hwnds[i]);
            DestroyWindow(g_border_hwnds[i]);
            g_border_hwnds[i] = nullptr;
        }
    }
    if (g_overlay_hwnd != nullptr) {
        KillTimer(g_overlay_hwnd, TIMER_FG_SYNC);
        KillTimer(g_overlay_hwnd, TIMER_SYNC_SOON);
        g_sync_pending = false;
        zones_remove_internal_window(g_overlay_hwnd);
        DestroyWindow(g_overlay_hwnd);
        g_overlay_hwnd = nullptr;
    }

    if (g_overlay_hinst != nullptr) {
        UnregisterClassW(BADGE_CLASS_NAME, g_overlay_hinst);
        UnregisterClassW(HIGHLIGHT_CLASS_NAME, g_overlay_hinst);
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

// Dynamic layouts change their zones without becoming another layout
static bool zones_are_cached(const MonitorZones *mon) {
    bool same = g_cached_count == mon->zone_count;
    for (size_t i = 0; same && i < mon->zone_count; i++) {
        const Zone *a = &g_cached_zones[i], *b = &mon->zones[i].rect;
        same = a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h;
    }
    return same;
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

    bool same_zones = zones_are_cached(mon);
    if (g_visible && same_zones &&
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

    // Anything but a plain change of the hovered zone needs a full repaint
    int  old_hover  = g_cached_hover;
    bool hover_only = g_visible && same_zones && g_dib_pixels != nullptr && old_hover >= -1 &&
                      g_cached_hmon == hmon && g_cached_layout == mon->layout &&
                      EqualRect(&g_cached_work, &mon->work_area);

    g_cached_hmon   = hmon;
    g_cached_layout = mon->layout;
    g_cached_hover  = hovered_zone_idx;
    g_cached_work   = mon->work_area;
    g_cached_count  = mon->zone_count;
    for (size_t i = 0; i < mon->zone_count; i++) {
        g_cached_zones[i] = mon->zones[i].rect;
    }

    if (hover_only) {
        update_hovered_card(mon, old_hover, hovered_zone_idx);
    } else {
        render_and_present(mon, hovered_zone_idx);
    }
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
    if (g_border_visible) {
        for (size_t i = 0; i < BORDER_STRIPS; i++) {
            ShowWindow(g_border_hwnds[i], SW_HIDE);
        }
        g_border_visible = false;
    }
    g_border_drawn.valid = false;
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

void overlay_show_workspace(HMONITOR hmon) {
    overlay_hide_stack_badges(); // Of the workspace before
    overlay_update_selection_border();
    if (zones_shows_empty_workspace(hmon)) {
        overlay_flash_layout(hmon);
    } else if (g_flashing) {
        overlay_hide();
    }
}

void overlay_on_focus_changed(HWND focused) {
    if (focused == nullptr || focused == g_last_focused) {
        overlay_update_selection_border();
        return;
    }
    g_last_focused = focused;
    overlay_reveal_selection_border();
}

void overlay_track_selection_border(void) {
    g_border_in_place = true;
    overlay_update_selection_border();
    g_border_in_place = false;
}

void overlay_update_selection_border(void) {
    ipc_notify_change();
    if (!hooks_sync_virtual_desktop()) {
        overlay_hide_selection_border();
        overlay_hide_stack_badges();
        return;
    }
    update_permanent_badge();
    if (g_border_hwnds[BORDER_STRIPS - 1] == nullptr) {
        return;
    }

    const WMStackConfig *cfg = config_get();
    if (!cfg->selection_border.enabled) {
        hide_border_window();
        return;
    }

    RECT rc       = {};
    HMONITOR hmon = nullptr;
    g_border_overridden = focused_window_overrides_zone();
    if (g_border_overridden || !foreground_allows_border(get_foreground_root()) ||
        !zones_get_selected_zone(&hmon, nullptr, &rc)) {
        hide_border_window();
        return;
    }

    // With autohide, a refresh only keeps a running reveal up to date; it never starts one
    if (cfg->selection_border.autohide && !g_border_reveal.active) {
        hide_border_window();
        return;
    }

    for (size_t i = 0; i < BORDER_STRIPS; i++) {
        if (!prepare_internal_window(g_border_hwnds[i])) {
            hide_border_window();
            return;
        }
    }
    if (rc.right <= rc.left || rc.bottom <= rc.top) {
        hide_border_window();
        return;
    }

    UINT dpi      = monitor_dpi(hmon);
    uint8_t alpha = 255;
    BorderLook look = {
        .rgb    = resolve_selection_border_rgb(&alpha),
        .thick  = MulDiv(cfg->selection_border.thickness_px, (int)dpi, 96),
        .radius = corner_radius_px(dpi),
    };
    if (look.thick < 1) {
        look.thick = 1;
    }

    // Glide between zones of a monitor; appear in place otherwise
    if (g_border_visible && g_border_hmon == hmon && !g_border_in_place) {
        glide_to(&g_border_glide, rc, dpi);
    } else {
        g_border_glide = glide_at(rc);
    }
    g_border_hmon = hmon;
    look.rc       = g_border_glide.value;
    draw_border(look, border_effective_alpha(alpha));
    restack_border(find_border_insert_after());

    if (!g_border_visible) {
        for (size_t i = 0; i < BORDER_STRIPS; i++) {
            ShowWindow(g_border_hwnds[i], SW_SHOWNOACTIVATE);
        }
        g_border_visible = true;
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

COLORREF overlay_accent_color(void) {
    return accent_rgb();
}

HICON overlay_window_icon(HWND hwnd) {
    return get_window_small_icon(hwnd);
}

static uint32_t hash_titles(const ZoneStack *z) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < z->count; i++) {
        wchar_t title[64] = {};
        GetWindowTextW(z->windows[i], title, 64);
        for (const wchar_t *p = title; *p != L'\0'; p++) {
            hash = (hash ^ *p) * 16777619u;
        }
        hash = (hash ^ 0xFFFFu) * 16777619u;
    }
    return hash;
}

void overlay_hide_stack_badges(void) {
    reveal_stop(&g_badge_reveal);
    g_badge_look    = (BadgeLook){};
    g_badge_hovered = false;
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

    // A permanent indicator is refreshed often; repaint it only when it looks different
    BadgeLook look = { .hmon = hmon, .zone_idx = zone_idx, .count = z->count, .active_idx = z->active_idx,
                       .rc = zr, .titles = hash_titles(z), .tab_step = g_badge_look.tab_step };
    memcpy(look.windows, z->windows, z->count * sizeof(HWND));
    if (g_badge_visible && look.hmon == g_badge_look.hmon && look.zone_idx == g_badge_look.zone_idx &&
        look.count == g_badge_look.count && look.active_idx == g_badge_look.active_idx &&
        look.titles == g_badge_look.titles && EqualRect(&look.rc, &g_badge_look.rc) &&
        memcmp(look.windows, g_badge_look.windows, sizeof(look.windows)) == 0) {
        restack_badge();
        hold_badge();
        return;
    }
    look.tab_step = 0;

    bool     tabs  = cfg->stack_indicator.style == STACK_STYLE_TABS;
    LONG_PTR style = GetWindowLongPtrW(badge_hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(badge_hwnd, GWL_EXSTYLE, tabs ? style & ~(LONG_PTR)WS_EX_TRANSPARENT : style | WS_EX_TRANSPARENT);

    // Move onto the target monitor first so GetDpiForWindow returns its real DPI
    HWND insert_after = find_badge_insert_after(z);
    if (!SetWindowPos(badge_hwnd, insert_after, zr.left, zr.top, 1, 1, SWP_NOACTIVATE | SWP_NOREDRAW)) {
        insert_after = HWND_TOPMOST; // See stack_below()
        SetWindowPos(badge_hwnd, insert_after, zr.left, zr.top, 1, 1, SWP_NOACTIVATE | SWP_NOREDRAW);
    }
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
                    CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                    L"Segoe UI"
                );
                HGDIOBJ prev_font = (font != nullptr) ? SelectObject(mem_dc, font) : nullptr;

                bool        contrast   = style_contrast_theme();
                ConfigColor tab_fill   = contrast ? system_color(COLOR_WINDOW) : (ConfigColor){ 20, 26, 36, 215 };
                ConfigColor tab_edge   = inactive_border_color();
                ConfigColor front_fill = active_fill_color();
                ConfigColor front_edge = active_border_color();
                tab_edge.a   = contrast ? 255 : 220;
                front_fill.a = contrast ? 255 : 230;
                front_edge.a = 255;
                COLORREF tab_text   = readable_text(&tab_fill, COLOR_WINDOWTEXT);
                COLORREF front_text = readable_text(&front_fill, COLOR_HIGHLIGHTTEXT);

                int gap       = MulDiv(3, (int)dpi, 96);
                int total_gap = gap * (int)(z->count - 1);
                int tab_w     = (strip_w - total_gap) / (int)z->count;
                if (tab_w < MulDiv(24, (int)dpi, 96)) {
                    tab_w = MulDiv(24, (int)dpi, 96);
                }

                look.tab_step = tab_w + gap;

                int icon_sz = MulDiv(16, (int)dpi, 96);
                int pad_x   = MulDiv(6, (int)dpi, 96);

                for (size_t w_idx = 0; w_idx < z->count; w_idx++) {
                    int tx = (int)w_idx * (tab_w + gap);
                    if (tx + tab_w > strip_w) {
                        break;
                    }
                    RECT tab_rc     = { tx, 0, tx + tab_w, pill_h };
                    bool active_tab = (w_idx == z->active_idx);
                    uint32_t fill   = premul(active_tab ? front_fill : tab_fill);
                    uint32_t border = premul(active_tab ? front_edge : tab_edge);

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
                        draw_text_over(mem_dc, pixels, win_w, win_h, title, text_rc,
                                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                                       active_tab ? front_text : tab_text);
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
            bool        contrast = style_contrast_theme();
            ConfigColor body = contrast ? system_color(COLOR_WINDOW) : (ConfigColor){ 24, 27, 33, 228 };
            ConfigColor rim  = contrast ? system_color(COLOR_WINDOWTEXT) : (ConfigColor){ 118, 126, 140, 115 };
            ConfigColor rest = contrast ? rim : (ConfigColor){ 206, 211, 220, 204 };
            draw_aa_round_rect(pixels, win_w, win_h, px0, py0, px1, py1, pr, body.r, body.g, body.b, body.a);
            draw_aa_round_rect_border(pixels, win_w, win_h, px0, py0, px1, py1, pr, border_thk, rim.r, rim.g, rim.b, rim.a);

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
                    draw_aa_round_rect(pixels, win_w, win_h, bx0, cur_y, bx1, cur_y + seg_h, br, rest.r, rest.g, rest.b, rest.a);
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
        g_badge_look = look;
        hold_badge();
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
    g_last_observed_fg  = nullptr;
    g_badge_look        = (BadgeLook){};
}

void overlay_hide(void) {
    if (g_overlay_hwnd == nullptr) {
        return;
    }

    if (g_flashing) {
        KillTimer(g_overlay_hwnd, TIMER_LAYOUT_FLASH);
        g_flashing = false;
    }

    g_visible = false;
    if (g_on_screen) {
        fade_to(&g_overlay_fade, 0.0);
        if (g_overlay_fade.value <= 0.0) { // Not animated; otherwise overlay_step() finishes
            ShowWindow(g_overlay_hwnd, SW_HIDE);
            g_on_screen = false;
            apply_highlight();
        }
    }

    // Release full-screen drag overlay DIB memory; fading only changes the opacity
    free_dib_surface();

    g_cached_hmon  = nullptr;
    g_cached_hover = -2;
}
