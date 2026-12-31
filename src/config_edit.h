#ifndef WMSTACK_CONFIG_EDIT_H
#define WMSTACK_CONFIG_EDIT_H

#include "config.h"

// Changes single values in the current wmstack.toml. Everything else in it, comments included, is left
// alone. The file is read again every time, so edits made elsewhere are kept. These return false, with a
// reason to show, if the file has an error or would get one; then nothing is written.
bool config_edit_set(const char *path, const char *text, char *err_buf, size_t err_cap); // See config_value_text()
bool config_edit_set_list(const char *path, wchar_t (*items)[CONFIG_EXCLUSION_LEN], size_t count, char *err_buf, size_t err_cap);
bool config_edit_set_shortcut(HotkeyAction action, KeyChord chord, char *err_buf, size_t err_cap);

// Adds `now` if `was` is nullptr and removes `was` if `now` is nullptr
bool config_edit_rule(const ConfigRule *was, const ConfigRule *now, char *err_buf, size_t err_cap);
bool config_edit_remove_layout(const ConfigCustomLayout *layout, char *err_buf, size_t err_cap);

#endif // WMSTACK_CONFIG_EDIT_H
