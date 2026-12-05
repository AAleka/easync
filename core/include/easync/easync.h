#ifndef VAULTSYNC_H
#define VAULTSYNC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    ES_OK            = 0,
    ES_ERR_NOMEM     = -1,
    ES_ERR_INVALID   = -2,
    ES_ERR_IO        = -3,
    ES_ERR_NOT_FOUND = -4,
    ES_ERR_CORRUPT   = -5,
    ES_ERR_CANCELLED = -6,
} es_error;

/* what exactly went wrong when a call returns ES_ERR_CORRUPT */
typedef enum
{
    ES_FAIL_NONE     = 0,
    ES_FAIL_MISSING,        /* object referenced by the snapshot is not in the repo */
    ES_FAIL_HASH,           /* object content does not match its id */
    ES_FAIL_SIZE,           /* chunks don't add up to the file size in the manifest */
    ES_FAIL_PATH,           /* manifest path is unsafe (absolute, "..", ...) */
    ES_FAIL_MANIFEST,       /* snapshot file is malformed */
} es_fail_kind;

/* caller-owned, fixed buffers: nothing to free, no malloc while failing */
typedef struct es_error_info
{
    es_fail_kind kind;
    char         snapshot[32];      /* snapshot the failure was found in, "" if none */
    char         path[512];         /* manifest path, may be truncated, "" if none */
    char         object_id[65];     /* ES_HASH_HEX_LEN + 1, "" if not about an object */
} es_error_info_t;

typedef struct es_str_list
{
    size_t count;
    size_t capacity;
    char** items;
} es_str_list_t;

const char* es_version(void);
const char* es_strerr(int err);
const char* es_fail_kind_str(es_fail_kind kind);

void es_str_list_init(es_str_list_t* list);
int es_str_list_push(es_str_list_t* list, const char *s);
void es_str_list_free(es_str_list_t* list);

typedef void (*es_progress_fn)(void *user, uint64_t done_bytes, 
    uint64_t total_bytes, const char* current_path);
int es_backup(const char* repo, const char* source, 
    es_progress_fn progress, void* user, volatile int* cancel,
    char out_snapshot_id[32], int verify, es_error_info_t* err);

int es_list(const char* repo, es_str_list_t* out);
int es_restore(const char* repo, const char* snapshot_id, const char* target,
               es_progress_fn progress, void* user, volatile int* cancel,
               es_error_info_t* err);
#ifdef __cplusplus
}
#endif

#endif