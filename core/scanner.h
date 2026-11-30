#ifndef SCANNER_H
#define SCANNER_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif
/*
* uint64_t size;
* uint64_t mtime;
* int      is_dir;
* char*    rel_path;
*/
typedef struct es_file_entry
{
    uint64_t size;
    uint64_t mtime;
    int      is_dir;
    char*    rel_path;  /* UTF-8, '/' separators, relative to root, owned (malloc'd) */
} es_file_entry_t;

typedef struct es_file_list
{
    size_t           count;
    size_t           capacity;
    es_file_entry_t* items;
} es_file_list_t;

void es_file_list_init(es_file_list_t* list);
int es_file_list_push(es_file_list_t* list, const es_file_entry_t *f);
void es_file_list_free(es_file_list_t* list);

int es_scan(const char* root, es_file_list_t* out);

#ifdef __cplusplus
}
#endif

#endif