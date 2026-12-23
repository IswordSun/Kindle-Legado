#ifndef KL_CORE_JSON_UTIL_H
#define KL_CORE_JSON_UTIL_H
#include <stddef.h>
#include <stdint.h>

// 在 json 中按点路径取字符串/整型；找到返回 0。
int kl_core_json_str(const char *json, size_t len, const char *path, char *out, size_t outsz);
int kl_core_json_int(const char *json, size_t len, const char *path, long *out);
int kl_core_json_int64(const char *json, size_t len, const char *path, int64_t *out);
/* Finite JSON number, strict type (no strings or overflow). */
int kl_core_json_number(const char *json,size_t len,const char *path,double *out);
int kl_core_json_bool(const char *json, size_t len, const char *path, int *out);
/* Accept a JSON number and truncate fractional digits toward zero. */
int kl_core_json_truncated_int(const char *token,size_t len,int32_t *out);
typedef struct { const char *text; size_t length; } kl_core_json_span;
typedef struct { const char *key; kl_core_json_span value; } kl_core_json_field;
/* Validate the complete object and borrow the first occurrence of each requested field. */
int kl_core_json_fields(const char *json, size_t length, kl_core_json_field *fields, size_t count);
int kl_core_json_span_str(kl_core_json_span span, char *out, size_t capacity);
int kl_core_json_span_int(kl_core_json_span span, long *out);
int kl_core_json_span_int64(kl_core_json_span span, int64_t *out);
int kl_core_json_span_bool(kl_core_json_span span, int *out);
int kl_core_json_span_is_null(kl_core_json_span span);
int kl_core_json_string_value(const char *value,size_t len,char *out,size_t cap);
int kl_core_json_has(const char *json, size_t len, const char *path);
/* Validate a complete root object, including responses with no members. */
int kl_core_json_validate_object(const char *json,size_t len);
/* 1 null, 0 another value, -1 missing/invalid. */
int kl_core_json_is_null(const char *json,size_t len,const char *path);
// Encode a NUL-terminated string including surrounding quotes; -1 if too small.
int kl_core_json_quote(const char *value, char *out, size_t outsz);
// 遍历数组：对每个元素回调（path 指向数组）。
typedef int (*kl_core_json_iter_fn)(const char *json, size_t len, void *ud);
int kl_core_json_array_iter(const char *json, size_t len, const char *path,
                       kl_core_json_iter_fn fn, void *ud);
/* Borrowed, length-delimited spans of the original JSON. */
int kl_core_json_array_view(const char *json,size_t len,const char *path,kl_core_json_iter_fn fn,void *ud);
/* Recovery only. Visit the complete leading elements of a possibly truncated
   array. Stops at the first broken value or separator. Never validates a file. */
int kl_core_json_array_prefix(const char *array,size_t len,kl_core_json_iter_fn fn,void *ud);
/* Iterate a JSON object. Callback receives the decoded key and the raw value
   fragment (without surrounding whitespace). */
typedef int (*kl_core_json_object_iter_fn)(const char *key, const char *value,
                                      size_t value_len, void *ud);
/* A null path visits members of the root object. */
int kl_core_json_object_iter(const char *json, size_t len, const char *path,
                        kl_core_json_object_iter_fn fn, void *ud);

#endif
