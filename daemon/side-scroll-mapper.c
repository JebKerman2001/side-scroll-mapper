#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <glib.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define BUS_NAME "org.sidescrollmapper.Daemon"
#define OBJECT_PATH "/org/sidescrollmapper/Daemon"
#define INTERFACE_NAME "org.sidescrollmapper.Daemon"
#define VIRTUAL_MOUSE_NAME "Side Scroll Virtual Mouse"
#define VIRTUAL_KEY_NAME "Side Scroll Virtual Keyboard"

/* -------------------------------------------------------------------------
 * Minimal recursive-descent JSON parser
 * ------------------------------------------------------------------------- */

typedef enum {
    J_NULL,
    J_BOOL,
    J_NUM,
    J_STR,
    J_ARR,
    J_OBJ
} JsonType;

typedef struct JsonVal JsonVal;

typedef struct {
    char *key;
    JsonVal *val;
} JsonEntry;

struct JsonVal {
    JsonType type;
    bool b;
    double num;
    char *str;
    JsonVal **arr;
    size_t arr_len;
    JsonEntry *obj;
    size_t obj_len;
};

static void json_free(JsonVal *v) {
    if (!v) return;
    if (v->type == J_STR) {
        free(v->str);
    } else if (v->type == J_ARR) {
        for (size_t i = 0; i < v->arr_len; i++) json_free(v->arr[i]);
        free(v->arr);
    } else if (v->type == J_OBJ) {
        for (size_t i = 0; i < v->obj_len; i++) {
            free(v->obj[i].key);
            json_free(v->obj[i].val);
        }
        free(v->obj);
    }
    free(v);
}

static const char *skip_ws(const char *p) {
    while (*p && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

static char *parse_json_str_raw(const char **pp) {
    const char *p = *pp;
    if (*p != '"') return NULL;
    p++;
    GString *sb = g_string_new(NULL);
    while (*p && *p != '"') {
        if (*p == '\\') {
            p++;
            if (!*p) break;
            switch (*p) {
                case '"':  g_string_append_c(sb, '"'); break;
                case '\\': g_string_append_c(sb, '\\'); break;
                case '/':  g_string_append_c(sb, '/'); break;
                case 'b':  g_string_append_c(sb, '\b'); break;
                case 'f':  g_string_append_c(sb, '\f'); break;
                case 'n':  g_string_append_c(sb, '\n'); break;
                case 'r':  g_string_append_c(sb, '\r'); break;
                case 't':  g_string_append_c(sb, '\t'); break;
                case 'u': {
                    unsigned int cp = 0;
                    if (sscanf(p + 1, "%4x", &cp) == 1) {
                        g_string_append_unichar(sb, (gunichar)cp);
                        p += 4;
                    }
                    break;
                }
                default: g_string_append_c(sb, *p); break;
            }
        } else {
            g_string_append_c(sb, *p);
        }
        p++;
    }
    if (*p == '"') p++;
    *pp = p;
    return g_string_free(sb, FALSE);
}

static JsonVal *parse_json_val(const char **pp);

static JsonVal *parse_json_val(const char **pp) {
    const char *p = skip_ws(*pp);
    if (!*p) return NULL;

    JsonVal *v = calloc(1, sizeof(JsonVal));
    if (*p == 'n' && strncmp(p, "null", 4) == 0) {
        v->type = J_NULL;
        *pp = p + 4;
        return v;
    }
    if (*p == 't' && strncmp(p, "true", 4) == 0) {
        v->type = J_BOOL;
        v->b = true;
        *pp = p + 4;
        return v;
    }
    if (*p == 'f' && strncmp(p, "false", 5) == 0) {
        v->type = J_BOOL;
        v->b = false;
        *pp = p + 5;
        return v;
    }
    if (*p == '"') {
        v->type = J_STR;
        v->str = parse_json_str_raw(&p);
        *pp = p;
        return v;
    }
    if (*p == '-' || isdigit((unsigned char)*p)) {
        char *end = NULL;
        v->type = J_NUM;
        v->num = strtod(p, &end);
        *pp = end;
        return v;
    }
    if (*p == '[') {
        v->type = J_ARR;
        p = skip_ws(p + 1);
        size_t cap = 0;
        while (*p && *p != ']') {
            JsonVal *elem = parse_json_val(&p);
            if (!elem) break;
            if (v->arr_len == cap) {
                cap = cap ? cap * 2 : 8;
                v->arr = realloc(v->arr, cap * sizeof(JsonVal *));
            }
            v->arr[v->arr_len++] = elem;
            p = skip_ws(p);
            if (*p == ',') p = skip_ws(p + 1);
        }
        if (*p == ']') p++;
        *pp = p;
        return v;
    }
    if (*p == '{') {
        v->type = J_OBJ;
        p = skip_ws(p + 1);
        size_t cap = 0;
        while (*p && *p != '}') {
            char *key = parse_json_str_raw(&p);
            if (!key) break;
            p = skip_ws(p);
            if (*p == ':') p++;
            JsonVal *val = parse_json_val(&p);
            if (!val) {
                free(key);
                break;
            }
            if (v->obj_len == cap) {
                cap = cap ? cap * 2 : 8;
                v->obj = realloc(v->obj, cap * sizeof(JsonEntry));
            }
            v->obj[v->obj_len].key = key;
            v->obj[v->obj_len].val = val;
            v->obj_len++;
            p = skip_ws(p);
            if (*p == ',') p = skip_ws(p + 1);
        }
        if (*p == '}') p++;
        *pp = p;
        return v;
    }

    free(v);
    return NULL;
}

static const JsonVal *obj_get(const JsonVal *obj, const char *key) {
    if (!obj || obj->type != J_OBJ) return NULL;
    for (size_t i = 0; i < obj->obj_len; i++) {
        if (strcmp(obj->obj[i].key, key) == 0) return obj->obj[i].val;
    }
    return NULL;
}

static const char *obj_str(const JsonVal *obj, const char *key, const char *def) {
    const JsonVal *v = obj_get(obj, key);
    return (v && v->type == J_STR && v->str) ? v->str : def;
}

static bool obj_bool(const JsonVal *obj, const char *key, bool def) {
    const JsonVal *v = obj_get(obj, key);
    return (v && v->type == J_BOOL) ? v->b : def;
}

static int obj_int(const JsonVal *obj, const char *key, int def) {
    const JsonVal *v = obj_get(obj, key);
    return (v && v->type == J_NUM) ? (int)v->num : def;
}

/* -------------------------------------------------------------------------
 * Key mapping table
 * ------------------------------------------------------------------------- */

typedef struct {
    const char *name;
    uint16_t code;
} KeyEntry;

static const KeyEntry KEY_MAP[] = {
    {"KEY_LEFTALT", KEY_LEFTALT},
    {"KEY_LEFTCTRL", KEY_LEFTCTRL},
    {"KEY_LEFTSHIFT", KEY_LEFTSHIFT},
    {"KEY_LEFTMETA", KEY_LEFTMETA},
    {"KEY_RIGHTALT", KEY_RIGHTALT},
    {"KEY_RIGHTCTRL", KEY_RIGHTCTRL},
    {"KEY_RIGHTSHIFT", KEY_RIGHTSHIFT},
    {"KEY_PAGEUP", KEY_PAGEUP},
    {"KEY_PAGEDOWN", KEY_PAGEDOWN},
    {"KEY_HOME", KEY_HOME},
    {"KEY_END", KEY_END},
    {"KEY_LEFT", KEY_LEFT},
    {"KEY_RIGHT", KEY_RIGHT},
    {"KEY_UP", KEY_UP},
    {"KEY_DOWN", KEY_DOWN},
    {"KEY_TAB", KEY_TAB},
    {"KEY_LEFTBRACE", KEY_LEFTBRACE},
    {"KEY_RIGHTBRACE", KEY_RIGHTBRACE},
    {"KEY_MINUS", KEY_MINUS},
    {"KEY_EQUAL", KEY_EQUAL},
    {"KEY_PREVIOUSSONG", KEY_PREVIOUSSONG},
    {"KEY_NEXTSONG", KEY_NEXTSONG},
    {"KEY_VOLUMEDOWN", KEY_VOLUMEDOWN},
    {"KEY_VOLUMEUP", KEY_VOLUMEUP},
    {"KEY_MUTE", KEY_MUTE},
    {"KEY_PLAYPAUSE", KEY_PLAYPAUSE},
    {"KEY_INSERT", KEY_INSERT},
    {"KEY_DELETE", KEY_DELETE},
    {"KEY_BACKSPACE", KEY_BACKSPACE},
    {"KEY_ENTER", KEY_ENTER},
    {"KEY_SPACE", KEY_SPACE},
    {"KEY_ESC", KEY_ESC},
    {"KEY_COMMA", KEY_COMMA},
    {"KEY_DOT", KEY_DOT},
    {"KEY_SLASH", KEY_SLASH},
    {"KEY_SEMICOLON", KEY_SEMICOLON},
    {"KEY_APOSTROPHE", KEY_APOSTROPHE},
    {"KEY_BACKSLASH", KEY_BACKSLASH},
    {"KEY_GRAVE", KEY_GRAVE},
    {"KEY_F1", KEY_F1}, {"KEY_F2", KEY_F2}, {"KEY_F3", KEY_F3}, {"KEY_F4", KEY_F4},
    {"KEY_F5", KEY_F5}, {"KEY_F6", KEY_F6}, {"KEY_F7", KEY_F7}, {"KEY_F8", KEY_F8},
    {"KEY_F9", KEY_F9}, {"KEY_F10", KEY_F10}, {"KEY_F11", KEY_F11}, {"KEY_F12", KEY_F12},
    {"KEY_0", KEY_0}, {"KEY_1", KEY_1}, {"KEY_2", KEY_2}, {"KEY_3", KEY_3}, {"KEY_4", KEY_4},
    {"KEY_5", KEY_5}, {"KEY_6", KEY_6}, {"KEY_7", KEY_7}, {"KEY_8", KEY_8}, {"KEY_9", KEY_9},
    {"KEY_A", KEY_A}, {"KEY_B", KEY_B}, {"KEY_C", KEY_C}, {"KEY_D", KEY_D}, {"KEY_E", KEY_E},
    {"KEY_F", KEY_F}, {"KEY_G", KEY_G}, {"KEY_H", KEY_H}, {"KEY_I", KEY_I}, {"KEY_J", KEY_J},
    {"KEY_K", KEY_K}, {"KEY_L", KEY_L}, {"KEY_M", KEY_M}, {"KEY_N", KEY_N}, {"KEY_O", KEY_O},
    {"KEY_P", KEY_P}, {"KEY_Q", KEY_Q}, {"KEY_R", KEY_R}, {"KEY_S", KEY_S}, {"KEY_T", KEY_T},
    {"KEY_U", KEY_U}, {"KEY_V", KEY_V}, {"KEY_W", KEY_W}, {"KEY_X", KEY_X}, {"KEY_Y", KEY_Y},
    {"KEY_Z", KEY_Z},
    {"KEY_CTRL", KEY_LEFTCTRL},
    {"KEY_CONTROL", KEY_LEFTCTRL},
    {"KEY_ALT", KEY_LEFTALT},
    {"KEY_SHIFT", KEY_LEFTSHIFT},
    {"KEY_META", KEY_LEFTMETA},
    {"KEY_SUPER", KEY_LEFTMETA},
    {"KEY_WIN", KEY_LEFTMETA},
    {"KEY_INS", KEY_INSERT},
    {"KEY_DEL", KEY_DELETE},
    {"KEY_PGUP", KEY_PAGEUP},
    {"KEY_PGDN", KEY_PAGEDOWN},
    {"KEY_PGDOWN", KEY_PAGEDOWN},
    {"KEY_RETURN", KEY_ENTER},
    {"KEY_ESCAPE", KEY_ESC},
    {"KEY_VOLUMEMUTE", KEY_MUTE},
    {"KEY_MEDIAPLAY", KEY_PLAYPAUSE},
    {"KEY_MEDIATOGGLEPLAYPAUSE", KEY_PLAYPAUSE},
    {"KEY_BACKTAB", KEY_TAB},
};

static uint16_t lookup_keycode(const char *raw) {
    if (!raw || !*raw) return 0;
    char buf[64];
    size_t len = strlen(raw);
    if (len >= sizeof(buf) - 5) return 0;

    size_t idx = 0;
    if (strncasecmp(raw, "KEY_", 4) != 0) {
        memcpy(buf, "KEY_", 4);
        idx = 4;
    }
    for (size_t i = 0; i < len && idx < sizeof(buf) - 1; i++) {
        if (raw[i] == ' ' || raw[i] == '/') continue;
        buf[idx++] = (char)toupper((unsigned char)raw[i]);
    }
    buf[idx] = '\0';

    for (size_t i = 0; i < sizeof(KEY_MAP) / sizeof(KEY_MAP[0]); i++) {
        if (strcmp(buf, KEY_MAP[i].name) == 0) return KEY_MAP[i].code;
    }
    return 0;
}

static size_t parse_key_combo(const char *spec, uint16_t *out, size_t max_out) {
    if (!spec || !*spec) return 0;
    char *copy = strdup(spec);
    size_t count = 0;
    char *saveptr = NULL;
    for (char *tok = strtok_r(copy, "+", &saveptr); tok; tok = strtok_r(NULL, "+", &saveptr)) {
        while (*tok && isspace((unsigned char)*tok)) tok++;
        size_t tlen = strlen(tok);
        while (tlen > 0 && isspace((unsigned char)tok[tlen - 1])) tok[--tlen] = '\0';
        uint16_t code = lookup_keycode(tok);
        if (code != 0 && count < max_out) {
            out[count++] = code;
        }
    }
    free(copy);
    return count;
}

/* -------------------------------------------------------------------------
 * Configuration & rule matching
 * ------------------------------------------------------------------------- */

typedef enum {
    ACT_FAST_SCROLL,
    ACT_PASSTHROUGH,
    ACT_MODIFIER_WHEEL,
    ACT_KEYS,
    ACT_DEFAULT
} ScrollAction;

typedef enum {
    BTN_PASSTHROUGH,
    BTN_KEY,
    BTN_DISABLED,
    BTN_DEFAULT
} ButtonAction;

typedef struct {
    char *name;
    char **classes;
    size_t classes_len;
    char **titles;
    size_t titles_len;
    ScrollAction action;
    uint16_t modifier;
    bool invert;
    int multiplier;
    int delay_ms;
    int hold_ms;
    char *key_left;
    char *key_right;
    ButtonAction btn_side_action;
    char *btn_side_key;
    ButtonAction btn_extra_action;
    char *btn_extra_key;
} AppRule;

typedef struct {
    char *path;
    time_t mtime_sec;
    long mtime_nsec;
    bool has_vendor;
    uint16_t vendor_id;
    bool has_product;
    uint16_t product_id;
    int fast_scroll_multiplier;
    bool invert_fast_scroll;
    ButtonAction default_btn_side_action;
    char *default_btn_side_key;
    ButtonAction default_btn_extra_action;
    char *default_btn_extra_key;
    AppRule *rules;
    size_t rules_len;
    char **pass_classes;
    size_t pass_classes_len;
    char **pass_titles;
    size_t pass_titles_len;
} Config;

static ScrollAction parse_scroll_action(const char *s) {
    if (strcmp(s, "passthrough") == 0) return ACT_PASSTHROUGH;
    if (strcmp(s, "modifier_wheel") == 0) return ACT_MODIFIER_WHEEL;
    if (strcmp(s, "keys") == 0) return ACT_KEYS;
    if (strcmp(s, "default") == 0) return ACT_DEFAULT;
    return ACT_FAST_SCROLL;
}

static const char *scroll_action_name(ScrollAction a) {
    switch (a) {
        case ACT_PASSTHROUGH: return "passthrough";
        case ACT_MODIFIER_WHEEL: return "modifier_wheel";
        case ACT_KEYS: return "keys";
        case ACT_DEFAULT: return "default";
        default: return "fast_scroll";
    }
}

static ButtonAction parse_btn_action(const char *s, ButtonAction fallback) {
    if (strcmp(s, "passthrough") == 0) return BTN_PASSTHROUGH;
    if (strcmp(s, "key") == 0) return BTN_KEY;
    if (strcmp(s, "disabled") == 0) return BTN_DISABLED;
    if (strcmp(s, "default") == 0) return BTN_DEFAULT;
    return fallback;
}

static void free_str_arr(char **arr, size_t len) {
    for (size_t i = 0; i < len; i++) free(arr[i]);
    free(arr);
}

static void copy_str_arr(const JsonVal *arr, char ***out, size_t *out_len) {
    *out = NULL;
    *out_len = 0;
    if (!arr || arr->type != J_ARR || arr->arr_len == 0) return;
    *out = calloc(arr->arr_len, sizeof(char *));
    for (size_t i = 0; i < arr->arr_len; i++) {
        if (arr->arr[i]->type == J_STR && arr->arr[i]->str && arr->arr[i]->str[0]) {
            (*out)[(*out_len)++] = g_ascii_strdown(arr->arr[i]->str, -1);
        }
    }
}

static void config_clear_data(Config *cfg) {
    free(cfg->default_btn_side_key);
    cfg->default_btn_side_key = NULL;
    free(cfg->default_btn_extra_key);
    cfg->default_btn_extra_key = NULL;
    for (size_t i = 0; i < cfg->rules_len; i++) {
        free(cfg->rules[i].name);
        free_str_arr(cfg->rules[i].classes, cfg->rules[i].classes_len);
        free_str_arr(cfg->rules[i].titles, cfg->rules[i].titles_len);
        free(cfg->rules[i].key_left);
        free(cfg->rules[i].key_right);
        free(cfg->rules[i].btn_side_key);
        free(cfg->rules[i].btn_extra_key);
    }
    free(cfg->rules);
    cfg->rules = NULL;
    cfg->rules_len = 0;
    free_str_arr(cfg->pass_classes, cfg->pass_classes_len);
    cfg->pass_classes = NULL;
    cfg->pass_classes_len = 0;
    free_str_arr(cfg->pass_titles, cfg->pass_titles_len);
    cfg->pass_titles = NULL;
    cfg->pass_titles_len = 0;
}

static void config_reload(Config *cfg, bool force) {
    struct stat st;
    if (stat(cfg->path, &st) != 0) {
        if (force) g_warning("Config not found at %s; using defaults", cfg->path);
        return;
    }
    if (!force && st.st_mtim.tv_sec == cfg->mtime_sec && st.st_mtim.tv_nsec == cfg->mtime_nsec) {
        return;
    }

    gchar *contents = NULL;
    gsize len = 0;
    GError *err = NULL;
    if (!g_file_get_contents(cfg->path, &contents, &len, &err)) {
        g_warning("Failed to read %s: %s", cfg->path, err ? err->message : "unknown");
        if (err) g_error_free(err);
        return;
    }

    const char *p = contents;
    JsonVal *root = parse_json_val(&p);
    g_free(contents);

    if (!root || root->type != J_OBJ) {
        g_warning("Invalid JSON in %s", cfg->path);
        json_free(root);
        return;
    }

    config_clear_data(cfg);
    cfg->mtime_sec = st.st_mtim.tv_sec;
    cfg->mtime_nsec = st.st_mtim.tv_nsec;

    const char *ven = obj_str(root, "device_vendor", "");
    cfg->has_vendor = (ven[0] != '\0');
    cfg->vendor_id = cfg->has_vendor ? (uint16_t)strtoul(ven, NULL, 16) : 0;

    const char *prod = obj_str(root, "device_product", "");
    cfg->has_product = (prod[0] != '\0');
    cfg->product_id = cfg->has_product ? (uint16_t)strtoul(prod, NULL, 16) : 0;

    cfg->fast_scroll_multiplier = obj_int(root, "fast_scroll_multiplier", 10);
    cfg->invert_fast_scroll = obj_bool(root, "invert_fast_scroll", false);
    cfg->default_btn_side_action = parse_btn_action(
        obj_str(root, "default_btn_side_action", "passthrough"), BTN_PASSTHROUGH);
    if (cfg->default_btn_side_action == BTN_DEFAULT) cfg->default_btn_side_action = BTN_PASSTHROUGH;
    cfg->default_btn_side_key = strdup(obj_str(root, "default_btn_side_key", ""));
    cfg->default_btn_extra_action = parse_btn_action(
        obj_str(root, "default_btn_extra_action", "passthrough"), BTN_PASSTHROUGH);
    if (cfg->default_btn_extra_action == BTN_DEFAULT) cfg->default_btn_extra_action = BTN_PASSTHROUGH;
    cfg->default_btn_extra_key = strdup(obj_str(root, "default_btn_extra_key", ""));

    const JsonVal *rules_val = obj_get(root, "app_rules");
    if (rules_val && rules_val->type == J_ARR && rules_val->arr_len > 0) {
        cfg->rules = calloc(rules_val->arr_len, sizeof(AppRule));
        for (size_t i = 0; i < rules_val->arr_len; i++) {
            const JsonVal *r = rules_val->arr[i];
            if (r->type != J_OBJ) continue;
            AppRule *dst = &cfg->rules[cfg->rules_len++];
            dst->name = strdup(obj_str(r, "name", ""));
            copy_str_arr(obj_get(r, "classes"), &dst->classes, &dst->classes_len);
            copy_str_arr(obj_get(r, "titles"), &dst->titles, &dst->titles_len);
            dst->action = parse_scroll_action(obj_str(r, "action", "fast_scroll"));
            uint16_t mod = lookup_keycode(obj_str(r, "modifier", "KEY_LEFTALT"));
            dst->modifier = mod ? mod : KEY_LEFTALT;
            dst->invert = obj_bool(r, "invert", false);
            dst->multiplier = obj_int(r, "multiplier", 10);
            dst->delay_ms = obj_int(r, "delay_ms", 20);
            dst->hold_ms = obj_int(r, "hold_ms", 80);
            dst->key_left = strdup(obj_str(r, "key_left", ""));
            dst->key_right = strdup(obj_str(r, "key_right", ""));
            dst->btn_side_action = parse_btn_action(obj_str(r, "btn_side_action", "default"), BTN_DEFAULT);
            dst->btn_side_key = strdup(obj_str(r, "btn_side_key", ""));
            dst->btn_extra_action = parse_btn_action(obj_str(r, "btn_extra_action", "default"), BTN_DEFAULT);
            dst->btn_extra_key = strdup(obj_str(r, "btn_extra_key", ""));
        }
    }

    copy_str_arr(obj_get(root, "passthrough_classes"), &cfg->pass_classes, &cfg->pass_classes_len);
    copy_str_arr(obj_get(root, "passthrough_titles"), &cfg->pass_titles, &cfg->pass_titles_len);

    json_free(root);
    g_message("Loaded config from %s (%zu profiles)", cfg->path, cfg->rules_len);
}

typedef struct {
    char name[128];
    ScrollAction action;
    uint16_t modifier;
    bool invert;
    int multiplier;
    int delay_ms;
    int hold_ms;
    const char *key_left;
    const char *key_right;
    ButtonAction btn_side_action;
    const char *btn_side_key;
    ButtonAction btn_extra_action;
    const char *btn_extra_key;
} EffectiveRule;

static bool any_substr(char **pats, size_t len, const char *haystack) {
    for (size_t i = 0; i < len; i++) {
        if (pats[i][0] && strstr(haystack, pats[i]) != NULL) return true;
    }
    return false;
}

static EffectiveRule resolve_rule(const Config *cfg, const char *cls, const char *name, const char *caption) {
    gchar *cls_low = g_ascii_strdown(cls ? cls : "", -1);
    gchar *name_low = g_ascii_strdown(name ? name : "", -1);
    gchar *hay_class = g_strdup_printf("%s %s", cls_low, name_low);
    gchar *hay_title = g_ascii_strdown(caption ? caption : "", -1);

    bool is_pass = any_substr(cfg->pass_classes, cfg->pass_classes_len, hay_class) ||
                   any_substr(cfg->pass_titles, cfg->pass_titles_len, hay_title);

    EffectiveRule eff = {0};
    snprintf(eff.name, sizeof(eff.name), "%s", is_pass ? "Passthrough" : "Default");
    eff.action = is_pass ? ACT_PASSTHROUGH : ACT_FAST_SCROLL;
    eff.modifier = KEY_LEFTALT;
    eff.invert = is_pass ? false : cfg->invert_fast_scroll;
    eff.multiplier = cfg->fast_scroll_multiplier;
    eff.delay_ms = 20;
    eff.hold_ms = 80;
    eff.key_left = "";
    eff.key_right = "";
    eff.btn_side_action = cfg->default_btn_side_action;
    eff.btn_side_key = cfg->default_btn_side_key ? cfg->default_btn_side_key : "";
    eff.btn_extra_action = cfg->default_btn_extra_action;
    eff.btn_extra_key = cfg->default_btn_extra_key ? cfg->default_btn_extra_key : "";

    for (size_t i = 0; i < cfg->rules_len; i++) {
        const AppRule *r = &cfg->rules[i];
        if (any_substr(r->classes, r->classes_len, hay_class) ||
            any_substr(r->titles, r->titles_len, hay_title)) {
            snprintf(eff.name, sizeof(eff.name), "%s", r->name);
            if (r->action != ACT_DEFAULT) {
                eff.action = r->action;
                eff.modifier = r->modifier;
                eff.invert = r->invert;
                eff.multiplier = r->multiplier;
                eff.delay_ms = r->delay_ms;
                eff.hold_ms = r->hold_ms;
                eff.key_left = r->key_left;
                eff.key_right = r->key_right;
            }
            if (r->btn_side_action != BTN_DEFAULT) {
                eff.btn_side_action = r->btn_side_action;
                eff.btn_side_key = r->btn_side_key;
            }
            if (r->btn_extra_action != BTN_DEFAULT) {
                eff.btn_extra_action = r->btn_extra_action;
                eff.btn_extra_key = r->btn_extra_key;
            }
            break;
        }
    }

    g_free(cls_low);
    g_free(name_low);
    g_free(hay_class);
    g_free(hay_title);
    return eff;
}

/* -------------------------------------------------------------------------
 * Daemon state, evdev + uinput, and GDBus service
 * ------------------------------------------------------------------------- */

typedef struct {
    Config cfg;
    GMainLoop *loop;
    GDBusConnection *conn;
    guint bus_owner_id;
    guint reg_id;

    char *win_cls;
    char *win_name;
    char *win_caption;
    EffectiveRule active;

    int dev_fd;
    char *dev_path;
    int vmouse_fd;
    int vkey_fd;
    guint io_watch_id;
    guint reconnect_timer_id;

    uint16_t held_modifier;
    guint mod_release_timer_id;
    GPtrArray *pending_wheel_timers;

    uint16_t held_side_keys[8];
    size_t held_side_len;
    uint16_t held_extra_keys[8];
    size_t held_extra_len;
} DaemonState;

static void write_ev(int fd, uint16_t type, uint16_t code, int32_t value) {
    struct input_event ev = {0};
    ev.type = type;
    ev.code = code;
    ev.value = value;
    ssize_t unused = write(fd, &ev, sizeof(ev));
    (void)unused;
}

static void write_syn(int fd) {
    write_ev(fd, EV_SYN, SYN_REPORT, 0);
}

static void release_button_keys(DaemonState *st, uint16_t btn_code) {
    uint16_t *arr = (btn_code == BTN_SIDE) ? st->held_side_keys : st->held_extra_keys;
    size_t *len = (btn_code == BTN_SIDE) ? &st->held_side_len : &st->held_extra_len;
    if (*len == 0 || st->vkey_fd < 0) return;
    for (size_t i = *len; i > 0; i--) {
        write_ev(st->vkey_fd, EV_KEY, arr[i - 1], 0);
    }
    write_syn(st->vkey_fd);
    *len = 0;
}

static void release_all_button_keys(DaemonState *st) {
    release_button_keys(st, BTN_SIDE);
    release_button_keys(st, BTN_EXTRA);
}

static void release_modifier(DaemonState *st) {
    for (guint i = 0; i < st->pending_wheel_timers->len; i++) {
        guint tid = GPOINTER_TO_UINT(g_ptr_array_index(st->pending_wheel_timers, i));
        g_source_remove(tid);
    }
    g_ptr_array_set_size(st->pending_wheel_timers, 0);

    if (st->mod_release_timer_id != 0) {
        g_source_remove(st->mod_release_timer_id);
        st->mod_release_timer_id = 0;
    }
    if (st->held_modifier != 0 && st->vkey_fd >= 0) {
        write_ev(st->vkey_fd, EV_KEY, st->held_modifier, 0);
        write_syn(st->vkey_fd);
        st->held_modifier = 0;
    }
}

typedef struct {
    DaemonState *st;
    int32_t val;
    guint timer_id;
} DelayedWheelCtx;

static gboolean on_delayed_wheel(gpointer user_data) {
    DelayedWheelCtx *ctx = user_data;
    DaemonState *st = ctx->st;
    for (guint i = 0; i < st->pending_wheel_timers->len; i++) {
        if (GPOINTER_TO_UINT(g_ptr_array_index(st->pending_wheel_timers, i)) == ctx->timer_id) {
            g_ptr_array_remove_index_fast(st->pending_wheel_timers, i);
            break;
        }
    }
    if (st->vmouse_fd >= 0) {
        write_ev(st->vmouse_fd, EV_REL, REL_WHEEL, ctx->val);
        write_ev(st->vmouse_fd, EV_REL, REL_WHEEL_HI_RES, ctx->val * 120);
        write_syn(st->vmouse_fd);
    }
    free(ctx);
    return G_SOURCE_REMOVE;
}

static gboolean on_release_modifier_timeout(gpointer user_data) {
    DaemonState *st = user_data;
    st->mod_release_timer_id = 0;
    release_modifier(st);
    return G_SOURCE_REMOVE;
}

static void trigger_modifier_wheel(DaemonState *st, uint16_t mod_code, int32_t val, int delay_ms, int hold_ms) {
    if (st->vkey_fd < 0) return;
    if (st->held_modifier != mod_code) {
        release_modifier(st);
        write_ev(st->vkey_fd, EV_KEY, mod_code, 1);
        write_syn(st->vkey_fd);
        st->held_modifier = mod_code;

        DelayedWheelCtx *ctx = malloc(sizeof(DelayedWheelCtx));
        ctx->st = st;
        ctx->val = val;
        ctx->timer_id = g_timeout_add((guint)delay_ms, on_delayed_wheel, ctx);
        g_ptr_array_add(st->pending_wheel_timers, GUINT_TO_POINTER(ctx->timer_id));
    } else if (st->vmouse_fd >= 0) {
        write_ev(st->vmouse_fd, EV_REL, REL_WHEEL, val);
        write_ev(st->vmouse_fd, EV_REL, REL_WHEEL_HI_RES, val * 120);
        write_syn(st->vmouse_fd);
    }

    if (st->mod_release_timer_id != 0) {
        g_source_remove(st->mod_release_timer_id);
    }
    st->mod_release_timer_id = g_timeout_add((guint)hold_ms, on_release_modifier_timeout, st);
}

static void tap_key_combo(DaemonState *st, const char *spec) {
    if (st->vkey_fd < 0) return;
    uint16_t codes[8];
    size_t n = parse_key_combo(spec, codes, 8);
    if (n == 0) return;
    for (size_t i = 0; i < n; i++) write_ev(st->vkey_fd, EV_KEY, codes[i], 1);
    write_syn(st->vkey_fd);
    for (size_t i = n; i > 0; i--) write_ev(st->vkey_fd, EV_KEY, codes[i - 1], 0);
    write_syn(st->vkey_fd);
}

static void handle_side_button(DaemonState *st, const struct input_event *ev) {
    if (ev->value == 2) return;
    ButtonAction act = (ev->code == BTN_SIDE) ? st->active.btn_side_action : st->active.btn_extra_action;
    const char *spec = (ev->code == BTN_SIDE) ? st->active.btn_side_key : st->active.btn_extra_key;

    if (act == BTN_PASSTHROUGH) {
        ssize_t unused = write(st->vmouse_fd, ev, sizeof(*ev));
        (void)unused;
        return;
    }
    if (act == BTN_DISABLED) return;

    if (act == BTN_KEY) {
        if (ev->value == 1) {
            release_button_keys(st, ev->code);
            uint16_t *arr = (ev->code == BTN_SIDE) ? st->held_side_keys : st->held_extra_keys;
            size_t *len = (ev->code == BTN_SIDE) ? &st->held_side_len : &st->held_extra_len;
            *len = parse_key_combo(spec, arr, 8);
            if (*len > 0 && st->vkey_fd >= 0) {
                for (size_t i = 0; i < *len; i++) write_ev(st->vkey_fd, EV_KEY, arr[i], 1);
                write_syn(st->vkey_fd);
            }
        } else if (ev->value == 0) {
            release_button_keys(st, ev->code);
        }
    }
}

static void handle_event(DaemonState *st, const struct input_event *ev) {
    if (st->vmouse_fd < 0) return;

    if (ev->type == EV_KEY && (ev->code == BTN_SIDE || ev->code == BTN_EXTRA)) {
        handle_side_button(st, ev);
        return;
    }

    if (ev->type != EV_REL || (ev->code != REL_HWHEEL && ev->code != REL_HWHEEL_HI_RES)) {
        ssize_t unused = write(st->vmouse_fd, ev, sizeof(*ev));
        (void)unused;
        return;
    }

    if (st->active.action == ACT_PASSTHROUGH) {
        ssize_t unused = write(st->vmouse_fd, ev, sizeof(*ev));
        (void)unused;
        return;
    }

    if (st->active.action == ACT_FAST_SCROLL) {
        int sign = st->active.invert ? -1 : 1;
        uint16_t code = (ev->code == REL_HWHEEL) ? REL_WHEEL : REL_WHEEL_HI_RES;
        write_ev(st->vmouse_fd, EV_REL, code, ev->value * st->active.multiplier * sign);
        return;
    }

    if (ev->code == REL_HWHEEL_HI_RES || ev->value == 0) return;

    if (st->active.action == ACT_MODIFIER_WHEEL) {
        int32_t val = st->active.invert ? -ev->value : ev->value;
        trigger_modifier_wheel(st, st->active.modifier, val, st->active.delay_ms, st->active.hold_ms);
        return;
    }

    if (st->active.action == ACT_KEYS) {
        const char *spec = (ev->value < 0) ? st->active.key_left : st->active.key_right;
        tap_key_combo(st, spec);
    }
}

#define BIT_TEST(arr, bit) (((arr)[(bit) / 8] >> ((bit) % 8)) & 1)

static int create_virtual_keyboard(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) return -1;

    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    for (size_t i = 0; i < sizeof(KEY_MAP) / sizeof(KEY_MAP[0]); i++) {
        ioctl(fd, UI_SET_KEYBIT, KEY_MAP[i].code);
    }

    struct uinput_setup us = {0};
    us.id.bustype = BUS_USB;
    us.id.vendor = 0x1234;
    us.id.product = 0x5679;
    snprintf(us.name, UINPUT_MAX_NAME_SIZE, "%s", VIRTUAL_KEY_NAME);
    if (ioctl(fd, UI_DEV_SETUP, &us) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void copy_evbits(int src_fd, int ufd, unsigned int ev_type, int ui_setbit, int max_code) {
    uint8_t bits[(KEY_MAX / 8) + 1] = {0};
    if (ioctl(src_fd, EVIOCGBIT(ev_type, sizeof(bits)), bits) < 0) return;
    ioctl(ufd, UI_SET_EVBIT, ev_type);
    for (int code = 0; code <= max_code; code++) {
        if (BIT_TEST(bits, code)) {
            ioctl(ufd, ui_setbit, code);
        }
    }
}

static int create_virtual_mouse(int src_fd, const struct input_id *id) {
    int ufd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (ufd < 0) return -1;

    copy_evbits(src_fd, ufd, EV_KEY, UI_SET_KEYBIT, KEY_MAX);
    copy_evbits(src_fd, ufd, EV_REL, UI_SET_RELBIT, REL_MAX);
    copy_evbits(src_fd, ufd, EV_MSC, UI_SET_MSCBIT, MSC_MAX);

    struct uinput_setup us = {0};
    us.id = *id;
    snprintf(us.name, UINPUT_MAX_NAME_SIZE, "%s", VIRTUAL_MOUSE_NAME);
    if (ioctl(ufd, UI_DEV_SETUP, &us) < 0 || ioctl(ufd, UI_DEV_CREATE) < 0) {
        close(ufd);
        return -1;
    }
    return ufd;
}

static void cleanup_mouse(DaemonState *st) {
    release_modifier(st);
    release_all_button_keys(st);
    if (st->io_watch_id != 0) {
        g_source_remove(st->io_watch_id);
        st->io_watch_id = 0;
    }
    if (st->dev_fd >= 0) {
        ioctl(st->dev_fd, EVIOCGRAB, 0);
        close(st->dev_fd);
        st->dev_fd = -1;
    }
    g_free(st->dev_path);
    st->dev_path = NULL;
    if (st->vmouse_fd >= 0) {
        ioctl(st->vmouse_fd, UI_DEV_DESTROY);
        close(st->vmouse_fd);
        st->vmouse_fd = -1;
    }
}

static gboolean try_connect_mouse(gpointer user_data);

static gboolean on_device_io(GIOChannel *src, GIOCondition cond, gpointer user_data) {
    (void)src;
    DaemonState *st = user_data;
    if (cond & (G_IO_HUP | G_IO_ERR)) {
        g_warning("Mouse disconnected; scheduling reconnect");
        cleanup_mouse(st);
        st->reconnect_timer_id = g_timeout_add_seconds(2, try_connect_mouse, st);
        return G_SOURCE_REMOVE;
    }

    struct input_event evs[64];
    for (;;) {
        ssize_t n = read(st->dev_fd, evs, sizeof(evs));
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            g_warning("Mouse read error (%s); scheduling reconnect", strerror(errno));
            cleanup_mouse(st);
            st->reconnect_timer_id = g_timeout_add_seconds(2, try_connect_mouse, st);
            return G_SOURCE_REMOVE;
        }
        size_t count = (size_t)n / sizeof(struct input_event);
        for (size_t i = 0; i < count; i++) {
            handle_event(st, &evs[i]);
        }
    }
    return G_SOURCE_CONTINUE;
}

static gboolean try_connect_mouse(gpointer user_data) {
    DaemonState *st = user_data;
    if (st->dev_fd >= 0) {
        st->reconnect_timer_id = 0;
        return G_SOURCE_REMOVE;
    }

    DIR *dir = opendir("/dev/input");
    if (!dir) goto retry;

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strncmp(ent->d_name, "event", 5) != 0) continue;
        char path[280];
        snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);

        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;

        char name[256] = {0};
        ioctl(fd, EVIOCGNAME(sizeof(name)), name);
        if (strcmp(name, VIRTUAL_MOUSE_NAME) == 0) {
            close(fd);
            continue;
        }

        struct input_id id = {0};
        if (ioctl(fd, EVIOCGID, &id) < 0) {
            close(fd);
            continue;
        }
        if (st->cfg.has_vendor && id.vendor != st->cfg.vendor_id) {
            close(fd);
            continue;
        }
        if (st->cfg.has_product && id.product != st->cfg.product_id) {
            close(fd);
            continue;
        }

        uint8_t relbits[(REL_MAX / 8) + 1] = {0};
        uint8_t keybits[(KEY_MAX / 8) + 1] = {0};
        if (ioctl(fd, EVIOCGBIT(EV_REL, sizeof(relbits)), relbits) < 0 ||
            !BIT_TEST(relbits, REL_X) ||
            !BIT_TEST(relbits, REL_Y) ||
            !BIT_TEST(relbits, REL_WHEEL) ||
            !BIT_TEST(relbits, REL_HWHEEL) ||
            ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) < 0 ||
            !BIT_TEST(keybits, BTN_LEFT)) {
            close(fd);
            continue;
        }

        if (ioctl(fd, EVIOCGRAB, 1) < 0) {
            g_warning("Failed to grab %s: %s", path, strerror(errno));
            close(fd);
            continue;
        }

        int vmouse = create_virtual_mouse(fd, &id);
        if (vmouse < 0) {
            g_warning("Failed to create virtual mouse for %s: %s", path, strerror(errno));
            ioctl(fd, EVIOCGRAB, 0);
            close(fd);
            continue;
        }

        st->dev_fd = fd;
        st->dev_path = g_strdup(path);
        st->vmouse_fd = vmouse;

        GIOChannel *ch = g_io_channel_unix_new(fd);
        g_io_channel_set_encoding(ch, NULL, NULL);
        g_io_channel_set_buffered(ch, FALSE);
        st->io_watch_id = g_io_add_watch(ch, G_IO_IN | G_IO_HUP | G_IO_ERR, on_device_io, st);
        g_io_channel_unref(ch);

        g_message("Grabbed mouse %s (%s, %04x:%04x)", path, name, id.vendor, id.product);
        closedir(dir);
        st->reconnect_timer_id = 0;
        return G_SOURCE_REMOVE;
    }
    closedir(dir);

retry:
    if (st->reconnect_timer_id == 0) {
        st->reconnect_timer_id = g_timeout_add_seconds(2, try_connect_mouse, st);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static gchar *format_mode(const EffectiveRule *r) {
    const char *act = scroll_action_name(r->action);
    if (r->name[0] && strcmp(r->name, "Default") != 0 && strcmp(r->name, "Passthrough") != 0) {
        return g_strdup_printf("%s (%s)", r->name, act);
    }
    return g_strdup(act);
}

static void update_mode(DaemonState *st) {
    EffectiveRule next = resolve_rule(&st->cfg, st->win_cls, st->win_name, st->win_caption);
    gchar *old_m = format_mode(&st->active);
    gchar *new_m = format_mode(&next);
    if (strcmp(old_m, new_m) != 0 ||
        st->active.action != next.action ||
        st->active.multiplier != next.multiplier ||
        st->active.invert != next.invert ||
        st->active.btn_side_action != next.btn_side_action ||
        st->active.btn_extra_action != next.btn_extra_action) {
        g_message("Mode: %s -> %s (class=%s, caption=%s)",
                  old_m, new_m, st->win_cls ? st->win_cls : "", st->win_caption ? st->win_caption : "");
        release_modifier(st);
        release_all_button_keys(st);
        st->active = next;
    }
    g_free(old_m);
    g_free(new_m);
}

static const gchar INTROSPECTION_XML[] =
    "<node>"
    "  <interface name='org.sidescrollmapper.Daemon'>"
    "    <method name='ActiveWindowChanged'>"
    "      <arg type='s' name='cls' direction='in'/>"
    "      <arg type='s' name='name' direction='in'/>"
    "      <arg type='s' name='caption' direction='in'/>"
    "    </method>"
    "    <method name='ReloadConfig'>"
    "      <arg type='s' name='mode' direction='out'/>"
    "    </method>"
    "    <method name='GetStatus'>"
    "      <arg type='s' name='status' direction='out'/>"
    "    </method>"
    "    <method name='GetStatusJson'>"
    "      <arg type='s' name='json' direction='out'/>"
    "    </method>"
    "  </interface>"
    "</node>";

static void handle_dbus_method(
    GDBusConnection *conn, const gchar *sender, const gchar *object_path,
    const gchar *interface_name, const gchar *method_name, GVariant *parameters,
    GDBusMethodInvocation *invocation, gpointer user_data) {
    (void)conn; (void)sender; (void)object_path; (void)interface_name;
    DaemonState *st = user_data;

    if (strcmp(method_name, "ActiveWindowChanged") == 0) {
        const gchar *cls = NULL, *name = NULL, *caption = NULL;
        g_variant_get(parameters, "(&s&s&s)", &cls, &name, &caption);
        config_reload(&st->cfg, false);
        g_free(st->win_cls);
        g_free(st->win_name);
        g_free(st->win_caption);
        st->win_cls = g_strdup(cls);
        st->win_name = g_strdup(name);
        st->win_caption = g_strdup(caption);
        update_mode(st);
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (strcmp(method_name, "ReloadConfig") == 0) {
        config_reload(&st->cfg, true);
        update_mode(st);
        gchar *mode = format_mode(&st->active);
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(s)", mode));
        g_free(mode);
    } else if (strcmp(method_name, "GetStatus") == 0) {
        gchar *mode = format_mode(&st->active);
        gchar *res = g_strdup_printf("mode=%s device=%s class='%s' name='%s' caption='%s'",
                                     mode,
                                     st->dev_path ? st->dev_path : "disconnected",
                                     st->win_cls ? st->win_cls : "",
                                     st->win_name ? st->win_name : "",
                                     st->win_caption ? st->win_caption : "");
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(s)", res));
        g_free(mode);
        g_free(res);
    } else if (strcmp(method_name, "GetStatusJson") == 0) {
        gchar *mode = format_mode(&st->active);
        gchar *m_esc = g_strescape(mode, NULL);
        gchar *d_esc = g_strescape(st->dev_path ? st->dev_path : "disconnected", NULL);
        gchar *c_esc = g_strescape(st->win_cls ? st->win_cls : "", NULL);
        gchar *n_esc = g_strescape(st->win_name ? st->win_name : "", NULL);
        gchar *t_esc = g_strescape(st->win_caption ? st->win_caption : "", NULL);
        gchar *json = g_strdup_printf(
            "{\"mode\":\"%s\",\"device\":\"%s\",\"class\":\"%s\",\"name\":\"%s\",\"caption\":\"%s\"}",
            m_esc, d_esc, c_esc, n_esc, t_esc);
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(s)", json));
        g_free(mode);
        g_free(m_esc);
        g_free(d_esc);
        g_free(c_esc);
        g_free(n_esc);
        g_free(t_esc);
        g_free(json);
    }
}

static const GDBusInterfaceVTable DBUS_VTABLE = {
    handle_dbus_method, NULL, NULL, {0}
};

static void on_bus_acquired(GDBusConnection *conn, const gchar *name, gpointer user_data) {
    (void)name;
    DaemonState *st = user_data;
    st->conn = conn;
    GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(INTROSPECTION_XML, NULL);
    st->reg_id = g_dbus_connection_register_object(
        conn, OBJECT_PATH, node->interfaces[0], &DBUS_VTABLE, st, NULL, NULL);
    g_dbus_node_info_unref(node);
}

static gboolean on_signal(gpointer user_data) {
    DaemonState *st = user_data;
    g_main_loop_quit(st->loop);
    return G_SOURCE_REMOVE;
}

int main(void) {
    DaemonState st = {0};
    st.dev_fd = -1;
    st.vmouse_fd = -1;
    st.vkey_fd = -1;
    st.pending_wheel_timers = g_ptr_array_new();
    st.cfg.path = g_build_filename(g_get_home_dir(), ".config", "side-scroll-mapper", "config.json", NULL);

    config_reload(&st.cfg, true);
    st.active = resolve_rule(&st.cfg, "", "", "");

    st.vkey_fd = create_virtual_keyboard();
    if (st.vkey_fd < 0) {
        g_warning("Failed to create virtual keyboard: %s", strerror(errno));
    }

    st.loop = g_main_loop_new(NULL, FALSE);
    st.bus_owner_id = g_bus_own_name(
        G_BUS_TYPE_SESSION, BUS_NAME, G_BUS_NAME_OWNER_FLAGS_NONE,
        on_bus_acquired, NULL, NULL, &st, NULL);

    try_connect_mouse(&st);

    g_unix_signal_add(SIGTERM, on_signal, &st);
    g_unix_signal_add(SIGINT, on_signal, &st);

    g_main_loop_run(st.loop);

    g_message("Shutting down side-scroll-mapper");
    if (st.reconnect_timer_id != 0) g_source_remove(st.reconnect_timer_id);
    cleanup_mouse(&st);
    if (st.vkey_fd >= 0) {
        ioctl(st.vkey_fd, UI_DEV_DESTROY);
        close(st.vkey_fd);
    }
    if (st.reg_id != 0 && st.conn) g_dbus_connection_unregister_object(st.conn, st.reg_id);
    if (st.bus_owner_id != 0) g_bus_unown_name(st.bus_owner_id);
    g_main_loop_unref(st.loop);
    g_ptr_array_free(st.pending_wheel_timers, TRUE);
    config_clear_data(&st.cfg);
    g_free(st.cfg.path);
    g_free(st.win_cls);
    g_free(st.win_name);
    g_free(st.win_caption);
    return 0;
}
