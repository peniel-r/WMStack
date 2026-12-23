#include "motion.h"
#include "config.h"

#include <dwmapi.h>
#include <math.h>
#include <stdlib.h>

static const wchar_t *MOTION_CLASS_NAME = L"WMStackMotionClass";
constexpr UINT   WM_MOTION_FRAME    = WM_APP + 0x60;
constexpr size_t MAX_MOVING         = 32;
constexpr double SPRING_RESPONSE_MS = 260.0; // Roughly the time to get there
constexpr double SPRING_SETTLED_MS  = 340.0; // The rest is below a pixel
constexpr LONG   MIN_TRAVEL_PX      = 4;

typedef struct {
    HWND   hwnd;
    RECT   from;
    RECT   target;
    RECT   insets;
    double start;
} MovingWindow;

static MovingWindow g_moving[MAX_MOVING] = {};
static size_t       g_moving_count       = 0;
static bool       (*g_ui_step)(void)     = nullptr;

static HWND          g_motion_hwnd   = nullptr;
static HANDLE        g_frame_thread  = nullptr;
static HANDLE        g_run_event     = nullptr;
static HANDLE        g_stop_event    = nullptr;
static volatile LONG g_frame_pending = 0;

double motion_now(void) {
    static LARGE_INTEGER frequency = {};
    if (frequency.QuadPart == 0) {
        QueryPerformanceFrequency(&frequency);
    }
    LARGE_INTEGER now = {};
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000.0 / (double)frequency.QuadPart;
}

double motion_spring(double elapsed_ms) {
    if (elapsed_ms <= 0.0) {
        return 0.0;
    }
    if (elapsed_ms >= SPRING_SETTLED_MS) {
        return 1.0;
    }
    double x = elapsed_ms * 6.283185307179586 / SPRING_RESPONSE_MS;
    return 1.0 - (1.0 + x) * exp(-x); // Critically damped
}

RECT motion_lerp(RECT from, RECT to, double t) {
    return (RECT){
        .left   = from.left   + (LONG)llround((to.left   - from.left)   * t),
        .top    = from.top    + (LONG)llround((to.top    - from.top)    * t),
        .right  = from.right  + (LONG)llround((to.right  - from.right)  * t),
        .bottom = from.bottom + (LONG)llround((to.bottom - from.bottom) * t),
    };
}

bool motion_enabled(void) {
    BOOL system_enabled = TRUE;
    return g_motion_hwnd != nullptr && config_get()->animations &&
           (!SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &system_enabled, 0) || system_enabled);
}

void motion_set_ui_step(bool (*step)(void)) {
    g_ui_step = step;
}

void motion_request_frames(void) {
    if (g_run_event != nullptr) {
        SetEvent(g_run_event);
    }
}

// Waits for the compositor off the main thread, which also services the keyboard hook
static DWORD WINAPI frame_thread_proc([[maybe_unused]] LPVOID param) {
    HANDLE waits[2] = { g_stop_event, g_run_event };
    while (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        double before = motion_now();
        if (FAILED(DwmFlush()) || motion_now() - before < 1.0) {
            Sleep(4); // Display off, or a frame that just ended: never spin
        }
        if (InterlockedExchange(&g_frame_pending, 1) == 0 &&
            !PostMessageW(g_motion_hwnd, WM_MOTION_FRAME, 0, 0)) {
            InterlockedExchange(&g_frame_pending, 0);
        }
    }
    return 0;
}

// Asynchronous, so an unresponsive app cannot stall the animation or the keyboard hook
static void place_async(const MovingWindow *m, RECT rc) {
    SetWindowPos(m->hwnd, nullptr, rc.left, rc.top, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}

static bool step_windows(void) {
    double now = motion_now();
    for (size_t i = 0; i < g_moving_count;) {
        const MovingWindow *m = &g_moving[i];
        bool usable = IsWindow(m->hwnd) && IsWindowVisible(m->hwnd) && !IsIconic(m->hwnd) && !IsZoomed(m->hwnd);
        double t    = motion_spring(now - m->start);
        if (usable) {
            place_async(m, motion_lerp(m->from, m->target, t));
        }
        if (!usable || t >= 1.0) {
            g_moving[i] = g_moving[--g_moving_count];
        } else {
            i++;
        }
    }
    return g_moving_count > 0;
}

static LRESULT CALLBACK motion_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_MOTION_FRAME) {
        ResetEvent(g_run_event); // First: a step may start a new animation
        bool more = step_windows();
        if (g_ui_step != nullptr && g_ui_step()) {
            more = true;
        }
        InterlockedExchange(&g_frame_pending, 0);
        if (more) {
            motion_request_frames();
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static MovingWindow *find_moving(HWND hwnd) {
    for (size_t i = 0; i < g_moving_count; i++) {
        if (g_moving[i].hwnd == hwnd) {
            return &g_moving[i];
        }
    }
    return nullptr;
}

bool motion_get_insets(HWND hwnd, RECT *out) {
    const MovingWindow *m = find_moving(hwnd);
    if (m != nullptr) {
        *out = m->insets;
    }
    return m != nullptr;
}

void motion_cancel(HWND hwnd) {
    MovingWindow *m = find_moving(hwnd);
    if (m != nullptr) {
        *m = g_moving[--g_moving_count];
    }
}

// Where an axis starts once the window has its final size. An edge that stays put must not
// wobble; otherwise the window sets off from where its center was.
static LONG start_position(LONG old_lo, LONG old_hi, LONG new_lo, LONG new_hi) {
    if (labs(old_lo - new_lo) < MIN_TRAVEL_PX || labs(old_hi - new_hi) < MIN_TRAVEL_PX) {
        return new_lo;
    }
    return (old_lo + old_hi) / 2 - (new_hi - new_lo) / 2;
}

bool motion_move_window(HWND hwnd, RECT target, RECT insets) {
    MovingWindow *m = find_moving(hwnd);
    RECT current    = {};
    if (!motion_enabled() || !IsWindowVisible(hwnd) || IsIconic(hwnd) || IsZoomed(hwnd) ||
        !GetWindowRect(hwnd, &current) ||
        MonitorFromRect(&current, MONITOR_DEFAULTTONEAREST) != MonitorFromRect(&target, MONITOR_DEFAULTTONEAREST)) {
        motion_cancel(hwnd);
        return false;
    }
    if (m != nullptr && EqualRect(&m->target, &target)) {
        return true; // Already on its way
    }

    LONG width  = target.right - target.left;
    LONG height = target.bottom - target.top;
    LONG x      = start_position(current.left, current.right, target.left, target.right);
    LONG y      = start_position(current.top, current.bottom, target.top, target.bottom);
    if ((labs(x - target.left) < MIN_TRAVEL_PX && labs(y - target.top) < MIN_TRAVEL_PX) ||
        (m == nullptr && g_moving_count >= MAX_MOVING) ||
        !SetWindowPos(hwnd, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE)) {
        motion_cancel(hwnd);
        return false;
    }

    if (m == nullptr) {
        m = &g_moving[g_moving_count++];
    }
    *m = (MovingWindow){
        .hwnd   = hwnd,
        .from   = { x, y, x + width, y + height },
        .target = target,
        .insets = insets,
        .start  = motion_now(),
    };
    motion_request_frames();
    return true;
}

bool motion_init(void) {
    if (g_motion_hwnd != nullptr) {
        return true;
    }
    WNDCLASSW wc = {
        .lpfnWndProc   = motion_wnd_proc,
        .hInstance     = GetModuleHandleW(nullptr),
        .lpszClassName = MOTION_CLASS_NAME,
    };
    RegisterClassW(&wc);
    g_run_event   = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_stop_event  = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_motion_hwnd = CreateWindowExW(0, MOTION_CLASS_NAME, L"", 0, 0, 0, 0, 0,
                                    HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    if (g_run_event != nullptr && g_stop_event != nullptr && g_motion_hwnd != nullptr) {
        g_frame_thread = CreateThread(nullptr, 0, frame_thread_proc, nullptr, 0, nullptr);
    }
    if (g_frame_thread == nullptr) {
        motion_shutdown(); // Everything still works, without animation
        return false;
    }
    return true;
}

void motion_shutdown(void) {
    for (size_t i = 0; i < g_moving_count; i++) {
        place_async(&g_moving[i], g_moving[i].target);
    }
    g_moving_count = 0;
    g_ui_step      = nullptr;

    if (g_frame_thread != nullptr) {
        SetEvent(g_stop_event);
        WaitForSingleObject(g_frame_thread, 1000);
        CloseHandle(g_frame_thread);
        g_frame_thread = nullptr;
    }
    if (g_motion_hwnd != nullptr) {
        DestroyWindow(g_motion_hwnd);
        g_motion_hwnd = nullptr;
        UnregisterClassW(MOTION_CLASS_NAME, GetModuleHandleW(nullptr));
    }
    if (g_run_event != nullptr) {
        CloseHandle(g_run_event);
        g_run_event = nullptr;
    }
    if (g_stop_event != nullptr) {
        CloseHandle(g_stop_event);
        g_stop_event = nullptr;
    }
    g_frame_pending = 0;
}