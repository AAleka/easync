#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN 1
#include <windows.h>
#include <sysinfoapi.h>
#include <process.h>

#include <easync/easync.h>

#include "util.h"
#include "storage.h"
#include "scanner.h"
#include "manifest.h"

typedef struct {
    es_storage_t*   st;
    es_manifest_t*  man;
    es_progress_fn  progress;  /* caller's fn, may be NULL */
    void*           user;      /* caller's pointer, passed back to progress */
    volatile int*   cancel;    /* caller's flag, may be NULL */
    uint64_t        done, total, new_objects;
    const char*     current_path;
} backup_ctx;

#define ES_RESTORE_TMP_SUFFIX ".vstmp"

#define ES_RESTORE_AUTO_WORKERS 8    /* cap for opts->workers == 0 */
#define ES_RESTORE_POLL_MS      100  /* main thread: progress / cancel check interval */

/* state every restore worker sees */
typedef struct {
    /* set before the workers start, read-only after */
    es_storage_t*        st;
    const es_manifest_t* man;
    const char*          target;
    const char*          snapshot_id;
    uint64_t             total;
    volatile int*        cancel;      /* caller's flag, may be NULL; read, never written */
    es_error_info_t*     caller_err;  /* es_restore's err, may be NULL; only the first_err winner writes it */
    /* changed while workers run: Interlocked* only */
    volatile LONG64      next;        /* next manifest index to claim */
    volatile LONG64      done;        /* bytes written so far */
    volatile LONG        first_err;   /* ES_OK until the first failure */
    volatile LONG        stop;        /* ours: set on the first error or on cancel */
} restore_shared;

/* one per worker */
typedef struct {
    restore_shared*  sh;
    es_error_info_t  err;  /* this worker's failure; copied to the caller's by the winner */
} restore_worker;

/* hash.h is internal, so the public header spells out the size */
_Static_assert(sizeof(((es_error_info_t*)0)->object_id) == ES_HASH_HEX_LEN + 1,
               "es_error_info_t.object_id must hold a hex id");


const char* es_version(void)
{
    return "0.1.0";
}

static int backup_chunk(void* user, const void* data, size_t n)
{
    if (!user || (!data && n))
        return ES_ERR_INVALID;

    backup_ctx* ctx = user;
    int rc = ES_OK, object_exists = 0;
    char out_hex[ES_HASH_HEX_LEN + 1];

    if (ctx->cancel && *ctx->cancel)
        return ES_ERR_CANCELLED;

    rc = es_hash(data, n, out_hex);
    if (rc != ES_OK)
        return rc;

    rc = ctx->st->has_object(ctx->st->ctx, out_hex, &object_exists);
    if (rc != ES_OK)
        return rc;
    else if (!object_exists)
    {
        rc = ctx->st->put_object(ctx->st->ctx, out_hex, data, n);
        if (rc != ES_OK)
            return rc;
        ctx->new_objects++;
    }

    rc = es_manifest_add_chunk(ctx->man, out_hex);
    if (rc != ES_OK)
        return rc;

    ctx->done += n;
    if (ctx->progress)
        ctx->progress(ctx->user, ctx->done, ctx->total, ctx->current_path);

    return rc;
}

static int validate_target_dir(const char* target)
{
    if (!target || !*target)
        return ES_ERR_INVALID;

    wchar_t *target_wide = NULL, *pattern = NULL;
    HANDLE h = INVALID_HANDLE_VALUE;
    int rc = es_utf8_to_wide(target, &target_wide);
    if (rc != ES_OK)
        return rc;
    
    unsigned long attrs = GetFileAttributesW(target_wide);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        DWORD err = GetLastError();

        if (err != ERROR_FILE_NOT_FOUND &&
            err != ERROR_PATH_NOT_FOUND)
        {
            rc = es_map_win_error(err);
            goto cleanup;
        }

        if (!CreateDirectoryW(target_wide, NULL))
        {
            rc = es_map_win_error(GetLastError());
            goto cleanup;
        }

        rc = ES_OK;
        goto cleanup;
    }

    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY))
    {
        rc = ES_ERR_INVALID;
        goto cleanup;
    }

    size_t len = wcslen(target_wide);

    pattern = malloc((len + 3) * sizeof(wchar_t));
    if (!pattern)
    {
        rc = ES_ERR_NOMEM;
        goto cleanup;
    }

    wcscpy_s(pattern, len + 3, target_wide);
    if (target_wide[len - 1] == L'\\' || target_wide[len - 1] == L'/')
        wcscat_s(pattern, len + 3, L"*");
    else
        wcscat_s(pattern, len + 3, L"\\*");

    WIN32_FIND_DATAW data;
    h = FindFirstFileW(pattern, &data);

    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();

        if (err == ERROR_FILE_NOT_FOUND)
        {
            rc = ES_OK;
            goto cleanup;
        }

        rc = es_map_win_error(err);
        goto cleanup;
    }

    do {
        if (wcscmp(data.cFileName, L".") == 0 ||
            wcscmp(data.cFileName, L"..") == 0)
            continue;

        rc = ES_ERR_INVALID;
        break;

    }
    while (FindNextFileW(h, &data));

    if (rc == ES_OK)
    {
        DWORD err = GetLastError();
        if (err != ERROR_NO_MORE_FILES)
            rc = es_map_win_error(err);
    }

cleanup:
    if (h != INVALID_HANDLE_VALUE) FindClose(h);
    free(target_wide);
    free(pattern);

    return rc;
}

static const es_manifest_entry_t* find_prev_entry(const es_manifest_t* prev, const char* rel_path)
{
    if (!prev)
        return NULL;

    size_t i;
    for (i = 0; i < prev->count; ++i)
    {
        if (strcmp(prev->items[i].info.rel_path, rel_path) == 0)
            break;
    }

    if (i == prev->count)
        return NULL;

    return &prev->items[i];
}

static int write_all(HANDLE h, const void* data, size_t size)
{
    if (h == INVALID_HANDLE_VALUE || (!data && size))
        return ES_ERR_INVALID;

    const uint8_t* buf = (const uint8_t*) data;
    size_t written_total = 0;
    while (written_total < size)
    {
        DWORD written = 0;
        DWORD piece = (size - written_total > MAXDWORD) ? MAXDWORD : (DWORD)(size - written_total);
        if (!WriteFile(h, buf + written_total, piece, &written, NULL))
            return es_map_win_error(GetLastError());

        if (written == 0)
            return ES_ERR_IO;

        written_total += written;
    }

    return ES_OK;
}

/* first failure wins: later ones are usually knock-on effects */
static void set_fail(es_error_info_t* err, es_fail_kind kind, const char* snapshot,
                     const char* path, const char* id)
{
    if (!err || err->kind != ES_FAIL_NONE)
        return;

    err->kind = kind;
    snprintf(err->snapshot, sizeof(err->snapshot), "%s", snapshot ? snapshot : "");
    snprintf(err->path, sizeof(err->path), "%s", path ? path : "");
    snprintf(err->object_id, sizeof(err->object_id), "%s", id ? id : "");
}

/* chunks -> <path>.vstmp, every chunk re-hashed against its id, then renamed into place */
static int restore_file(restore_worker* w, const es_manifest_entry_t* entry, const char* final_path)
{
    if (!w || !w->sh || !entry || !final_path)
        return ES_ERR_INVALID;

    restore_shared* sh = w->sh;
    int rc = ES_OK, created = 0;
    HANDLE h = INVALID_HANDLE_VALUE;
    char* tmp_path = NULL;
    wchar_t *tmp_wide = NULL, *final_wide = NULL;
    void* data = NULL;
    size_t size = 0;
    uint64_t written_total = 0;
    char out_hex[ES_HASH_HEX_LEN + 1];

    size_t len = strlen(final_path);
    tmp_path = malloc(len + sizeof(ES_RESTORE_TMP_SUFFIX));
    if (!tmp_path)
        return ES_ERR_NOMEM;
    memcpy(tmp_path, final_path, len);
    memcpy(tmp_path + len, ES_RESTORE_TMP_SUFFIX, sizeof(ES_RESTORE_TMP_SUFFIX));

    rc = es_utf8_to_wide(tmp_path, &tmp_wide);
    if (rc != ES_OK)
        goto cleanup;

    rc = es_utf8_to_wide(final_path, &final_wide);
    if (rc != ES_OK)
        goto cleanup;

    h = CreateFileW(tmp_wide, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
    {
        rc = es_map_win_error(GetLastError());
        goto cleanup;
    }
    created = 1;

    for (size_t i = 0; i < entry->chunk_count; ++i)
    {
        if (sh->stop || (sh->cancel && *sh->cancel))
        {
            rc = ES_ERR_CANCELLED;
            goto cleanup;
        }

        rc = sh->st->get_object(sh->st->ctx, entry->ids[i], &data, &size);
        if (rc != ES_OK)
        {
            /* only "not there" is the repo's fault; NOMEM / IO stay what they are */
            if (rc == ES_ERR_NOT_FOUND)
            {
                set_fail(&w->err, ES_FAIL_MISSING, sh->snapshot_id, entry->info.rel_path, entry->ids[i]);
                rc = ES_ERR_CORRUPT;
            }
            goto cleanup;
        }

        rc = es_hash(data, size, out_hex);
        if (rc != ES_OK)
            goto cleanup;

        if (strcmp(out_hex, entry->ids[i]) != 0)
        {
            set_fail(&w->err, ES_FAIL_HASH, sh->snapshot_id, entry->info.rel_path, entry->ids[i]);
            rc = ES_ERR_CORRUPT;
            goto cleanup;
        }

        rc = write_all(h, data, size);
        if (rc != ES_OK)
            goto cleanup;

        free(data);
        data = NULL;

        written_total += size;
        InterlockedExchangeAdd64(&sh->done, (LONG64)size);
    }

    if (written_total != entry->info.size)
    {
        set_fail(&w->err, ES_FAIL_SIZE, sh->snapshot_id, entry->info.rel_path, NULL);
        rc = ES_ERR_CORRUPT;
        goto cleanup;
    }

    /* after the last WriteFile, otherwise the write bumps mtime again */
    FILETIME ft;
    ft.dwLowDateTime  = (DWORD)(entry->info.mtime & 0xFFFFFFFF);
    ft.dwHighDateTime = (DWORD)(entry->info.mtime >> 32);
    if (!SetFileTime(h, NULL, NULL, &ft))
    {
        rc = es_map_win_error(GetLastError());
        goto cleanup;
    }

    CloseHandle(h);
    h = INVALID_HANDLE_VALUE;

    /* no MOVEFILE_REPLACE_EXISTING: a duplicate path in the manifest must fail */
    if (!MoveFileExW(tmp_wide, final_wide, MOVEFILE_WRITE_THROUGH))
    {
        rc = es_map_win_error(GetLastError());
        goto cleanup;
    }
    created = 0;

cleanup:
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (created) DeleteFileW(tmp_wide);
    free(data);
    free(tmp_path);
    free(tmp_wide);
    free(final_wide);

    return rc;
}

const char* es_strerr(int err)
{
    switch (err)
    {
        case ES_OK:
            return "Success";
        case ES_ERR_NOMEM:
            return "malloc failed";
        case ES_ERR_INVALID:
            return "bad argument";
        case ES_ERR_IO:
            return "reading or writing failed";
        case ES_ERR_NOT_FOUND:
            return "file, object or snapshot doesn't exist";
        case ES_ERR_CORRUPT:
            return "data on disk is damaged or malformed";
        case ES_ERR_CANCELLED:
            return "user pressed cancel";
        default:
            return "unknown error code";
    }
}

const char* es_fail_kind_str(es_fail_kind kind)
{
    switch (kind)
    {
        case ES_FAIL_NONE:
            return "no details";
        case ES_FAIL_MISSING:
            return "object is missing from the repository";
        case ES_FAIL_HASH:
            return "object content does not match its id";
        case ES_FAIL_SIZE:
            return "restored size does not match the snapshot";
        case ES_FAIL_PATH:
            return "unsafe path in snapshot";
        case ES_FAIL_MANIFEST:
            return "snapshot file is malformed";
        default:
            return "unknown failure kind";
    }
}

static int get_system_time(char utc_time[17])
{
    if (!utc_time)
        return ES_ERR_INVALID;

    SYSTEMTIME st;
    GetSystemTime(&st);

    if (snprintf(utc_time, 17, "%04u%02u%02uT%02u%02u%02uZ", 
        (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay, 
        (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond) != 16)
        return ES_ERR_INVALID;

    return ES_OK;
}

int es_backup(const char* repo, const char* source, 
    es_progress_fn progress, void* user, volatile int* cancel,
    char out_snapshot_id[32], int verify, es_error_info_t* err)
{
    /* before any return: a reused struct must not show an old failure */
    if (err)
        memset(err, 0, sizeof(*err));

    if (!repo || !source || !out_snapshot_id)
        return ES_ERR_INVALID;

    int rc = ES_OK, inside = 1;
    void* buf = NULL;
    size_t len = 0;
    es_storage_t stor = {0};
    es_file_list_t files;
    es_str_list_t str_list;
    es_manifest_t *man = NULL, *prev_man = NULL;
    char* prev_data = NULL;
    size_t prev_size = 0;
    char* full_source = NULL;
    backup_ctx ctx = {0};
    ctx.cancel = cancel;
    ctx.progress = progress;
    ctx.user = user;

    es_file_list_init(&files);
    es_str_list_init(&str_list);

    rc = es_path_is_inside(repo, source, &inside);
    if (rc != ES_OK)
        goto cleanup;
    else if (inside)
    {
        rc = ES_ERR_INVALID;
        goto cleanup;
    }

    /* the manifest stores this, so "src" and "D:/x/src" count as the same source */
    rc = es_path_full(source, &full_source);
    if (rc != ES_OK)
        goto cleanup;

    rc = es_local_open(repo, &stor);
    if (rc != ES_OK)
        goto cleanup;
    ctx.st = &stor;

    /* fast mode copies chunk ids from the newest snapshot, so a damaged one stops the
       backup instead of being skipped silently. --verify never reads it: that's the way past */
    if (!verify)
    {
        rc = stor.list_snapshots(stor.ctx, &str_list);
        if (rc != ES_OK)
            goto cleanup;

        if (str_list.count)
        {
            const char* prev_id = str_list.items[str_list.count - 1];
            rc = stor.get_snapshot(stor.ctx, prev_id, &prev_data, &prev_size);
            if (rc == ES_OK)
                rc = es_manifest_parse(prev_data, prev_size, &prev_man);
            free(prev_data);
            prev_data = NULL;
            prev_size = 0;

            if (rc != ES_OK)
            {
                if (rc == ES_ERR_CORRUPT)
                    set_fail(err, ES_FAIL_MANIFEST, prev_id, NULL, NULL);
                goto cleanup;
            }
        }

        if (prev_man && strcmp(prev_man->source, full_source) != 0)
        {
            es_manifest_free(prev_man);
            prev_man = NULL;
        }
    }
    
    rc = es_scan(source, &files);
    if (rc != ES_OK)
        goto cleanup;

    for (size_t i = 0; i < files.count; ++i)
        ctx.total += files.items[i].size;

    char created[17];
    rc = get_system_time(created);
    if (rc != ES_OK)
        goto cleanup;

    rc = es_manifest_create(full_source, created, &man);
    if (rc != ES_OK)
        goto cleanup;
    ctx.man = man;

    for (size_t i = 0; i < files.count; ++i)
    {
        rc = es_manifest_add_entry(man, &files.items[i]);
        if (rc != ES_OK)
            goto cleanup;
        
        const es_manifest_entry_t* prev_entry = find_prev_entry(prev_man, 
            files.items[i].rel_path);
        if (prev_entry && !files.items[i].is_dir && 
            prev_entry->info.mtime == files.items[i].mtime &&
            prev_entry->info.size == files.items[i].size)
        {
            for (size_t j = 0; j < prev_entry->chunk_count; ++j)
            {
                rc = es_manifest_add_chunk(man, prev_entry->ids[j]);
                if (rc != ES_OK)
                    goto cleanup;
            }
            
            ctx.done += files.items[i].size;
            if (progress)
                progress(user, ctx.done, ctx.total, files.items[i].rel_path);
        }
        else if (!files.items[i].is_dir)
        {
            char* full_path = NULL;
            rc = es_path_join(source, files.items[i].rel_path, &full_path);
            if (rc != ES_OK)
                goto cleanup;

            ctx.current_path = files.items[i].rel_path;
            rc = es_chunk_file(full_path, backup_chunk, &ctx);
            free(full_path);
            if (rc != ES_OK)
                goto cleanup;
        }
    }

    if (ctx.cancel && *ctx.cancel)
    {
        rc = ES_ERR_CANCELLED;
        goto cleanup;
    }

    rc = es_manifest_serialize(man, &buf, &len);
    if (rc != ES_OK)
        goto cleanup;

    rc = stor.put_snapshot(stor.ctx, created, buf, len);
    if (rc != ES_OK)
        goto cleanup;

    memcpy(out_snapshot_id, created, sizeof(created));

cleanup:
    es_manifest_free(man);
    es_manifest_free(prev_man);
    es_file_list_free(&files);
    es_str_list_free(&str_list);
    if (stor.close) stor.close(stor.ctx);
    free(buf);
    free(full_source);

    return rc;
}

int es_list(const char* repo, es_str_list_t* out)
{
    if (!repo || !out)
        return ES_ERR_INVALID;

    es_str_list_init(out);

    int rc = ES_OK;
    es_storage_t stor = {0};
    rc = es_local_open(repo, &stor);
    if (rc != ES_OK)
        goto cleanup;

    rc = stor.list_snapshots(stor.ctx, out);

cleanup:
    if (stor.close) stor.close(stor.ctx);
    if (rc != ES_OK) es_str_list_free(out);

    return rc;
}

/* the bytes restored so far; an atomic read, so it can't tear even on 32-bit */
static uint64_t restore_done(restore_shared* sh)
{
    return (uint64_t)InterlockedCompareExchange64(&sh->done, 0, 0);
}

/* thread body: claim manifest indexes from the shared counter until none are
   left or someone set stop. Files are independent, so nothing else is shared. */
static unsigned __stdcall restore_worker_main(void* arg)
{
    restore_worker* w = arg;
    restore_shared* sh = w->sh;

    for (;;)
    {
        /* returns the new value, so the first caller gets 1 = index 0 */
        LONG64 i = InterlockedIncrement64(&sh->next) - 1;
        if (i >= (LONG64)sh->man->count)
            break;

        if (sh->stop || (sh->cancel && *sh->cancel))
            break;

        const es_manifest_entry_t* entry = &sh->man->items[i];
        if (entry->info.is_dir)
            continue;  /* created by the main thread before the workers started */

        char* full_path = NULL;
        int rc = es_path_join(sh->target, entry->info.rel_path, &full_path);
        if (rc == ES_OK)
            rc = restore_file(w, entry, full_path);
        free(full_path);

        if (rc != ES_OK)
        {
            /* the first failure wins. CAS before stop: a worker that stops
               because of our stop can't get its CANCELLED in first */
            if (InterlockedCompareExchange(&sh->first_err, rc, ES_OK) == ES_OK && sh->caller_err)
                *sh->caller_err = w->err;
            InterlockedExchange(&sh->stop, 1);
            break;
        }
    }

    return 0;
}

/* main thread: wait for all workers, reporting progress and turning the
   caller's cancel into our stop. Returns only once every worker has exited. */
static void join_restore_workers(restore_shared* sh, HANDLE* handles, DWORD count,
                                 es_progress_fn progress, void* user)
{
    for (;;)
    {
        DWORD r = WaitForMultipleObjects(count, handles, TRUE, ES_RESTORE_POLL_MS);
        if (r == WAIT_TIMEOUT)
        {
            if (sh->cancel && *sh->cancel)
                InterlockedExchange(&sh->stop, 1);
            if (progress)
                progress(user, restore_done(sh), sh->total, "");
            continue;
        }

        if (r == WAIT_FAILED)
        {
            /* not expected with valid handles; still never leave one running */
            InterlockedExchange(&sh->stop, 1);
            for (DWORD k = 0; k < count; ++k)
                WaitForSingleObject(handles[k], INFINITE);
            InterlockedCompareExchange(&sh->first_err, ES_ERR_IO, ES_OK);
        }
        break;  /* WAIT_OBJECT_0: all of them are done */
    }

    for (DWORD k = 0; k < count; ++k)
        CloseHandle(handles[k]);
}

int es_restore(const char* repo, const char* snapshot_id, const char* target,
               es_progress_fn progress, void* user, volatile int* cancel,
               es_error_info_t* err, const es_restore_opts_t* opts)
{
    /* before any return: a reused struct must not show an old failure */
    if (err)
        memset(err, 0, sizeof(*err));

    if (!repo || !target)
        return ES_ERR_INVALID;

    int requested = opts ? opts->workers : 0;  /* 0 = automatic */
    if (requested < 0)
        return ES_ERR_INVALID;

    int rc = ES_OK, inside = 1;
    es_storage_t stor = {0};
    void* data = NULL;
    size_t size = 0, files = 0;
    es_manifest_t* man = NULL;
    restore_worker* workers = NULL;
    HANDLE* handles = NULL;
    restore_shared sh = {0};
    sh.cancel = cancel;
    sh.snapshot_id = snapshot_id;
    sh.target = target;
    sh.caller_err = err;

    rc = es_validate_snapshot_id(snapshot_id);
    if (rc != ES_OK)
        return rc;

    rc = es_path_is_inside(target, repo, &inside);
    if (rc != ES_OK)
        return rc;
    else if (inside)
        return ES_ERR_INVALID;

    rc = es_local_open(repo, &stor);
    if (rc != ES_OK)
        goto cleanup;
    sh.st = &stor;

    rc = stor.get_snapshot(stor.ctx, snapshot_id, &data, &size);
    if (rc != ES_OK)
        goto cleanup;

    rc = es_manifest_parse(data, size, &man);
    if (rc != ES_OK)
    {
        if (rc == ES_ERR_CORRUPT)
            set_fail(err, ES_FAIL_MANIFEST, snapshot_id, NULL, NULL);
        goto cleanup;
    }
    sh.man = man;

    /* validate everything before the first write: entry #500 being "../x" must not leave 499 files behind */
    for (size_t i = 0; i < man->count; ++i)
    {
        rc = es_validate_rel_path(man->items[i].info.rel_path);
        if (rc != ES_OK)
        {
            set_fail(err, ES_FAIL_PATH, snapshot_id, man->items[i].info.rel_path, NULL);
            rc = ES_ERR_CORRUPT;
            goto cleanup;
        }

        sh.total += man->items[i].info.size;
        if (!man->items[i].info.is_dir)
            files++;
    }

    rc = validate_target_dir(target);
    if (rc != ES_OK)
        goto cleanup;

    /* pass 1, main thread: all directories, so workers never create any */
    for (size_t i = 0; i < man->count; ++i)
    {
        if (!man->items[i].info.is_dir)
            continue;

        char* full_path = NULL;
        rc = es_path_join(target, man->items[i].info.rel_path, &full_path);
        if (rc != ES_OK)
            goto cleanup;

        /* manifest is sorted, so a missing parent means a broken manifest */
        rc = es_create_dir(full_path);
        if (rc == ES_ERR_NOT_FOUND)
        {
            set_fail(err, ES_FAIL_MANIFEST, snapshot_id, man->items[i].info.rel_path, NULL);
            rc = ES_ERR_CORRUPT;
        }

        free(full_path);
        if (rc != ES_OK)
            goto cleanup;
    }

    /* how many workers: what was asked (or one per CPU, up to 8), what the
       backend allows, what WaitForMultipleObjects can wait on, and no more than files */
    size_t count = (size_t)requested;
    if (count == 0)
    {
        DWORD cpus = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        count = cpus ? cpus : 1;
        if (count > ES_RESTORE_AUTO_WORKERS)
            count = ES_RESTORE_AUTO_WORKERS;
    }
    size_t backend_max = stor.max_parallel > 0 ? (size_t)stor.max_parallel : 1;
    if (count > backend_max)
        count = backend_max;
    if (count > MAXIMUM_WAIT_OBJECTS)
        count = MAXIMUM_WAIT_OBJECTS;
    if (count > files)
        count = files;

    /* a first report with the total; also the caller's chance to cancel before any file */
    if (progress)
        progress(user, 0, sh.total, "");

    /* pass 2: the files, on `count` threads sharing one index counter */
    if (count > 0)
    {
        workers = calloc(count, sizeof(*workers));
        handles = calloc(count, sizeof(*handles));
        if (!workers || !handles)
        {
            rc = ES_ERR_NOMEM;
            goto cleanup;
        }

        DWORD started = 0;
        for (size_t k = 0; k < count; ++k)
        {
            workers[k].sh = &sh;
            HANDLE h = (HANDLE)_beginthreadex(NULL, 0, restore_worker_main, &workers[k], 0, NULL);
            if (!h)
                break;  /* fewer workers is fine: the rest just take more files */
            handles[started++] = h;
        }
        if (started == 0)
        {
            rc = ES_ERR_NOMEM;
            goto cleanup;
        }

        /* sh, workers and man are used by the threads: nothing below runs before they're all gone */
        join_restore_workers(&sh, handles, started, progress, user);
        rc = (int)sh.first_err;
    }

    if (rc == ES_OK && cancel && *cancel)
        rc = ES_ERR_CANCELLED;

    if (rc == ES_OK && progress)
        progress(user, restore_done(&sh), sh.total, "");

cleanup:
    free(workers);
    free(handles);
    es_manifest_free(man);
    if (stor.close) stor.close(stor.ctx);
    free(data);

    return rc;
}

/* one use of an object: which snapshot and file need it, and how big it should be */
typedef struct {
    const char* id;
    const char* snapshot;
    const char* path;
    uint64_t    len;
} verify_ref;

/* by id so each object is read once; then snapshot + path for a stable report order */
static int cmp_verify_ref(const void* a, const void* b)
{
    const verify_ref* x = a;
    const verify_ref* y = b;
    int c = strcmp(x->id, y->id);
    if (c != 0)
        return c;
    c = strcmp(x->snapshot, y->snapshot);
    if (c != 0)
        return c;
    return strcmp(x->path, y->path);
}

/* chunk j of a file: a full chunk except the last one */
static uint64_t chunk_len(const es_manifest_entry_t* e, size_t j)
{
    uint64_t start = (uint64_t)j * ES_CHUNK_SIZE;
    if (start >= e->info.size)
        return 0;
    return (e->info.size - start < ES_CHUNK_SIZE) ? e->info.size - start : ES_CHUNK_SIZE;
}

static void report_fail(es_fail_fn on_fail, void* user, es_verify_report_t* rep,
                        es_fail_kind kind, const char* snapshot, const char* path, const char* id)
{
    es_error_info_t fail;
    memset(&fail, 0, sizeof(fail));
    set_fail(&fail, kind, snapshot, path, id);

    rep->problems++;
    if (on_fail)
        on_fail(user, &fail);
}

int es_verify(const char* repo, es_progress_fn progress, es_fail_fn on_fail, void* user,
              volatile int* cancel, es_verify_report_t* report)
{
    if (report)
        memset(report, 0, sizeof(*report));

    if (!repo)
        return ES_ERR_INVALID;

    int rc = ES_OK;
    es_storage_t stor = {0};
    es_str_list_t snaps;
    es_manifest_t** mans = NULL;
    verify_ref* refs = NULL;
    size_t ref_count = 0;
    void* data = NULL;
    size_t size = 0;
    uint64_t done = 0, total = 0;
    es_verify_report_t rep = {0};
    char out_hex[ES_HASH_HEX_LEN + 1];

    es_str_list_init(&snaps);

    rc = es_local_open(repo, &stor);
    if (rc != ES_OK)
        goto cleanup;

    rc = stor.list_snapshots(stor.ctx, &snaps);
    if (rc != ES_OK)
        goto cleanup;
    rep.snapshots = snaps.count;

    if (snaps.count)
    {
        mans = calloc(snaps.count, sizeof(*mans));
        if (!mans)
        {
            rc = ES_ERR_NOMEM;
            goto cleanup;
        }
    }

    /* pass 1: load every snapshot. A broken one is a finding, not a reason to stop */
    for (size_t i = 0; i < snaps.count; ++i)
    {
        if (cancel && *cancel)
        {
            rc = ES_ERR_CANCELLED;
            goto cleanup;
        }

        rc = stor.get_snapshot(stor.ctx, snaps.items[i], &data, &size);
        if (rc == ES_OK)
            rc = es_manifest_parse(data, size, &mans[i]);
        free(data);
        data = NULL;

        if (rc == ES_ERR_CORRUPT)
        {
            rep.bad_snapshots++;
            report_fail(on_fail, user, &rep, ES_FAIL_MANIFEST, snaps.items[i], NULL, NULL);
            rc = ES_OK;
            continue;
        }
        else if (rc != ES_OK)
            goto cleanup;

        for (size_t j = 0; j < mans[i]->count; ++j)
        {
            /* restore refuses the whole snapshot for this, so verify reports it too */
            if (es_validate_rel_path(mans[i]->items[j].info.rel_path) != ES_OK)
                report_fail(on_fail, user, &rep, ES_FAIL_PATH, snaps.items[i],
                            mans[i]->items[j].info.rel_path, NULL);
            ref_count += mans[i]->items[j].chunk_count;
        }
    }

    /* pass 2: every use of every object, sorted so equal ids sit next to each other */
    if (ref_count)
    {
        refs = malloc(ref_count * sizeof(*refs));
        if (!refs)
        {
            rc = ES_ERR_NOMEM;
            goto cleanup;
        }
    }

    size_t n = 0;
    for (size_t i = 0; i < snaps.count; ++i)
    {
        if (!mans[i])
            continue;

        for (size_t j = 0; j < mans[i]->count; ++j)
        {
            const es_manifest_entry_t* e = &mans[i]->items[j];
            /* never past what pass 1 counted: the analyzer can't see that the counts match */
            for (size_t k = 0; k < e->chunk_count && n < ref_count; ++k)
            {
                refs[n].id = e->ids[k];
                refs[n].snapshot = snaps.items[i];
                refs[n].path = e->info.rel_path;
                refs[n].len = chunk_len(e, k);
                n++;
            }
        }
    }
    ref_count = n;

    if (ref_count)
        qsort(refs, ref_count, sizeof(*refs), cmp_verify_ref);

    for (size_t i = 0; i < ref_count; ++i)
        if (i == 0 || strcmp(refs[i].id, refs[i - 1].id) != 0)
            total += refs[i].len;

    /* pass 3: read and re-hash each distinct object once, report every file that uses a bad one */
    for (size_t i = 0; i < ref_count; )
    {
        size_t end = i + 1;
        while (end < ref_count && strcmp(refs[end].id, refs[i].id) == 0)
            ++end;

        if (cancel && *cancel)
        {
            rc = ES_ERR_CANCELLED;
            goto cleanup;
        }

        es_fail_kind kind = ES_FAIL_NONE;
        rc = stor.get_object(stor.ctx, refs[i].id, &data, &size);
        if (rc == ES_ERR_NOT_FOUND)
            kind = ES_FAIL_MISSING;
        else if (rc != ES_OK)
            goto cleanup;   /* NOMEM / IO: verify itself can't go on */
        else
        {
            rc = es_hash(data, size, out_hex);
            free(data);
            data = NULL;
            if (rc != ES_OK)
                goto cleanup;
            if (strcmp(out_hex, refs[i].id) != 0)
                kind = ES_FAIL_HASH;
        }
        rc = ES_OK;
        rep.objects++;

        if (kind != ES_FAIL_NONE)
        {
            rep.bad_objects++;
            for (size_t j = i; j < end; ++j)
            {
                /* a file with repeated content uses one object several times: report it once */
                if (j > i && strcmp(refs[j].snapshot, refs[j - 1].snapshot) == 0 &&
                    strcmp(refs[j].path, refs[j - 1].path) == 0)
                    continue;
                report_fail(on_fail, user, &rep, kind, refs[j].snapshot, refs[j].path, refs[j].id);
            }
        }

        done += refs[i].len;
        if (progress)
            progress(user, done, total, refs[i].path);

        i = end;
    }

    if (rep.problems)
        rc = ES_ERR_CORRUPT;

cleanup:
    if (report)
        *report = rep;   /* partial counts are still useful after a cancel */
    for (size_t i = 0; mans && i < snaps.count; ++i)
        es_manifest_free(mans[i]);
    free(mans);
    free(refs);
    free(data);
    es_str_list_free(&snaps);
    if (stor.close) stor.close(stor.ctx);

    return rc;
}
