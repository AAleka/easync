#ifndef UTIL_H
#define UTIL_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

char* es_strdup(const char* s);
int es_utf8_to_wide(const char* s, wchar_t** out);
int es_wide_to_utf8(const wchar_t* s, char** out);
int es_path_join(const char* a, const char* b, char** out);
void es_hex(const uint8_t* bytes, size_t n, char* out);

int es_validate_object_id(const char* id);
int es_validate_snapshot_id(const char* id);

int es_map_win_error(unsigned long err);
int es_path_is_inside(const char* child, const char* parent, int* inside);
int es_path_full(const char* path, char** out);
int es_validate_rel_path(const char* p);
int es_create_dir(const char* path);

#ifdef __cplusplus
}
#endif

#endif