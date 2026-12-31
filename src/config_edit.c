#include "config_edit.h"
#include "tomlc17.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

constexpr size_t MAX_FILE = 1 << 20;
constexpr size_t MAX_GROW = 1 << 17; // Longer than any single change

typedef struct {
    char  *text; // MAX_FILE + MAX_GROW bytes
    size_t len;
} Doc;

// A [table] header or a key with its value. Offsets into the text.
typedef struct {
    bool   header;
    bool   array; // [[table]]
    char   name[256];
    size_t start; // Of its line
    size_t value, value_end;
    size_t end; // After the line break
} Statement;

static bool fail(char *buf, size_t cap, const char *message) {
    if (buf != nullptr && cap > 0) {
        snprintf(buf, cap, "%s", message);
    }
    return false;
}

static size_t line_end(const Doc *doc, size_t p) {
    while (p < doc->len && doc->text[p] != '\n') {
        p++;
    }
    return p;
}

// a.b."c" without quotes and spaces
static size_t read_name(const Doc *doc, size_t p, char out[static 256]) {
    size_t used = 0;
    for (; p < doc->len; p++) {
        char c = doc->text[p];
        if (c == '"' || c == '\'') {
            for (p++; p < doc->len && doc->text[p] != c && doc->text[p] != '\n'; p++) {
                if (used < 255) out[used++] = doc->text[p];
            }
        } else if (c == ']' || c == '=' || c == '\n' || c == '#') {
            break;
        } else if (c != ' ' && c != '\t' && used < 255) {
            out[used++] = c;
        }
    }
    out[used] = '\0';
    return p;
}

static size_t skip_string(const Doc *doc, size_t p) {
    const char *t      = doc->text;
    char        quote  = t[p];
    bool        triple = p + 2 < doc->len && t[p + 1] == quote && t[p + 2] == quote;
    for (p += triple ? 3 : 1; p < doc->len; p++) {
        if (t[p] == '\\' && quote == '"') {
            p++;
        } else if (t[p] == quote && !triple) {
            return p + 1;
        } else if (t[p] == quote && p + 2 < doc->len && t[p + 1] == quote && t[p + 2] == quote) {
            for (p += 3; p < doc->len && t[p] == quote; p++) { // It may end with quotes of its own
            }
            return p;
        }
    }
    return doc->len;
}

static size_t skip_value(const Doc *doc, size_t p) {
    const char *t     = doc->text;
    size_t      start = p;
    int         depth = 0;
    while (p < doc->len) {
        char c = t[p];
        if (c == '"' || c == '\'') {
            p = skip_string(doc, p);
            if (depth == 0) return p;
            continue;
        }
        if (c == '#') {
            if (depth == 0) break;
            p = line_end(doc, p);
            continue;
        }
        if (c == '\n' && depth == 0) break;
        depth += (c == '[' || c == '{') - (c == ']' || c == '}');
        p++;
        if ((c == ']' || c == '}') && depth <= 0) return p;
    }
    while (p > start && (t[p - 1] == ' ' || t[p - 1] == '\t' || t[p - 1] == '\r')) {
        p--;
    }
    return p;
}

static bool next_statement(const Doc *doc, size_t *pos, Statement *s) {
    const char *t = doc->text;
    size_t p = *pos, start = *pos;
    for (;; p++) {
        if (p < doc->len && t[p] == '#') {
            p = line_end(doc, p);
        }
        if (p >= doc->len) {
            return false;
        }
        if (t[p] == '\n') {
            start = p + 1;
        } else if (t[p] != ' ' && t[p] != '\t' && t[p] != '\r' && (unsigned char)t[p] < 0xBB) { // Or a byte order mark
            break;
        }
    }
    *s = (Statement){ .start = start, .header = t[p] == '[' };
    if (s->header) {
        s->array = p + 1 < doc->len && t[p + 1] == '[';
        p = read_name(doc, p + (s->array ? 2 : 1), s->name);
    } else {
        p = read_name(doc, p, s->name);
        for (p += p < doc->len; p < doc->len && (t[p] == ' ' || t[p] == '\t'); p++) { // After the =
        }
        s->value     = p;
        s->value_end = p = skip_value(doc, p);
    }
    p      = line_end(doc, p);
    s->end = p < doc->len ? p + 1 : p;
    *pos   = s->end;
    return true;
}

static void splice(Doc *doc, size_t from, size_t to, const char *text) {
    size_t add = strlen(text);
    if (doc->len - (to - from) + add >= MAX_FILE + MAX_GROW) {
        return; // Does not happen: every change is much smaller than MAX_GROW
    }
    memmove(doc->text + from + add, doc->text + to, doc->len - to);
    memcpy(doc->text + from, text, add);
    doc->len += add;
    doc->len -= to - from;
    doc->text[doc->len] = '\0';
}

static const char *line_break(const Doc *doc) {
    return strstr(doc->text, "\r\n") != nullptr ? "\r\n" : "\n";
}

// Finds a [table] (entry -1), or one of several [[table]], and optionally a key in it
typedef struct {
    bool      has_table, has_key;
    Statement key;
    size_t    start, end; // The table, from its header to the end of its last statement
} Place;

static Place find_place(const Doc *doc, const char *table, int entry, const char *key) {
    Place     place = {};
    Statement s     = {};
    char      current[256] = {}, wanted[300] = {};
    bool      inside = false, in_array = false;
    int       number = -1;
    snprintf(wanted, sizeof(wanted), "%s.%s", table, key != nullptr ? key : "");
    for (size_t pos = 0; next_statement(doc, &pos, &s);) {
        if (s.header) {
            bool same = strcmp(s.name, table) == 0 && s.array == (entry >= 0);
            number   += same && s.array;
            inside    = same && (entry < 0 || number == entry);
            in_array  = s.array;
            snprintf(current, sizeof(current), "%s", s.name);
            if (inside) {
                place.has_table = true;
                place.start     = s.start;
                place.end       = s.end;
            }
            continue;
        }
        if (inside) {
            place.end = s.end;
        }
        char full[520] = {};
        snprintf(full, sizeof(full), "%s%s%s", current, current[0] != '\0' ? "." : "", s.name);
        bool hit = key != nullptr && (inside ? strcmp(s.name, key) == 0
                                             : entry < 0 && !in_array && strcmp(full, wanted) == 0); // general.x = 1 at the top
        if (hit) {
            place.has_key = true;
            place.key     = s;
        }
    }
    return place;
}

// `value` is TOML; nullptr removes the line
static void set_key(Doc *doc, const char *table, int entry, const char *key, const char *value) {
    Place       place = find_place(doc, table, entry, key);
    const char *eol   = line_break(doc);
    if (place.has_key) {
        if (value != nullptr) {
            splice(doc, place.key.value, place.key.value_end, value);
        } else {
            splice(doc, place.key.start, place.key.end, "");
        }
        return;
    }
    if (value == nullptr) {
        return;
    }
    size_t at     = place.has_table ? place.end : doc->len;
    size_t cap    = strlen(value) + strlen(table) + strlen(key) + 32;
    char  *line   = malloc(cap);
    bool   broken = at > 0 && doc->text[at - 1] != '\n'; // The last line has no end
    if (line == nullptr) {
        return; // Noticed by save(), which looks for the value
    }
    if (place.has_table) {
        snprintf(line, cap, "%s%s = %s%s", broken ? eol : "", key, value, eol);
    } else {
        snprintf(line, cap, "%s%s[%s]%s%s = %s%s", broken ? eol : "", at > 0 ? eol : "", table, eol, key, value, eol);
    }
    splice(doc, at, at, line);
    free(line);
}

static void remove_entry(Doc *doc, const char *table, int entry) {
    Place place = find_place(doc, table, entry, nullptr);
    if (!place.has_table) {
        return;
    }
    size_t end = place.end;
    if (end < doc->len && doc->text[end] == '\n') { // With the empty line after it
        end++;
    } else if (end + 1 < doc->len && doc->text[end] == '\r' && doc->text[end + 1] == '\n') {
        end += 2;
    }
    size_t start = place.start;
    if (end == doc->len && start > 1 && doc->text[start - 1] == '\n') { // At the end of the file, with the one before it
        if (doc->text[start - 2] == '\n') {
            start--;
        } else if (start > 2 && doc->text[start - 2] == '\r' && doc->text[start - 3] == '\n') {
            start -= 2;
        }
    }
    splice(doc, start, end, "");
}

static bool load(Doc *doc, char *err_buf, size_t err_cap) {
    *doc = (Doc){ .text = malloc(MAX_FILE + MAX_GROW) };
    FILE *fp = doc->text != nullptr ? _wfopen(config_get_path(), L"rb") : nullptr;
    if (fp == nullptr) {
        return fail(err_buf, err_cap, "Could not open wmstack.toml.");
    }
    doc->len      = fread(doc->text, 1, MAX_FILE, fp);
    bool complete = !ferror(fp) && fgetc(fp) == EOF;
    fclose(fp);
    if (!complete) {
        return fail(err_buf, err_cap, "Could not read wmstack.toml.");
    }
    doc->text[doc->len] = '\0';
    toml_result_t parsed = toml_parse(doc->text, (int)doc->len);
    bool          ok     = parsed.ok;
    if (!ok) {
        char message[300] = {};
        snprintf(message, sizeof(message), "Not saved, because wmstack.toml has an error: %s", parsed.errmsg);
        fail(err_buf, err_cap, message);
    }
    toml_free(parsed);
    return ok;
}

static int array_size(toml_datum_t root, const char *name) {
    toml_datum_t array = toml_get(root, name);
    return array.type == TOML_ARRAY ? array.u.arr.size : 0;
}

// Writes the text if it is still valid and contains what it should: `path`, or `count` entries of `array`
static bool save(const Doc *doc, const char *path, const char *array, int count, char *err_buf, size_t err_cap) {
    toml_result_t parsed = toml_parse(doc->text, (int)doc->len);
    bool ok = parsed.ok && (path == nullptr || toml_seek(parsed.toptab, path).type != TOML_UNKNOWN) &&
              (array == nullptr || array_size(parsed.toptab, array) == count);
    toml_free(parsed);
    if (!ok) {
        return fail(err_buf, err_cap, "wmstack.toml is written in a way that Settings cannot change. Edit the file instead.");
    }
    // In place and not through another file, so that a link to the file stays one
    HANDLE file = INVALID_HANDLE_VALUE;
    for (int tries = 0; tries < 15; tries++) { // Antivirus and editors keep a file that has just changed open for a moment
        file = CreateFileW(config_get_path(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE || GetLastError() != ERROR_SHARING_VIOLATION) {
            break;
        }
        Sleep(20);
    }
    DWORD  written = 0;
    bool   wrote   = file != INVALID_HANDLE_VALUE && WriteFile(file, doc->text, (DWORD)doc->len, &written, nullptr) &&
                 written == doc->len && SetEndOfFile(file);
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
    return wrote || fail(err_buf, err_cap, "Could not write to wmstack.toml. It may be read-only or open in another program.");
}

static bool set_path(const char *path, const char *toml, char *err_buf, size_t err_cap) {
    char table[64] = {};
    snprintf(table, sizeof(table), "%s", path);
    char *dot = strchr(table, '.');
    *dot = '\0';
    Doc  doc = {};
    bool ok  = load(&doc, err_buf, err_cap);
    if (ok) {
        set_key(&doc, table, -1, dot + 1, toml);
        ok = save(&doc, path, nullptr, 0, err_buf, err_cap);
    }
    free(doc.text);
    return ok;
}

bool config_edit_set(const char *path, const char *text, char *err_buf, size_t err_cap) {
    char toml[512] = {};
    return config_value_toml(path, text, toml, sizeof(toml), err_buf, err_cap) && set_path(path, toml, err_buf, err_cap);
}

bool config_edit_set_shortcut(HotkeyAction action, KeyChord chord, char *err_buf, size_t err_cap) {
    char text[64] = {}, toml[96] = {}, path[96] = {};
    if (!config_format_keychord(chord, text, sizeof(text))) {
        return fail(err_buf, err_cap, "This key cannot be used in a shortcut.");
    }
    config_quote(text, toml, sizeof(toml));
    snprintf(path, sizeof(path), "keybindings.%s", config_action_name(action));
    return set_path(path, toml, err_buf, err_cap);
}

static void quote_wide(const wchar_t *text, char *out, size_t cap) {
    char utf8[CONFIG_EXCLUSION_LEN * 4] = {};
    WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof(utf8) - 1, nullptr, nullptr);
    config_quote(utf8, out, cap);
}

bool config_edit_set_list(const char *path, wchar_t (*items)[CONFIG_EXCLUSION_LEN], size_t count, char *err_buf, size_t err_cap) {
    constexpr size_t ITEM = CONFIG_EXCLUSION_LEN * 8;
    if (count > CONFIG_MAX_EXCLUSIONS) {
        return fail(err_buf, err_cap, "A list can have up to 64 entries.");
    }
    char *toml = malloc(ITEM * (CONFIG_MAX_EXCLUSIONS + 1));
    if (toml == nullptr) {
        return fail(err_buf, err_cap, "Out of memory.");
    }
    size_t used = (size_t)sprintf(toml, "[");
    for (size_t i = 0; i < count; i++) {
        char item[ITEM - 8] = {};
        quote_wide(items[i], item, sizeof(item));
        used += (size_t)sprintf(toml + used, "%s%s", i > 0 ? ", " : "", item);
    }
    sprintf(toml + used, "]");
    bool ok = set_path(path, toml, err_buf, err_cap);
    free(toml);
    return ok;
}

static bool same_rule(const ConfigRule *a, const ConfigRule *b) {
    return a->entry == b->entry && wcscmp(a->process, b->process) == 0 && wcscmp(a->window_class, b->window_class) == 0 &&
           wcscmp(a->title, b->title) == 0 && a->zone == b->zone && a->monitor == b->monitor &&
           strcmp(a->layout, b->layout) == 0 && a->has_float == b->has_float && a->float_window == b->float_window &&
           a->has_hide_title_bar == b->has_hide_title_bar && a->hide_title_bar == b->hide_title_bar;
}

static const char *const CHANGED = "wmstack.toml has just been changed elsewhere. Try again.";

bool config_edit_rule(const ConfigRule *was, const ConfigRule *now, char *err_buf, size_t err_cap) {
    if (now != nullptr && now->process[0] == L'\0' && now->window_class[0] == L'\0' && now->title[0] == L'\0') {
        return fail(err_buf, err_cap, "A rule needs a program, window class or title.");
    }
    static WMStackConfig fresh; // Large; only the main thread edits
    if (!config_load(config_get_path(), &fresh, err_buf, err_cap)) {
        return false;
    }
    bool found = was == nullptr;
    for (size_t i = 0; was != nullptr && i < fresh.rule_count; i++) {
        found |= same_rule(&fresh.rules[i], was);
    }
    if (!found) {
        return fail(err_buf, err_cap, CHANGED);
    }
    if (was == nullptr && fresh.rule_count >= CONFIG_MAX_RULES) {
        return fail(err_buf, err_cap, "There can be up to 64 rules.");
    }
    Doc doc = {};
    if (!load(&doc, err_buf, err_cap)) {
        free(doc.text);
        return false;
    }
    toml_result_t parsed = toml_parse(doc.text, (int)doc.len);
    int           before = array_size(parsed.toptab, "rules");
    toml_free(parsed);
    int entry = was != nullptr ? was->entry : before;
    if (now == nullptr) {
        remove_entry(&doc, "rules", entry);
    } else {
        if (was == nullptr) {
            char        header[32] = {};
            const char *eol        = line_break(&doc);
            bool        broken     = doc.len > 0 && doc.text[doc.len - 1] != '\n';
            bool        spaced     = doc.len == 0 || (doc.len > 1 && doc.text[doc.len - 1] == '\n' &&
                                       (doc.text[doc.len - 2] == '\n' ||
                                        (doc.len > 2 && doc.text[doc.len - 2] == '\r' && doc.text[doc.len - 3] == '\n')));
            snprintf(header, sizeof(header), "%s%s[[rules]]%s", broken ? eol : "", spaced ? "" : eol, eol);
            splice(&doc, doc.len, doc.len, header);
        }
        char text[CONFIG_EXCLUSION_LEN * 8] = {};
        const struct { const char *key; const wchar_t *value; } texts[] = {
            { "process", now->process }, { "class", now->window_class }, { "title", now->title },
        };
        for (size_t i = 0; i < 3; i++) {
            quote_wide(texts[i].value, text, sizeof(text));
            set_key(&doc, "rules", entry, texts[i].key, texts[i].value[0] != L'\0' ? text : nullptr);
        }
        snprintf(text, sizeof(text), "%d", now->zone);
        set_key(&doc, "rules", entry, "zone", now->zone > 0 ? text : nullptr);
        snprintf(text, sizeof(text), "%d", now->monitor);
        set_key(&doc, "rules", entry, "monitor", now->monitor > 0 ? text : nullptr);
        config_quote(now->layout, text, sizeof(text));
        set_key(&doc, "rules", entry, "layout", now->layout[0] != '\0' ? text : nullptr);
        set_key(&doc, "rules", entry, "float", !now->has_float ? nullptr : now->float_window ? "true" : "false");
        set_key(&doc, "rules", entry, "hide_title_bar",
                !now->has_hide_title_bar ? nullptr : now->hide_title_bar ? "true" : "false");
    }
    bool ok = save(&doc, nullptr, "rules", before + (was == nullptr) - (now == nullptr), err_buf, err_cap);
    free(doc.text);
    return ok;
}

bool config_edit_remove_layout(const ConfigCustomLayout *layout, char *err_buf, size_t err_cap) {
    static WMStackConfig fresh;
    if (!config_load(config_get_path(), &fresh, err_buf, err_cap)) {
        return false;
    }
    bool found = false;
    for (size_t i = 0; i < fresh.custom_layout_count; i++) {
        found |= fresh.custom_layouts[i].entry == layout->entry && wcscmp(fresh.custom_layouts[i].name, layout->name) == 0;
    }
    if (!found) {
        return fail(err_buf, err_cap, CHANGED);
    }
    Doc doc = {};
    if (!load(&doc, err_buf, err_cap)) {
        free(doc.text);
        return false;
    }
    toml_result_t parsed = toml_parse(doc.text, (int)doc.len);
    int           before = array_size(parsed.toptab, "layouts");
    toml_free(parsed);
    wchar_t chosen[64] = {};
    MultiByteToWideChar(CP_UTF8, 0, fresh.default_layout, -1, chosen, 63);
    if (_wcsicmp(chosen, layout->name) == 0) {
        set_key(&doc, "general", -1, "default_layout", "\"split_50_50\"");
    }
    remove_entry(&doc, "layouts", layout->entry);
    bool ok = save(&doc, nullptr, "layouts", before - 1, err_buf, err_cap);
    free(doc.text);
    return ok;
}
