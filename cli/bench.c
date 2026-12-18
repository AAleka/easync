#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN 1
#include <windows.h>

#include <easync/easync.h>
#include "util.h"
#include "scanner.h"
#include "hash.h"
#include "storage.h"
#include "bench.h"

/* The benchmark set from PROJECT.md step 13: a few big files for throughput,
   many small ones for per-file overhead. Random bytes, since zeros would all
   dedup to a single chunk. --small is the same shape, 16x less big data. */
#define BIG_FILES        4
#define BIG_SIZE         (256ull * 1024 * 1024)
#define BIG_SIZE_SMALL   (16ull * 1024 * 1024)
#define SMALL_FILES      2000
#define SMALL_FILES_SMALL 200
#define SMALL_SIZE       (8u * 1024u)

/* xorshift64*: fast, and good enough that no two chunks collide */
static uint64_t next_random(uint64_t* state)
{
    uint64_t x = *state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * 0x2545F4914F6CDD1Dull;
}

static int write_random_file(const char* path, uint64_t size, uint64_t seed, uint8_t* buf)
{
    wchar_t* w = NULL;
    int rc = es_utf8_to_wide(path, &w);
    if (rc != ES_OK)
        return rc;

    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE)
        return es_map_win_error(GetLastError());

    uint64_t state = seed * 0x9E3779B97F4A7C15ull + 1;  /* never 0, or xorshift is stuck */
    uint64_t left = size;
    while (rc == ES_OK && left > 0)
    {
        DWORD n = left > ES_CHUNK_SIZE ? ES_CHUNK_SIZE : (DWORD)left;
        for (DWORD i = 0; i + 8 <= n; i += 8)
        {
            uint64_t r = next_random(&state);
            memcpy(buf + i, &r, 8);
        }

        DWORD written = 0;
        if (!WriteFile(h, buf, n, &written, NULL))
            rc = es_map_win_error(GetLastError());
        else if (written != n)
            rc = ES_ERR_IO;
        left -= n;
    }

    CloseHandle(h);
    return rc;
}

static int generate_source(const char* src, int small, uint64_t* out_bytes, size_t* out_files)
{
    int rc = ES_OK;
    char *dir = NULL, *path = NULL;
    char name[32];
    uint8_t* buf = malloc(ES_CHUNK_SIZE);
    uint64_t big_size = small ? BIG_SIZE_SMALL : BIG_SIZE;
    int small_files = small ? SMALL_FILES_SMALL : SMALL_FILES;
    uint64_t seed = 1;

    *out_bytes = 0;
    *out_files = 0;
    if (!buf)
        return ES_ERR_NOMEM;

    rc = es_create_dir(src);
    if (rc != ES_OK)
        goto cleanup;

    for (int i = 0; i < BIG_FILES; ++i)
    {
        snprintf(name, sizeof(name), "big_%d.bin", i);
        rc = es_path_join(src, name, &path);
        if (rc == ES_OK)
            rc = write_random_file(path, big_size, seed++, buf);
        free(path);
        path = NULL;
        if (rc != ES_OK)
            goto cleanup;
        *out_bytes += big_size;
        ++*out_files;
    }

    rc = es_path_join(src, "small", &dir);
    if (rc == ES_OK)
        rc = es_create_dir(dir);
    if (rc != ES_OK)
        goto cleanup;

    for (int i = 0; i < small_files; ++i)
    {
        snprintf(name, sizeof(name), "f_%04d.bin", i);
        rc = es_path_join(dir, name, &path);
        if (rc == ES_OK)
            rc = write_random_file(path, SMALL_SIZE, seed++, buf);
        free(path);
        path = NULL;
        if (rc != ES_OK)
            goto cleanup;
        *out_bytes += SMALL_SIZE;
        ++*out_files;
    }

cleanup:
    free(dir);
    free(buf);
    return rc;
}

static int hash_chunk(void* user, const void* data, size_t n)
{
    (void)user;
    char hex[ES_HASH_HEX_LEN + 1];
    return es_hash(data, n, hex);
}

/* read + hash every file, nothing stored: the ceiling for a full backup */
static int hash_all(const char* src)
{
    es_file_list_t files;
    int rc = es_scan(src, &files);
    if (rc != ES_OK)
        return rc;

    for (size_t i = 0; rc == ES_OK && i < files.count; ++i)
    {
        if (files.items[i].is_dir)
            continue;

        char* path = NULL;
        rc = es_path_join(src, files.items[i].rel_path, &path);
        if (rc == ES_OK)
            rc = es_chunk_file(path, hash_chunk, NULL);
        free(path);
    }

    es_file_list_free(&files);
    return rc;
}

/* Deletes everything below root, then root itself. Only called on a workdir
   that was missing or empty when the bench started. */
static void remove_tree(const char* root)
{
    es_file_list_t list;
    if (es_scan(root, &list) == ES_OK)
    {
        /* sorted, so walking backwards removes children before their parent */
        for (size_t i = list.count; i-- > 0; )
        {
            char* path = NULL;
            wchar_t* w = NULL;
            if (es_path_join(root, list.items[i].rel_path, &path) == ES_OK
                && es_utf8_to_wide(path, &w) == ES_OK)
            {
                if (list.items[i].is_dir)
                    RemoveDirectoryW(w);
                else
                    DeleteFileW(w);
            }
            free(w);
            free(path);
        }
        es_file_list_free(&list);
    }

    wchar_t* w = NULL;
    if (es_utf8_to_wide(root, &w) == ES_OK)
        RemoveDirectoryW(w);
    free(w);
}

static double now_seconds(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)freq.QuadPart;
}

static void print_row(const char* phase, double secs, uint64_t bytes)
{
    double mbps = secs > 0.0 ? (double)bytes / 1e6 / secs : 0.0;
    printf("  %-26s %8.2f s %10.1f MB/s\n", phase, secs, mbps);
}

int cmd_bench(const char* workdir, int small, int keep)
{
    int rc = ES_OK, created = 0;
    char *src = NULL, *repo = NULL, *out = NULL;
    char id_full[32] = {0}, id_tmp[32] = {0};
    uint64_t bytes = 0;
    size_t nfiles = 0;
    double t = 0.0;

    /* refuse a non-empty workdir: we delete it at the end */
    es_file_list_t existing;
    rc = es_scan(workdir, &existing);
    if (rc == ES_OK)
    {
        size_t n = existing.count;
        es_file_list_free(&existing);
        if (n)
        {
            fprintf(stderr, "bench: '%s' is not empty\n", workdir);
            return 1;
        }
    }
    else if (rc == ES_ERR_NOT_FOUND)
    {
        rc = es_create_dir(workdir);
        if (rc != ES_OK)
        {
            fprintf(stderr, "bench: can't create '%s': %s\n", workdir, es_strerr(rc));
            return 1;
        }
    }
    else
    {
        fprintf(stderr, "bench: can't use '%s': %s\n", workdir, es_strerr(rc));
        return 1;
    }
    created = 1;

#ifdef _DEBUG
    printf("warning: Debug build, numbers are much slower than Release\n");
#endif

    if ((rc = es_path_join(workdir, "src", &src)) != ES_OK
        || (rc = es_path_join(workdir, "repo", &repo)) != ES_OK
        || (rc = es_path_join(workdir, "out", &out)) != ES_OK)
        goto cleanup;

    printf("generating data in %s ...\n", src);
    rc = generate_source(src, small, &bytes, &nfiles);
    if (rc != ES_OK)
        goto cleanup;
    printf("%zu files, %.1f MB (%s set); source files are in the OS cache\n\n",
        nfiles, (double)bytes / 1e6, small ? "small" : "full");

    rc = es_local_init(repo);
    if (rc != ES_OK)
        goto cleanup;

    t = now_seconds();
    rc = hash_all(src);
    if (rc != ES_OK)
        goto cleanup;
    print_row("hash only", now_seconds() - t, bytes);

    t = now_seconds();
    rc = es_backup(repo, src, NULL, NULL, NULL, id_full, 0, NULL);
    if (rc != ES_OK)
        goto cleanup;
    print_row("backup (first, full)", now_seconds() - t, bytes);

    /* snapshot ids have 1 s resolution */
    Sleep(1100);
    t = now_seconds();
    rc = es_backup(repo, src, NULL, NULL, NULL, id_tmp, 0, NULL);
    if (rc != ES_OK)
        goto cleanup;
    print_row("backup (unchanged)", now_seconds() - t, bytes);

    Sleep(1100);
    t = now_seconds();
    rc = es_backup(repo, src, NULL, NULL, NULL, id_tmp, 1, NULL);
    if (rc != ES_OK)
        goto cleanup;
    print_row("backup (unchanged, verify)", now_seconds() - t, bytes);

    t = now_seconds();
    rc = es_restore(repo, id_full, out, NULL, NULL, NULL, NULL, NULL);
    if (rc != ES_OK)
        goto cleanup;
    print_row("restore", now_seconds() - t, bytes);

cleanup:
    if (rc != ES_OK)
        fprintf(stderr, "bench failed: %s\n", es_strerr(rc));

    if (created && !keep)
        remove_tree(workdir);
    else if (keep)
        printf("\nkept %s\n", workdir);

    free(src);
    free(repo);
    free(out);
    return rc == ES_OK ? 0 : 1;
}
