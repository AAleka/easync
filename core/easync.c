#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN 1
#include <windows.h>
#include <sysinfoapi.h>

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


const char* es_version(void)
{
    return "0.1.0";
}

static int backup_chunk(void* user, const void* data, size_t n)
{
    if (!user || (!data && n))
        return VS_ERR_INVALID;

    backup_ctx* ctx = user;
    int rc = VS_OK, object_exists = 0;
    char out_hex[VS_HASH_HEX_LEN + 1];

    if (ctx->cancel && *ctx->cancel)
        return VS_ERR_CANCELLED;

    rc = es_hash(data, n, out_hex);
    if (rc != VS_OK)
        return rc;

    rc = ctx->st->has_object(ctx->st->ctx, out_hex, &object_exists);
    if (rc != VS_OK)
        return rc;
    else if (!object_exists)
    {
        rc = ctx->st->put_object(ctx->st->ctx, out_hex, data, n);
        if (rc != VS_OK)
            return rc;
        ctx->new_objects++;
    }

    rc = es_manifest_add_chunk(ctx->man, out_hex);
    if (rc != VS_OK)
        return rc;

    ctx->done += n;
    if (ctx->progress)
        ctx->progress(ctx->user, ctx->done, ctx->total, ctx->current_path);

    return rc;
}

const char* es_strerr(int err)
{
    switch (err)
    {
        case VS_OK:
            return "Success";
        case VS_ERR_NOMEM:
            return "malloc failed";
        case VS_ERR_INVALID:
            return "bad argument";
        case VS_ERR_IO:
            return "reading or writing failed";
        case VS_ERR_NOT_FOUND:
            return "file, object or snapshot doesn't exist";
        case VS_ERR_CORRUPT:
            return "data on disk is damaged or malformed";
        case VS_ERR_CANCELLED:
            return "user pressed cancel";
        default:
            return "unknown error code";
    }
}

static int get_system_time(char utc_time[17])
{
    if (!utc_time)
        return VS_ERR_INVALID;

    SYSTEMTIME st;
    GetSystemTime(&st);

    if (snprintf(utc_time, 17, "%04u%02u%02uT%02u%02u%02uZ", 
        (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay, 
        (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond) != 16)
        return VS_ERR_INVALID;

    return VS_OK;
}

int es_backup(const char* repo, const char* source, 
    es_progress_fn progress, void* user, volatile int* cancel,
    char out_snapshot_id[32])
{
    if (!repo || !source || !out_snapshot_id)
        return VS_ERR_INVALID;

    int rc = VS_OK, inside = 1;
    void* buf = NULL;
    size_t len = 0;
    es_storage_t stor = {0};
    es_file_list_t files;
    es_manifest_t* man = NULL;
    backup_ctx ctx = {0};
    ctx.cancel = cancel;
    ctx.progress = progress;
    ctx.user = user;

    es_file_list_init(&files);
    rc = path_is_inside(repo, source, &inside);
    if (rc != VS_OK)
        goto cleanup;
    else if (inside)
    {
        rc = VS_ERR_INVALID;
        goto cleanup;
    }

    rc = es_local_open(repo, &stor);
    if (rc != VS_OK)
        goto cleanup;
    ctx.st = &stor;

    rc = es_scan(source, &files);
    if (rc != VS_OK)
        goto cleanup;

    for (size_t i = 0; i < files.count; ++i)
        ctx.total += files.items[i].size;

    char created[17];
    rc = get_system_time(created);
    if (rc != VS_OK)
        goto cleanup;

    rc = es_manifest_create(source, created, &man);
    if (rc != VS_OK)
        goto cleanup;
    ctx.man = man;

    for (size_t i = 0; i < files.count; ++i)
    {
        rc = es_manifest_add_entry(man, &files.items[i]);
        if (rc != VS_OK)
            goto cleanup;

        if (!files.items[i].is_dir)
        {
            char* full_path = NULL;
            rc = es_path_join(source, files.items[i].rel_path, &full_path);
            if (rc != VS_OK)
                goto cleanup;

            ctx.current_path = files.items[i].rel_path;
            rc = es_chunk_file(full_path, backup_chunk, &ctx);
            free(full_path);
            if (rc != VS_OK)
                goto cleanup;
        }
    }

    if (ctx.cancel && *ctx.cancel)
    {
        rc = VS_ERR_CANCELLED;
        goto cleanup;
    }

    rc = es_manifest_serialize(man, &buf, &len);
    if (rc != VS_OK)
        goto cleanup;

    rc = stor.put_snapshot(stor.ctx, created, buf, len);
    if (rc != VS_OK)
        goto cleanup;

    memcpy(out_snapshot_id, created, sizeof(created));

cleanup:
    es_manifest_free(man);
    es_file_list_free(&files);
    if (stor.close) stor.close(stor.ctx);
    free(buf);

    return rc;
}