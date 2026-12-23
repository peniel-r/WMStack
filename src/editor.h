#ifndef WMSTACK_EDITOR_H
#define WMSTACK_EDITOR_H

#include "zones.h"

// Full-screen editor for a monitor's zones. Saving adds a [[layouts]] entry to wmstack.toml and
// calls `on_saved` with its name, after the editor has closed.
void editor_init(void (*on_saved)(HMONITOR hmon, const wchar_t *name));
bool editor_open(HMONITOR hmon);
void editor_close(void); // Discards changes
bool editor_is_open(void);
HWND editor_get_hwnd(void);

// `at` is the position of the new dividing line in work area coordinates (0..1)
bool editor_split_zone(Zone *zones, size_t *count, size_t index, bool top_bottom, double at);
// Neighbors that fill one whole side of the zone grow over it. False if there are none.
bool editor_remove_zone(Zone *zones, size_t *count, size_t index);

#endif // WMSTACK_EDITOR_H
