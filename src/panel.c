#include "panel.h"
#include "hooks.h"
#include "motion.h"
#include "overlay.h"
#include "style.h"

#include <dwmapi.h>
#include <shellscalingapi.h>
#include <stdint.h>
#include <stdio.h>

static const wchar_t *PANEL_CLASS_NAME = L"WMStackPanelClass";
constexpr ULONGLONG   REOPEN_GUARD_MS  = 300;
constexpr double      FADE_MS          = 120.0;

typedef enum { PANEL_STACK, PANEL_LAYOUTS } PanelKind;

typedef struct {
    COLORREF back;
    COLORREF text;
    COLORREF dim;
    COLORREF hover;
    COLORREF shape;
    bool     contrast;
} Theme;

static struct {
    HWND      hwnd;
    PanelKind kind;
    HMONITOR  hmon;
    size_t    zone_idx;
    HWND      windows[MAX_STACK];
    HICON     icons[MAX_STACK]; // Belong to the windows
    size_t    count;
    size_t    current; // Active window or layout
    size_t    selected;
    size_t    first;   // First visible row
    size_t    rows;    // Visible rows
    size_t    cols;
    int       cell_w;
    int       cell_h;
    int       pad;
    UINT      dpi;
    HWND      previous; // Had the focus before
    POINT     cursor;   // Where the mouse was when the panel opened, or last moved
    bool      fading;
    double    fade_start;
} g_panel = {};
static ULONGLONG g_closed_tick = 0;

static int px(int dip) {
    return MulDiv(dip, (int)g_panel.dpi, 96);
}

bool panel_system_uses_dark(void) {
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light == 0;
}

static Theme current_theme(void) {
    if (style_contrast_theme()) {
        COLORREF text = GetSysColor(COLOR_WINDOWTEXT);
        return (Theme){ GetSysColor(COLOR_WINDOW), text, text, GetSysColor(COLOR_HIGHLIGHT), text, true };
    }
    return panel_system_uses_dark()
        ? (Theme){ RGB(32, 34, 40), RGB(240, 242, 246), RGB(150, 156, 168), RGB(52, 56, 66), RGB(92, 98, 112), false }
        : (Theme){ RGB(249, 249, 251), RGB(24, 26, 30), RGB(110, 116, 126), RGB(228, 231, 237), RGB(170, 176, 188), false };
}

static void fill_round(HDC dc, RECT rc, int radius, COLORREF color) {
    HBRUSH  brush     = CreateSolidBrush(color);
    HGDIOBJ old_brush = SelectObject(dc, brush);
    HGDIOBJ old_pen   = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, rc.left, rc.top, rc.right + 1, rc.bottom + 1, radius, radius);
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(brush);
}

static void frame_rect(HDC dc, RECT rc, int thick, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    for (int i = 0; i < thick; i++) {
        FrameRect(dc, &rc, brush);
        InflateRect(&rc, -1, -1);
    }
    DeleteObject(brush);
}

static RECT zone_in(RECT area, Zone zone, int gap) {
    double w = area.right - area.left, h = area.bottom - area.top;
    return (RECT){
        area.left + (LONG)(zone.x * w + 0.5) + gap, area.top + (LONG)(zone.y * h + 0.5) + gap,
        area.left + (LONG)((zone.x + zone.w) * w + 0.5) - gap, area.top + (LONG)((zone.y + zone.h) * h + 0.5) - gap,
    };
}

HBITMAP panel_create_layout_bitmap(LayoutId layout, int width, int height, bool dark) {
    BITMAPINFO bmi = { .bmiHeader = {
        .biSize = sizeof(BITMAPINFOHEADER), .biWidth = width, .biHeight = -height,
        .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB,
    } };
    void   *bits = nullptr;
    HBITMAP bmp  = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp == nullptr) {
        return nullptr;
    }
    uint32_t *pixels = bits; // Starts out transparent
    uint32_t  color  = dark ? 0xFFB4BAC8u : 0xFF5C6472u;
    if (style_contrast_theme()) {
        COLORREF rgb = GetSysColor(COLOR_MENUTEXT);
        color = 0xFF000000u | (uint32_t)GetRValue(rgb) << 16 | (uint32_t)GetGValue(rgb) << 8 | GetBValue(rgb);
    }
    Zone      zones[MAX_ZONES_PER_LAYOUT] = {};
    size_t    count  = zones_get_layout_zones(layout, zones);
    for (size_t i = 0; i < count; i++) {
        RECT rc = zone_in((RECT){ 0, 0, width, height }, zones[i], 1);
        for (LONG y = rc.top; y < rc.bottom && y < height; y++) {
            for (LONG x = rc.left; x < rc.right && x < width; x++) {
                pixels[y * width + x] = color;
            }
        }
    }
    return bmp;
}

static RECT cell_rect(size_t index) {
    int col = (int)(index % g_panel.cols);
    int row = (int)(index / g_panel.cols) - (int)g_panel.first;
    int x   = g_panel.pad + col * g_panel.cell_w;
    int y   = g_panel.pad + row * g_panel.cell_h;
    return (RECT){ x, y, x + g_panel.cell_w, y + g_panel.cell_h };
}

static bool cell_visible(size_t index) {
    size_t row = index / g_panel.cols;
    return row >= g_panel.first && row < g_panel.first + g_panel.rows;
}

static bool cell_at(POINT pt, size_t *out) {
    for (size_t i = 0; i < g_panel.count; i++) {
        RECT rc = cell_rect(i);
        if (cell_visible(i) && PtInRect(&rc, pt)) {
            *out = i;
            return true;
        }
    }
    return false;
}

static void draw_stack_row(HDC dc, size_t i, RECT rc, const Theme *theme) {
    // Contrast themes have a text color of their own for the selection
    bool     on_highlight = theme->contrast && i == g_panel.selected;
    COLORREF highlighted  = GetSysColor(COLOR_HIGHLIGHTTEXT);
    if (i == g_panel.current) {
        int  inset = px(10);
        RECT mark  = { rc.left + px(3), rc.top + inset, rc.left + px(6), rc.bottom - inset };
        fill_round(dc, mark, px(3), on_highlight ? highlighted : overlay_accent_color());
    }
    int icon = px(20);
    int x    = rc.left + px(14);
    if (g_panel.icons[i] != nullptr) {
        DrawIconEx(dc, x, (rc.top + rc.bottom - icon) / 2, g_panel.icons[i], icon, icon, 0, nullptr, DI_NORMAL);
    }
    RECT text = { x + icon + px(10), rc.top, rc.right - px(30), rc.bottom };
    wchar_t title[256] = {};
    if (GetWindowTextW(g_panel.windows[i], title, 256) <= 0) {
        wcscpy(title, L"(untitled)");
    }
    SetTextColor(dc, on_highlight ? highlighted : theme->text);
    DrawTextW(dc, title, -1, &text, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (i < 9) {
        wchar_t digit[2] = { (wchar_t)(L'1' + i), L'\0' };
        RECT    right    = { rc.right - px(28), rc.top, rc.right - px(12), rc.bottom };
        SetTextColor(dc, on_highlight ? highlighted : theme->dim);
        DrawTextW(dc, digit, -1, &right, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }
}

static void draw_layout_cell(HDC dc, size_t i, RECT rc, const Theme *theme) {
    Zone   zones[MAX_ZONES_PER_LAYOUT] = {};
    size_t count = zones_get_layout_zones((LayoutId)i, zones);
    RECT   area  = { rc.left + px(10), rc.top + px(10), rc.right - px(10), rc.bottom - px(30) };
    for (size_t z = 0; z < count; z++) {
        fill_round(dc, zone_in(area, zones[z], px(2)), px(5),
                   i == g_panel.current ? overlay_accent_color() : theme->shape);
    }
    RECT text = { rc.left + px(6), rc.bottom - px(28), rc.right - px(6), rc.bottom - px(4) };
    SetTextColor(dc, theme->text);
    DrawTextW(dc, zones_layout_name((LayoutId)i), -1, &text,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

static void paint(HWND hwnd) {
    PAINTSTRUCT ps = {};
    HDC  screen = BeginPaint(hwnd, &ps);
    RECT client = {};
    GetClientRect(hwnd, &client);
    HDC     dc  = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, client.right, client.bottom);
    if (dc != nullptr && bmp != nullptr) {
        Theme   theme    = current_theme();
        HGDIOBJ old_bmp  = SelectObject(dc, bmp);
        HBRUSH  back     = CreateSolidBrush(theme.back);
        FillRect(dc, &client, back);
        DeleteObject(back);
        HFONT   font     = CreateFontW(-px(g_panel.kind == PANEL_STACK ? 14 : 12), 0, 0, 0, FW_NORMAL, FALSE, FALSE,
                                       FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HGDIOBJ old_font = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        for (size_t i = 0; i < g_panel.count; i++) {
            if (!cell_visible(i)) {
                continue;
            }
            RECT rc = cell_rect(i);
            if (i == g_panel.selected) {
                RECT mark = rc;
                InflateRect(&mark, 0, -px(1));
                if (theme.contrast && g_panel.kind == PANEL_LAYOUTS) {
                    frame_rect(dc, mark, px(2), theme.hover); // The current layout is filled with this color
                } else {
                    fill_round(dc, mark, px(8), theme.hover);
                }
            }
            if (g_panel.kind == PANEL_STACK) {
                draw_stack_row(dc, i, rc, &theme);
            } else {
                draw_layout_cell(dc, i, rc, &theme);
            }
        }
        if (theme.contrast) {
            frame_rect(dc, client, px(1), theme.text); // Windows behind it may have the same color
        }
        BitBlt(screen, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, old_font);
        DeleteObject(font);
        SelectObject(dc, old_bmp);
    }
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

static void select_item(size_t index) {
    if (index >= g_panel.count) {
        return;
    }
    g_panel.selected = index;
    size_t row = index / g_panel.cols;
    if (row < g_panel.first) {
        g_panel.first = row;
    } else if (row >= g_panel.first + g_panel.rows) {
        g_panel.first = row - g_panel.rows + 1;
    }
    InvalidateRect(g_panel.hwnd, nullptr, FALSE);
}

// Wraps around at both ends
static void move_selection(int dx, int dy) {
    ptrdiff_t count = (ptrdiff_t)g_panel.count, cols = (ptrdiff_t)g_panel.cols;
    ptrdiff_t next  = (ptrdiff_t)g_panel.selected + dx + dy * cols;
    if (dy != 0 && cols > 1 && (next < 0 || next >= count)) {
        return; // No cell above or below in this column
    }
    select_item((size_t)((next + count) % count));
}

static void destroy_panel(bool restore_focus) {
    HWND hwnd = g_panel.hwnd;
    if (hwnd == nullptr) {
        return;
    }
    g_panel.hwnd  = nullptr;
    g_closed_tick = GetTickCount64();
    if (restore_focus && GetForegroundWindow() == hwnd && IsWindow(g_panel.previous)) {
        SetForegroundWindow(g_panel.previous);
    }
    zones_remove_internal_window(hwnd);
    DestroyWindow(hwnd);
    overlay_request_sync();
}

static void choose(size_t index) {
    if (index >= g_panel.count) {
        return;
    }
    HMONITOR hmon     = g_panel.hmon;
    size_t   zone_idx = 0;
    if (g_panel.kind == PANEL_LAYOUTS) {
        destroy_panel(true);
        hooks_begin_work();
        if (hooks_sync_virtual_desktop()) {
            zones_set_layout(hmon, (LayoutId)index);
            overlay_reveal_selection_border();
            overlay_flash_layout(hmon);
        }
        hooks_end_work();
        return;
    }
    // Activate first: only the process with the focus may pass it on
    HWND target    = g_panel.windows[index];
    hooks_begin_work();
    bool activated = hooks_sync_virtual_desktop() && zones_activate_window(target);
    destroy_panel(!activated);
    if (activated && zones_find_window(target, &hmon, &zone_idx, nullptr)) {
        overlay_reveal_selection_border();
        overlay_show_stack_indicator(hmon, zone_idx);
    }
    hooks_end_work();
}

// Windows 11 draws the edge over the picture, Windows 10 leaves it to paint()
static void color_edge(HWND hwnd) {
    COLORREF edge = style_contrast_theme() ? GetSysColor(COLOR_WINDOWTEXT) : 0xFFFFFFFF; // DWMWA_COLOR_DEFAULT
    DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &edge, sizeof(edge));
}

static LRESULT CALLBACK panel_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (hwnd != g_panel.hwnd) {
        return DefWindowProcW(hwnd, msg, wparam, lparam); // Being created or destroyed
    }
    POINT  pt    = { (short)LOWORD(lparam), (short)HIWORD(lparam) };
    size_t index = 0;
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            paint(hwnd);
            return 0;

        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE) {
                g_closed_tick = GetTickCount64();
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            }
            return 0;

        case WM_CLOSE:
            destroy_panel(false);
            return 0;

        case WM_DISPLAYCHANGE:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;

        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED:
        case WM_SETTINGCHANGE:
            color_edge(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;

        case WM_MOUSEMOVE: {
            // Also sent when the panel opens below a mouse at rest, which is not a choice
            POINT now = {};
            GetCursorPos(&now);
            if (now.x == g_panel.cursor.x && now.y == g_panel.cursor.y) {
                return 0;
            }
            g_panel.cursor = now;
            if (cell_at(pt, &index) && index != g_panel.selected) {
                select_item(index);
            }
            return 0;
        }

        case WM_LBUTTONUP:
            if (cell_at(pt, &index)) {
                choose(index);
            }
            return 0;

        case WM_MOUSEWHEEL: {
            size_t total = (g_panel.count + g_panel.cols - 1) / g_panel.cols;
            if (GET_WHEEL_DELTA_WPARAM(wparam) > 0 && g_panel.first > 0) {
                g_panel.first--;
            } else if (GET_WHEEL_DELTA_WPARAM(wparam) < 0 && g_panel.first + g_panel.rows < total) {
                g_panel.first++;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_KEYDOWN:
            switch (wparam) {
                case VK_ESCAPE: destroy_panel(true); return 0;
                case VK_RETURN:
                case VK_SPACE:  choose(g_panel.selected); return 0;
                case VK_UP:     move_selection(0, -1); return 0;
                case VK_DOWN:   move_selection(0, 1); return 0;
                case VK_LEFT:   move_selection(-1, 0); return 0;
                case VK_RIGHT:  move_selection(1, 0); return 0;
                case VK_TAB:    move_selection(GetKeyState(VK_SHIFT) < 0 ? -1 : 1, 0); return 0;
                case VK_HOME:   select_item(0); return 0;
                case VK_END:    select_item(g_panel.count - 1); return 0;
                default:
                    if (wparam >= '1' && wparam <= '9') {
                        choose((size_t)(wparam - '1'));
                    }
                    return 0;
            }

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

bool panel_step(void) {
    if (g_panel.hwnd == nullptr || !g_panel.fading) {
        return false;
    }
    double p       = (motion_now() - g_panel.fade_start) / FADE_MS;
    g_panel.fading = p < 1.0 && motion_enabled();
    SetLayeredWindowAttributes(g_panel.hwnd, 0, g_panel.fading ? (BYTE)(255.0 * p * (2.0 - p)) : 255, LWA_ALPHA);
    return g_panel.fading;
}

static bool open_panel(RECT rc) {
    HINSTANCE   hinst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc    = {
        .cbSize        = sizeof(wc),
        .style         = CS_DROPSHADOW,
        .lpfnWndProc   = panel_wnd_proc,
        .hInstance     = hinst,
        .hCursor       = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW),
        .lpszClassName = PANEL_CLASS_NAME,
    };
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    HWND previous = GetForegroundWindow();
    // A new window every time: it belongs to the virtual desktop it is created on
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED, PANEL_CLASS_NAME,
                                g_panel.kind == PANEL_STACK ? L"WMStack Stack" : L"WMStack Layouts", WS_POPUP,
                                rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, hinst, nullptr);
    if (hwnd == nullptr) {
        return false;
    }
    SetClassLongPtrW(hwnd, GCL_STYLE, style_contrast_theme() ? 0 : CS_DROPSHADOW);
    DWORD round = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof(round));
    color_edge(hwnd);
    zones_add_internal_window(hwnd);
    g_panel.previous = previous;
    g_panel.hwnd     = hwnd;
    GetCursorPos(&g_panel.cursor);
    g_panel.fading     = true;
    g_panel.fade_start = motion_now();
    if (panel_step()) {
        motion_request_frames();
    }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    overlay_request_sync();
    return true;
}

static void begin_panel(PanelKind kind, HMONITOR hmon) {
    destroy_panel(true);
    g_panel = (typeof(g_panel)){ .kind = kind, .hmon = hmon, .cols = 1 };
    UINT x = 96, y = 96;
    GetDpiForMonitor(hmon, MDT_EFFECTIVE_DPI, &x, &y);
    g_panel.dpi = x;
    g_panel.pad = px(8);
}

// Decides how many rows fit; the rest is scrolled
static SIZE panel_size(RECT work) {
    size_t total = (g_panel.count + g_panel.cols - 1) / g_panel.cols;
    int    fits  = (int)(work.bottom - work.top - g_panel.pad * 4) / g_panel.cell_h;
    g_panel.rows = total;
    if (fits < 1) {
        fits = 1;
    }
    if (g_panel.rows > (size_t)fits) {
        g_panel.rows = (size_t)fits;
    }
    return (SIZE){ (LONG)g_panel.cols * g_panel.cell_w + g_panel.pad * 2,
                   (LONG)g_panel.rows * g_panel.cell_h + g_panel.pad * 2 };
}

static RECT place_inside(RECT work, LONG x, LONG y, SIZE size) {
    if (x + size.cx > work.right) x = work.right - size.cx;
    if (y + size.cy > work.bottom) y = work.bottom - size.cy;
    if (x < work.left) x = work.left;
    if (y < work.top) y = work.top;
    return (RECT){ x, y, x + size.cx, y + size.cy };
}

bool panel_show_stack(HMONITOR hmon, size_t zone_idx) {
    const MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr || zone_idx >= mon->zone_count || mon->zones[zone_idx].count < 2) {
        return false;
    }
    begin_panel(PANEL_STACK, hmon);
    const ZoneStack *z = &mon->zones[zone_idx];
    g_panel.zone_idx   = zone_idx;
    g_panel.count      = z->count;
    g_panel.current    = z->active_idx;
    for (size_t i = 0; i < z->count; i++) {
        g_panel.windows[i] = z->windows[i];
        g_panel.icons[i]   = overlay_window_icon(z->windows[i]);
    }
    g_panel.cell_w = px(360);
    g_panel.cell_h = px(38);

    SIZE size = panel_size(mon->work_area);
    RECT zone = zones_compute_pixel_rect(mon->work_area, z->rect);
    RECT rc   = place_inside(mon->work_area, (zone.left + zone.right - size.cx) / 2,
                             (zone.top + zone.bottom - size.cy) / 2, size);
    if (!open_panel(rc)) {
        return false;
    }
    select_item((z->active_idx + 1) % z->count); // Like Alt+Tab: Enter alone already switches
    return true;
}

bool panel_show_layouts(HMONITOR hmon, POINT anchor) {
    const MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr) {
        return false;
    }
    begin_panel(PANEL_LAYOUTS, hmon);
    g_panel.count   = zones_get_layout_count();
    g_panel.current = (size_t)mon->layout;
    g_panel.cell_w  = px(132);
    g_panel.cell_h  = px(104);
    g_panel.cols    = g_panel.count < 4 ? g_panel.count : 4;
    if (g_panel.cols == 0) {
        return false;
    }

    SIZE size = panel_size(mon->work_area);
    RECT rc   = place_inside(mon->work_area, anchor.x - size.cx / 2, anchor.y - size.cy - px(12), size);
    if (!open_panel(rc)) {
        return false;
    }
    select_item(g_panel.current);
    return true;
}

void panel_close(void) {
    destroy_panel(true);
}

bool panel_is_open(void) {
    return g_panel.hwnd != nullptr;
}

bool panel_closed_just_now(void) {
    return g_panel.hwnd == nullptr && GetTickCount64() - g_closed_tick < REOPEN_GUARD_MS;
}

bool panel_handle_action(HotkeyAction action) {
    if (g_panel.hwnd == nullptr) {
        return false;
    }
    switch (action) {
        case ACTION_STACK_PICKER: move_selection(1, 0); return true;
        case ACTION_SELECT_LEFT:  move_selection(-1, 0); return true;
        case ACTION_SELECT_RIGHT: move_selection(1, 0); return true;
        case ACTION_SELECT_UP:    move_selection(0, -1); return true;
        case ACTION_SELECT_DOWN:  move_selection(0, 1); return true;
        default:                  return false;
    }
}

HWND panel_get_hwnd(void) {
    return g_panel.hwnd;
}
