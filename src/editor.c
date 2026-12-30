#include "editor.h"
#include "config.h"
#include "overlay.h"
#include "style.h"
#include "tray.h"

#include <math.h>
#include <shellscalingapi.h>
#include <stdio.h>
#include <string.h>

static const wchar_t *EDITOR_CLASS_NAME = L"WMStackLayoutEditorClass";
constexpr double      EDGE_EPS          = 1e-4;
constexpr double      MIN_ZONE_DIM      = 0.10;
constexpr int         GRID_STEPS        = 12; // Lines snap to halves, thirds, quarters...

static struct {
    HWND     hwnd;
    HWND     previous; // Had the focus before
    HMONITOR hmon;
    UINT     dpi;
    Zone     zones[MAX_ZONES_PER_LAYOUT];
    Zone     original[MAX_ZONES_PER_LAYOUT];
    size_t   count;
    size_t   original_count;
    POINT    cursor;
    bool     has_cursor;
    // The dividing line under the cursor, or being dragged: the right or bottom edge of a zone
    bool     on_line;
    bool     dragging;
    bool     line_horizontal; // Moves along x
    size_t   line_zone;
} g_editor = {};
static void (*g_on_saved)(HMONITOR hmon, const wchar_t *name) = nullptr;

bool editor_split_zone(Zone *zones, size_t *count, size_t index, bool top_bottom, double at) {
    if (index >= *count || *count >= MAX_ZONES_PER_LAYOUT) {
        return false;
    }
    Zone   first = zones[index], second = zones[index];
    double pos  = top_bottom ? first.y : first.x;
    double size = top_bottom ? first.h : first.w;
    if (size < MIN_ZONE_DIM * 2.0 - EDGE_EPS) {
        return false;
    }
    at = fmin(fmax(at, pos + MIN_ZONE_DIM), pos + size - MIN_ZONE_DIM);
    if (top_bottom) {
        first.h  = at - pos;
        second.y = at;
        second.h = pos + size - at;
    } else {
        first.w  = at - pos;
        second.x = at;
        second.w = pos + size - at;
    }
    // Right after the first part, so the zone numbers stay in reading order
    memmove(&zones[index + 2], &zones[index + 1], (*count - index - 1) * sizeof(Zone));
    zones[index]     = first;
    zones[index + 1] = second;
    (*count)++;
    return true;
}

bool editor_remove_zone(Zone *zones, size_t *count, size_t index) {
    if (index >= *count || *count < 2) {
        return false;
    }
    const Zone gone = zones[index];
    for (int side = 0; side < 4; side++) { // Left, right, above, below
        bool   horizontal = side < 2, before = side % 2 == 0;
        double covered    = 0.0;
        bool   grows[MAX_ZONES_PER_LAYOUT] = {};
        for (size_t i = 0; i < *count; i++) {
            const Zone *z = &zones[i];
            double touch = horizontal ? (before ? z->x + z->w - gone.x : z->x - gone.x - gone.w)
                                      : (before ? z->y + z->h - gone.y : z->y - gone.y - gone.h);
            double pos  = horizontal ? z->y : z->x, size = horizontal ? z->h : z->w;
            double from = horizontal ? gone.y : gone.x, span = horizontal ? gone.h : gone.w;
            if (i != index && fabs(touch) < EDGE_EPS && pos > from - EDGE_EPS && pos + size < from + span + EDGE_EPS) {
                grows[i] = true;
                covered += size;
            }
        }
        if (fabs(covered - (horizontal ? gone.h : gone.w)) > EDGE_EPS) {
            continue;
        }
        for (size_t i = 0; i < *count; i++) {
            if (!grows[i]) {
                continue;
            }
            if (horizontal) {
                zones[i].x = before ? zones[i].x : gone.x;
                zones[i].w += gone.w;
            } else {
                zones[i].y = before ? zones[i].y : gone.y;
                zones[i].h += gone.h;
            }
        }
        memmove(&zones[index], &zones[index + 1], (*count - index - 1) * sizeof(Zone));
        (*count)--;
        return true;
    }
    return false;
}

static int px(int dip) {
    return MulDiv(dip, (int)g_editor.dpi, 96);
}

static SIZE client_size(void) {
    RECT rc = {};
    GetClientRect(g_editor.hwnd, &rc);
    return (SIZE){ rc.right > 0 ? rc.right : 1, rc.bottom > 0 ? rc.bottom : 1 };
}

static RECT zone_pixels(Zone z) {
    SIZE size = client_size();
    int  gap  = px(4);
    return (RECT){ (LONG)(z.x * size.cx) + gap, (LONG)(z.y * size.cy) + gap,
                   (LONG)((z.x + z.w) * size.cx) - gap, (LONG)((z.y + z.h) * size.cy) - gap };
}

static double cursor_fraction(bool horizontal) {
    SIZE size = client_size();
    return horizontal ? (double)g_editor.cursor.x / size.cx : (double)g_editor.cursor.y / size.cy;
}

static double snap_to_grid(double at, bool horizontal) {
    SIZE   size    = client_size();
    double nearest = round(at * GRID_STEPS) / GRID_STEPS;
    double reach   = (double)px(10) / (horizontal ? size.cx : size.cy);
    return fabs(at - nearest) <= reach ? nearest : at;
}

static bool zone_at_cursor(size_t *out) {
    double x = cursor_fraction(true), y = cursor_fraction(false);
    for (size_t i = 0; g_editor.has_cursor && i < g_editor.count; i++) {
        const Zone *z = &g_editor.zones[i];
        if (x >= z->x && x < z->x + z->w && y >= z->y && y < z->y + z->h) {
            *out = i;
            return true;
        }
    }
    return false;
}

static double line_position(void) {
    const Zone *z = &g_editor.zones[g_editor.line_zone];
    return g_editor.line_horizontal ? z->x + z->w : z->y + z->h;
}

static void find_line(void) {
    SIZE   size = client_size();
    double x = cursor_fraction(true), y = cursor_fraction(false);
    double reach_x = (double)px(8) / size.cx, reach_y = (double)px(8) / size.cy;
    g_editor.on_line = false;
    for (size_t i = 0; i < g_editor.count && !g_editor.on_line; i++) {
        const Zone *z = &g_editor.zones[i];
        double right = z->x + z->w, bottom = z->y + z->h;
        if (right < 1.0 - EDGE_EPS && fabs(x - right) <= reach_x && y >= z->y && y <= bottom) {
            g_editor.on_line         = true;
            g_editor.line_horizontal = true;
            g_editor.line_zone       = i;
        } else if (bottom < 1.0 - EDGE_EPS && fabs(y - bottom) <= reach_y && x >= z->x && x <= right) {
            g_editor.on_line         = true;
            g_editor.line_horizontal = false;
            g_editor.line_zone       = i;
        }
    }
}

static bool shift_held(void) {
    return GetKeyState(VK_SHIFT) < 0;
}

static void fill_card(HDC dc, RECT rc, COLORREF fill, COLORREF edge, int thick, int radius) {
    HBRUSH  brush     = CreateSolidBrush(fill);
    HPEN    pen       = CreatePen(PS_INSIDEFRAME, thick, edge);
    HGDIOBJ old_brush = SelectObject(dc, brush);
    HGDIOBJ old_pen   = SelectObject(dc, pen);
    RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(pen);
    DeleteObject(brush);
}

static HFONT editor_font(int size, int weight) {
    return CreateFontW(-px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
}

static void draw_editor(HDC dc, SIZE size) {
    // Always dark, because it covers the whole work area; only a contrast theme changes that
    COLORREF back = RGB(18, 20, 25), card = RGB(40, 44, 54), hovered = RGB(54, 60, 74), bar = RGB(28, 31, 38);
    COLORREF edge = RGB(84, 90, 104), text = RGB(240, 242, 246), dim = RGB(170, 176, 188);
    if (style_contrast_theme()) {
        back = card = hovered = bar = GetSysColor(COLOR_WINDOW);
        edge = text = dim = GetSysColor(COLOR_WINDOWTEXT);
    }
    const COLORREF accent = overlay_accent_color();

    RECT   all   = { 0, 0, size.cx, size.cy };
    HBRUSH brush = CreateSolidBrush(back);
    FillRect(dc, &all, brush);
    DeleteObject(brush);
    SetBkMode(dc, TRANSPARENT);

    size_t  hover     = 0;
    bool    has_hover = !g_editor.on_line && zone_at_cursor(&hover);
    HFONT   big = editor_font(30, FW_SEMIBOLD), small = editor_font(14, FW_NORMAL);
    HGDIOBJ old_font  = SelectObject(dc, big);
    for (size_t i = 0; i < g_editor.count; i++) {
        bool active = has_hover && i == hover;
        RECT rc     = zone_pixels(g_editor.zones[i]);
        fill_card(dc, rc, active ? hovered : card, active ? accent : edge, px(active ? 2 : 1), px(12));

        int     mid = (rc.top + rc.bottom) / 2;
        RECT    top = { rc.left, mid - px(34), rc.right, mid + px(4) }, below = { rc.left, mid + px(4), rc.right, mid + px(30) };
        wchar_t label[48] = {};
        swprintf(label, 48, L"%zu", i + 1);
        SelectObject(dc, big);
        SetTextColor(dc, text);
        DrawTextW(dc, label, -1, &top, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        swprintf(label, 48, L"%.0f%% \u00D7 %.0f%%", g_editor.zones[i].w * 100.0, g_editor.zones[i].h * 100.0);
        SelectObject(dc, small);
        SetTextColor(dc, dim);
        DrawTextW(dc, label, -1, &below, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    RECT line = {};
    if (g_editor.on_line) {
        const Zone *z = &g_editor.zones[g_editor.line_zone];
        LONG at = (LONG)(line_position() * (g_editor.line_horizontal ? size.cx : size.cy));
        line = g_editor.line_horizontal
            ? (RECT){ at - px(2), (LONG)(z->y * size.cy), at + px(2), (LONG)((z->y + z->h) * size.cy) }
            : (RECT){ (LONG)(z->x * size.cx), at - px(2), (LONG)((z->x + z->w) * size.cx), at + px(2) };
    } else if (has_hover && g_editor.count < MAX_ZONES_PER_LAYOUT) {
        bool   top_bottom = shift_held();
        RECT   rc = zone_pixels(g_editor.zones[hover]);
        LONG   at = (LONG)(snap_to_grid(cursor_fraction(!top_bottom), !top_bottom) * (top_bottom ? size.cy : size.cx));
        line = top_bottom ? (RECT){ rc.left, at - px(1), rc.right, at + px(1) }
                          : (RECT){ at - px(1), rc.top, at + px(1), rc.bottom };
    }
    brush = CreateSolidBrush(accent);
    FillRect(dc, &line, brush);
    DeleteObject(brush);

    const wchar_t *help = L"Click: split left/right     Shift+click: split top/bottom     Right-click: remove zone\n"
                          L"Drag a line: resize     Enter: save as a new layout     Esc: cancel";
    RECT box = { size.cx / 2 - px(310), size.cy - px(84), size.cx / 2 + px(310), size.cy - px(24) };
    fill_card(dc, box, bar, edge, px(1), px(12));
    InflateRect(&box, -px(10), -px(10));
    SetTextColor(dc, text);
    SelectObject(dc, small);
    DrawTextW(dc, help, -1, &box, DT_CENTER | DT_NOPREFIX);

    SelectObject(dc, old_font);
    DeleteObject(big);
    DeleteObject(small);
}

static void paint(HWND hwnd) {
    PAINTSTRUCT ps = {};
    HDC     screen = BeginPaint(hwnd, &ps);
    SIZE    size   = client_size();
    HDC     dc     = CreateCompatibleDC(screen);
    HBITMAP bmp    = CreateCompatibleBitmap(screen, size.cx, size.cy);
    if (dc != nullptr && bmp != nullptr) {
        HGDIOBJ old = SelectObject(dc, bmp);
        draw_editor(dc, size);
        BitBlt(screen, 0, 0, size.cx, size.cy, dc, 0, 0, SRCCOPY);
        SelectObject(dc, old);
    }
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

void editor_close(void) {
    HWND hwnd = g_editor.hwnd;
    if (hwnd == nullptr) {
        return;
    }
    g_editor.hwnd = nullptr;
    if (GetForegroundWindow() == hwnd && IsWindow(g_editor.previous)) {
        SetForegroundWindow(g_editor.previous);
    }
    zones_remove_internal_window(hwnd);
    DestroyWindow(hwnd);
    overlay_request_sync();
}

static void save_layout(void) {
    if (g_editor.count == g_editor.original_count &&
        memcmp(g_editor.zones, g_editor.original, g_editor.count * sizeof(Zone)) == 0) {
        editor_close(); // Nothing was changed
        return;
    }
    ConfigCustomLayout layout = { .zone_count = g_editor.count };
    for (size_t i = 0; i < g_editor.count; i++) {
        const Zone *z   = &g_editor.zones[i];
        layout.zones[i] = (ConfigZone){ .x = z->x, .y = z->y, .w = z->w, .h = z->h };
    }
    char err[256] = {};
    if (!config_append_layout(&layout, err, sizeof(err))) {
        wchar_t wide[256] = {};
        MultiByteToWideChar(CP_UTF8, 0, err, -1, wide, 255);
        tray_notify(L"WMStack: the layout was not saved", wide, true);
        return;
    }
    HMONITOR hmon = g_editor.hmon;
    editor_close();
    if (g_on_saved != nullptr) {
        g_on_saved(hmon, layout.name);
    }
}

static void drag_line(void) {
    double at    = snap_to_grid(cursor_fraction(g_editor.line_horizontal), g_editor.line_horizontal);
    double line  = line_position();
    bool   changed[MAX_ZONES_PER_LAYOUT] = {};
    zones_move_split(g_editor.zones, g_editor.count, g_editor.line_horizontal, line, at - line, changed);
}

static void apply_opacity(HWND hwnd) {
    SetLayeredWindowAttributes(hwnd, 0, style_contrast_theme() ? 255 : 238, LWA_ALPHA);
}

static LRESULT CALLBACK editor_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (hwnd != g_editor.hwnd) {
        return DefWindowProcW(hwnd, msg, wparam, lparam); // Being created or destroyed
    }
    size_t index = 0;
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            paint(hwnd);
            return 0;

        case WM_MOUSEACTIVATE: // The click that brings the editor back must not split a zone
            return GetForegroundWindow() == hwnd ? MA_ACTIVATE : MA_ACTIVATEANDEAT;

        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT) {
                LPCWSTR id = !g_editor.on_line ? (LPCWSTR)IDC_ARROW
                           : g_editor.line_horizontal ? (LPCWSTR)IDC_SIZEWE : (LPCWSTR)IDC_SIZENS;
                SetCursor(LoadCursorW(nullptr, id));
                return TRUE;
            }
            break;

        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
            g_editor.cursor     = (POINT){ (short)LOWORD(lparam), (short)HIWORD(lparam) };
            g_editor.has_cursor = true;
            if (g_editor.dragging) {
                if (msg != WM_RBUTTONUP) {
                    drag_line();
                }
                if (msg == WM_LBUTTONUP) {
                    g_editor.dragging = false;
                    ReleaseCapture();
                }
            } else {
                find_line();
                if (msg == WM_LBUTTONDOWN && g_editor.on_line) {
                    g_editor.dragging = true;
                    SetCapture(hwnd);
                } else if (msg == WM_LBUTTONUP && !g_editor.on_line && zone_at_cursor(&index)) {
                    bool top_bottom = shift_held();
                    editor_split_zone(g_editor.zones, &g_editor.count, index, top_bottom,
                                      snap_to_grid(cursor_fraction(!top_bottom), !top_bottom));
                    find_line();
                } else if (msg == WM_RBUTTONUP && zone_at_cursor(&index)) {
                    editor_remove_zone(g_editor.zones, &g_editor.count, index);
                    find_line();
                }
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_CAPTURECHANGED:
            g_editor.dragging = false;
            return 0;

        case WM_KEYDOWN:
            if (wparam == VK_ESCAPE) {
                editor_close();
            } else if (wparam == VK_RETURN) {
                save_layout();
            } else if (wparam == VK_SHIFT) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_KEYUP:
            if (wparam == VK_SHIFT) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_CLOSE:
            editor_close();
            return 0;

        case WM_DISPLAYCHANGE:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;

        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED:
        case WM_SETTINGCHANGE:
            apply_opacity(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

void editor_init(void (*on_saved)(HMONITOR hmon, const wchar_t *name)) {
    g_on_saved = on_saved;
}

bool editor_open(HMONITOR hmon) {
    const MonitorZones *mon = zones_get_monitor(hmon);
    if (mon == nullptr || mon->zone_count == 0) {
        return false;
    }
    editor_close();

    HINSTANCE   hinst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc    = {
        .cbSize        = sizeof(wc),
        .lpfnWndProc   = editor_wnd_proc,
        .hInstance     = hinst,
        .hCursor       = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW),
        .lpszClassName = EDITOR_CLASS_NAME,
    };
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    g_editor = (typeof(g_editor)){ .hmon = hmon, .previous = GetForegroundWindow(), .dpi = 96, .count = mon->zone_count };
    UINT dpi_y = 96;
    GetDpiForMonitor(hmon, MDT_EFFECTIVE_DPI, &g_editor.dpi, &dpi_y);
    for (size_t i = 0; i < mon->zone_count; i++) {
        g_editor.zones[i] = mon->zones[i].rect;
    }
    memcpy(g_editor.original, g_editor.zones, sizeof(g_editor.zones));
    g_editor.original_count = g_editor.count;

    RECT work = mon->work_area;
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED, EDITOR_CLASS_NAME,
                                L"WMStack Layout Editor", WS_POPUP, work.left, work.top, work.right - work.left,
                                work.bottom - work.top, nullptr, nullptr, hinst, nullptr);
    if (hwnd == nullptr) {
        return false;
    }
    apply_opacity(hwnd);
    zones_add_internal_window(hwnd);
    g_editor.hwnd = hwnd;
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    overlay_request_sync();
    return true;
}

bool editor_is_open(void) {
    return g_editor.hwnd != nullptr;
}

HWND editor_get_hwnd(void) {
    return g_editor.hwnd;
}
