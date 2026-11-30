#ifndef STORAGE_H
#define STORAGE_H

#include "easync/easync.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct es_storage {
    void* ctx;
    int (*has_object)(void* ctx, const char* id, int* exists);
    int (*put_object)(void* ctx, const char* id, const void* data, size_t size);
    int (*get_object)(void* ctx, const char* id, void** data, size_t* size);
    int (*put_snapshot)(void* ctx, const char* id, const void* data, size_t size);
    int (*get_snapshot)(void* ctx, const char* id, void** data, size_t* size);
    int (*list_snapshots)(void* ctx, es_str_list_t* out);
    int (*close)(void* ctx);
} es_storage_t;

int es_local_init(const char* repo_path);
int es_local_open(const char* repo_path, es_storage_t* out);

#ifdef __cplusplus
}
#endif

#endif