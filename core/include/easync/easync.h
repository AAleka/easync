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

/* zeroed (or a NULL pointer) = defaults */
typedef struct es_restore_opts
{
    int workers;  /* threads restoring files; 0 = one per CPU, up to 8 */
} es_restore_opts_t;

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
/* progress is called from the calling thread only (it never needs to be
   thread-safe), with "" as the path: files are restored in parallel. */
int es_restore(const char* repo, const char* snapshot_id, const char* target,
               es_progress_fn progress, void* user, volatile int* cancel,
               es_error_info_t* err, const es_restore_opts_t* opts);

typedef struct es_verify_report
{
    uint64_t snapshots;         /* listed */
    uint64_t bad_snapshots;     /* didn't parse; their objects were not checked */
    uint64_t objects;           /* distinct objects re-hashed */
    uint64_t bad_objects;       /* distinct objects missing or damaged */
    uint64_t problems;          /* on_fail calls; 0 = the repo is fine */
} es_verify_report_t;

/* called once per problem: per broken snapshot, per unsafe path, and per file
   (in each snapshot) that uses a missing or damaged object */
typedef void (*es_fail_fn)(void* user, const es_error_info_t* fail);

/* re-hashes every object referenced by every snapshot, each distinct object once.
   Keeps going after a problem. ES_OK = all fine, ES_ERR_CORRUPT = problems were
   reported through on_fail / report, anything else = verify itself couldn't run.
   progress, on_fail and report may be NULL. */
int es_verify(const char* repo, es_progress_fn progress, es_fail_fn on_fail, void* user,
              volatile int* cancel, es_verify_report_t* report);
#ifdef __cplusplus
}
#endif

#endif