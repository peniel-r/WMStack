#ifndef WMSTACK_SETTINGS_H
#define WMSTACK_SETTINGS_H

#include "zones.h"

// The Settings window. Each change is written to wmstack.toml and then applied by `reload`.
void settings_init(void (*reload)(void));
bool settings_open(HMONITOR hmon);   // Or brings it to the front
void settings_toggle(HMONITOR hmon); // Closes it if it has the focus
void settings_close(void);
void settings_config_changed(const char *error); // After every reload; `error` if the file was not applied
bool settings_step(void);            // One frame of its animations; true while it needs more

#endif // WMSTACK_SETTINGS_H
