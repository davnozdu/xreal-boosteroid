#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Lightweight, zero-DOM JSON scanner and string escaper for Boosteroid API/WS messages. */

/* Escapes src as JSON string contents (without outer quotes) into dst. Returns bytes written. */
size_t json_escape(const char *src, char *dst, size_t cap);

/* Finds the first value for `key` anywhere in JSON object/nested structure (strings/numbers).
 * Copies unescaped string into out (NUL-terminated). Returns true if found and non-empty. */
bool json_find_string(const char *json, const char *key, char *out, size_t cap);

/* Finds the first value for `key` ONLY at the top level of the JSON object `json`. */
bool json_get_string(const char *json, const char *key, char *out, size_t cap);

/* Finds the first integer value for `key` anywhere in JSON (accepts JSON number or numeric string). */
bool json_find_int(const char *json, const char *key, int64_t *out);

/* Finds the first integer value for `key` at the top level of the JSON object `json`. */
bool json_get_int(const char *json, const char *key, int64_t *out);

/* Finds a top-level object slice `{...}` for `key` inside `json`. Returns pointer and length. */
const char *json_get_object(const char *json, const char *key, size_t *out_len);

/* Iterates over objects inside the first JSON array found under any of `array_keys`
 * (or root array). Calls cb(obj_start, obj_len, user) for each object element. */
typedef void (*json_obj_cb)(const char *obj, size_t len, void *user);
size_t json_foreach_array_object(const char *json, const char *const *array_keys,
                                 json_obj_cb cb, void *user);
