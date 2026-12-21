#include "json.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static const char *skip_string(const char *p) {
    if (*p != '"') return p;
    p++;
    while (*p) {
        if (*p == '\\' && p[1]) { p += 2; continue; }
        if (*p == '"') return p + 1;
        p++;
    }
    return p;
}

static const char *skip_value(const char *p, int depth) {
    if (depth > 32) return p;
    p = skip_ws(p);
    if (*p == '"') return skip_string(p);
    if (*p == '{' || *p == '[') {
        char open = *p, close = (open == '{') ? '}' : ']';
        int level = 1;
        p++;
        while (*p && level > 0) {
            if (*p == '"') { p = skip_string(p); continue; }
            if (*p == open) level++;
            else if (*p == close) level--;
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return p;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static size_t unescape_string(const char *p, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    if (*p != '"') { out[0] = '\0'; return 0; }
    p++;
    size_t w = 0;
    while (*p && *p != '"') {
        unsigned char ch;
        if (*p == '\\' && p[1]) {
            p++;
            switch (*p) {
                case '"': ch = '"'; break;
                case '\\': ch = '\\'; break;
                case '/': ch = '/'; break;
                case 'b': ch = '\b'; break;
                case 'f': ch = '\f'; break;
                case 'n': ch = '\n'; break;
                case 'r': ch = '\r'; break;
                case 't': ch = '\t'; break;
                case 'u': {
                    int h0 = p[1] ? hex_val(p[1]) : -1;
                    int h1 = (h0 >= 0 && p[2]) ? hex_val(p[2]) : -1;
                    int h2 = (h1 >= 0 && p[3]) ? hex_val(p[3]) : -1;
                    int h3 = (h2 >= 0 && p[4]) ? hex_val(p[4]) : -1;
                    if (h3 >= 0) {
                        unsigned cp = (unsigned)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                        p += 4;
                        if (cp < 0x80) {
                            if (w + 1 < cap) out[w++] = (char)cp;
                        } else if (cp < 0x800) {
                            if (w + 2 < cap) {
                                out[w++] = (char)(0xC0 | (cp >> 6));
                                out[w++] = (char)(0x80 | (cp & 0x3F));
                            }
                        } else {
                            if (w + 3 < cap) {
                                out[w++] = (char)(0xE0 | (cp >> 12));
                                out[w++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                                out[w++] = (char)(0x80 | (cp & 0x3F));
                            }
                        }
                        p++;
                        continue;
                    }
                    ch = '?';
                    break;
                }
                default: ch = (unsigned char)*p; break;
            }
            p++;
        } else {
            ch = (unsigned char)*p++;
        }
        if (w + 1 < cap) out[w++] = (char)ch;
    }
    out[w] = '\0';
    return w;
}

size_t json_escape(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return 0;
    if (!src) { dst[0] = '\0'; return 0; }
    size_t w = 0;
    for (const unsigned char *s = (const unsigned char *)src; *s; s++) {
        const char *esc = NULL;
        switch (*s) {
            case '"': esc = "\\\""; break;
            case '\\': esc = "\\\\"; break;
            case '\b': esc = "\\b"; break;
            case '\f': esc = "\\f"; break;
            case '\n': esc = "\\n"; break;
            case '\r': esc = "\\r"; break;
            case '\t': esc = "\\t"; break;
            default: break;
        }
        if (esc) {
            if (w + 2 >= cap) break;
            dst[w++] = esc[0];
            dst[w++] = esc[1];
        } else if (*s < 0x20) {
            if (w + 6 >= cap) break;
            w += (size_t)snprintf(dst + w, cap - w, "\\u%04x", (unsigned)*s);
        } else {
            if (w + 1 >= cap) break;
            dst[w++] = (char)*s;
        }
    }
    dst[w] = '\0';
    return w;
}

static bool key_matches(const char *quoted, const char *key, size_t key_len) {
    if (*quoted != '"') return false;
    quoted++;
    return strncmp(quoted, key, key_len) == 0 && quoted[key_len] == '"';
}

static const char *find_value_in_object(const char *obj, const char *key, bool recursive, int depth) {
    if (!obj || !key || depth > 24) return NULL;
    size_t key_len = strlen(key);
    const char *p = skip_ws(obj);
    if (*p != '{') return NULL;
    p++;
    while (*p) {
        p = skip_ws(p);
        if (*p == '}' || *p == '\0') break;
        if (*p == ',') { p++; continue; }
        if (*p != '"') break;
        const char *k = p;
        p = skip_string(p);
        p = skip_ws(p);
        if (*p != ':') break;
        p = skip_ws(p + 1);
        if (key_matches(k, key, key_len)) return p;
        if (recursive && (*p == '{' || *p == '[')) {
            if (*p == '{') {
                const char *found = find_value_in_object(p, key, true, depth + 1);
                if (found) return found;
            } else {
                const char *q = p + 1;
                while (*q) {
                    q = skip_ws(q);
                    if (*q == ']' || *q == '\0') break;
                    if (*q == ',') { q++; continue; }
                    if (*q == '{') {
                        const char *found = find_value_in_object(q, key, true, depth + 1);
                        if (found) return found;
                    }
                    q = skip_value(q, depth + 1);
                }
            }
        }
        p = skip_value(p, depth + 1);
    }
    return NULL;
}

static bool extract_value_as_string(const char *val, char *out, size_t cap) {
    if (!val || !out || cap == 0) return false;
    val = skip_ws(val);
    if (*val == '"') {
        unescape_string(val, out, cap);
        return out[0] != '\0';
    }
    if (strncmp(val, "null", 4) == 0) { out[0] = '\0'; return false; }
    if (*val == '-' || isdigit((unsigned char)*val)) {
        const char *end = skip_value(val, 0);
        size_t len = (size_t)(end - val);
        if (len >= cap) len = cap - 1;
        memcpy(out, val, len);
        out[len] = '\0';
        return len > 0;
    }
    return false;
}

static bool extract_value_as_int(const char *val, int64_t *out) {
    if (!val || !out) return false;
    val = skip_ws(val);
    char buf[64];
    const char *src = val;
    if (*val == '"') {
        unescape_string(val, buf, sizeof(buf));
        src = buf;
    }
    if (*src != '-' && !isdigit((unsigned char)*src)) return false;
    char *end = NULL;
    long long v = strtoll(src, &end, 10);
    if (end == src) return false;
    *out = (int64_t)v;
    return true;
}

bool json_get_string(const char *json, const char *key, char *out, size_t cap) {
    return extract_value_as_string(find_value_in_object(json, key, false, 0), out, cap);
}

bool json_find_string(const char *json, const char *key, char *out, size_t cap) {
    return extract_value_as_string(find_value_in_object(json, key, true, 0), out, cap);
}

bool json_get_int(const char *json, const char *key, int64_t *out) {
    return extract_value_as_int(find_value_in_object(json, key, false, 0), out);
}

bool json_find_int(const char *json, const char *key, int64_t *out) {
    return extract_value_as_int(find_value_in_object(json, key, true, 0), out);
}

const char *json_get_object(const char *json, const char *key, size_t *out_len) {
    const char *v = find_value_in_object(json, key, false, 0);
    if (!v) return NULL;
    v = skip_ws(v);
    if (*v != '{') return NULL;
    const char *end = skip_value(v, 0);
    if (out_len) *out_len = (size_t)(end - v);
    return v;
}

size_t json_foreach_array_object(const char *json, const char *const *array_keys,
                                 json_obj_cb cb, void *user) {
    if (!json || !cb) return 0;
    const char *arr = skip_ws(json);
    if (*arr != '[') {
        arr = NULL;
        if (array_keys) {
            for (size_t i = 0; array_keys[i]; i++) {
                const char *v = find_value_in_object(json, array_keys[i], true, 0);
                if (v && *skip_ws(v) == '[') { arr = skip_ws(v); break; }
            }
        }
    }
    if (!arr || *arr != '[') return 0;
    const char *p = arr + 1;
    size_t count = 0;
    while (*p) {
        p = skip_ws(p);
        if (*p == ']' || *p == '\0') break;
        if (*p == ',') { p++; continue; }
        const char *end = skip_value(p, 0);
        if (*p == '{' && end > p) {
            cb(p, (size_t)(end - p), user);
            count++;
        }
        p = end;
    }
    return count;
}
