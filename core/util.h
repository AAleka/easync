#ifndef UTIL_H
#define UTIL_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

char* vs_strdup(const char* s);
int vs_utf8_to_wide(const char* s, wchar_t** out);
int vs_wide_to_utf8(const wchar_t* s, char** out);
int vs_path_join(const char* a, const char* b, char** out);
void vs_hex(const uint8_t* bytes, size_t n, char* out);

int validate_object_id(const char* id);
int validate_snapshot_id(const char* id);

int vs_map_win_error(unsigned long err);

int path_is_inside(const char* child, const char* parent, int* inside);

#ifdef __cplusplus
}
#endif

#endif