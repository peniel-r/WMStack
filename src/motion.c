#include "motion.h"
#include "config.h"

#include <dwmapi.h>
#include <math.h>
#include <shellscalingapi.h>
#include <stdlib.h>

static const wchar_t *MOTION_CLASS_NAME = L"WMStackMotionClass";
constexpr UINT   WM_MOTION_FRAME    = WM_APP + 0x60;
constexpr size_t MAX_MOVING         = 32;
constexpr double SPRING_99          = 6.6384; // rate * time until 99% of the way is done
constexpr double ARC_LEAD           = 0.6;    // The vertical axis takes this part of the time
constexpr double SETTLED_PX         = 0.5;
constexpr double SETTLED_PX_PER_MS  = 0.01;
constexpr LONG   MIN_TRAVEL_PX      = 4;

typedef struct {
    HWND   hwnd;
    Spring x, y;
    RECT   target;
    RECT   insets;
    double last; // When the springs were stepped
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

void spring_aim(Spring *s, double target, double rate) {
    double way = target - s->value;
    s->target  = target;
    s->rate    = rate;
    if (way == 0.0) {
        s->velocity = 0.0;
    } else if (s->velocity / way > rate) {
        s->rate = s->velocity / way; // Too fast to stop in time otherwise
    }
}

void spring_step(Spring *s, double elapsed_ms) {
    double away  = s->value - s->target;
    double push  = s->velocity + s->rate * away;
    double decay = exp(-s->rate * elapsed_ms);
    s->value     = s->target + (away + push * elapsed_ms) * decay;
    s->velocity  = (s->velocity - s->rate * push * elapsed_ms) * decay;
    if (fabs(s->value - s->target) < SETTLED_PX && fabs(s->velocity) < SETTLED_PX_PER_MS) {
        s->value    = s->target;
        s->velocity = 0.0;
    }
}

bool spring_settled(const Spring *s) {
    return s->value == s->target && s->velocity == 0.0;
}

SpringRates motion_rates(double dx, double dy, UINT dpi) {
    double way  = hypot(dx, dy) * 96.0 / (dpi > 0 ? dpi : 96);
    double ms   = fmin(fmax(90.0 + 7.0 * sqrt(way), 120.0), 400.0);
    double rate = SPRING_99 / ms;
    bool   both = fabs(dx) >= 1.0 && fabs(dy) >= 1.0;
    return (SpringRates){ .x = rate, .y = both ? rate / ARC_LEAD : rate };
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
static void place_async(const MovingWindow *m, LONG x, LONG y) {
    SetWindowPos(m->hwnd, nullptr, x, y, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}

static bool step_windows(void) {
    double now = motion_now();
    for (size_t i = 0; i < g_moving_count;) {
        MovingWindow *m = &g_moving[i];
        bool usable = IsWindow(m->hwnd) && IsWindowVisible(m->hwnd) && !IsIconic(m->hwnd) && !IsZoomed(m->hwnd);
        spring_step(&m->x, now - m->last);
        spring_step(&m->y, now - m->last);
        m->last = now;
        if (usable) {
            place_async(m, lround(m->x.value), lround(m->y.value));
        }
        if (!usable || (spring_settled(&m->x) && spring_settled(&m->y))) {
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
    if (m != nullptr) { // The last step may not have arrived yet
        OffsetRect(&current, lround(m->x.value) - current.left, lround(m->y.value) - current.top);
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
        m  = &g_moving[g_moving_count++];
        *m = (MovingWindow){ .hwnd = hwnd, .last = motion_now() };
    }
    m->target  = target;
    m->insets  = insets;
    m->x.value = x;
    m->y.value = y;
    UINT dpi_x = 96, dpi_y = 96;
    GetDpiForMonitor(MonitorFromRect(&target, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y);
    SpringRates rates = motion_rates(target.left - x, target.top - y, dpi_x);
    spring_aim(&m->x, target.left, rates.x);
    spring_aim(&m->y, target.top, rates.y);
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
        place_async(&g_moving[i], g_moving[i].target.left, g_moving[i].target.top);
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