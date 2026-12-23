#ifndef WMSTACK_MOTION_H
#define WMSTACK_MOTION_H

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

// Spring motion, stepped once per composed display frame while anything moves. All functions
// belong to the main thread.
bool motion_init(void);
void motion_shutdown(void); // Puts moving windows at their destination
bool motion_enabled(void);  // [general] animations, and Windows' own "Animation effects" setting

double motion_now(void);                 // Milliseconds
double motion_spring(double elapsed_ms); // 0 -> 1 without overshoot; exactly 1 once settled
RECT   motion_lerp(RECT from, RECT to, double t);

// `step` advances the overlay's own animations and returns true while it needs more frames
void motion_set_ui_step(bool (*step)(void));
void motion_request_frames(void);

// Glide a window to `target` (GetWindowRect coordinates). Returns false if it was not animated
// and still has to be placed. `insets` are the invisible borders `target` was computed with.
bool motion_move_window(HWND hwnd, RECT target, RECT insets);
bool motion_get_insets(HWND hwnd, RECT *out); // Known only while the window is moving
void motion_cancel(HWND hwnd);                // Leave it where it is

#endif // WMSTACK_MOTION_H