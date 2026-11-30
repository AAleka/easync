#include <stdio.h>
#include <string.h>
#include <time.h>

#define WIN32_LEAN_AND_MEAN 1
#include <windows.h>

#include <easync/easync.h>
#include "scanner.h"
#include "hash.h"
#include "storage.h"

static void print_help(void);
static int cmd_scan(const char* dir);

static int print_chunk(void* user, const void* data, size_t n);
static int cmd_hash(const char* path);
static int cmd_init_local(const char* path);

static void print_progress(void* user, uint64_t done_bytes,
    uint64_t total_bytes, const char* current_path);
static int cmd_backup(const char* source, const char* repo);

int main(int argc, char** argv)
{
    SetConsoleCP(CP_UTF8);

    if (argc > 1)
    {
        if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)
        {
            print_help();
            return 0;
        }
        else if(strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0)
        {
            printf("easync version %s\n", es_version());
            return 0;
        }

        if (strcmp(argv[1], "scan") == 0)
        {
            if (argc == 2)
            {
                fprintf(stderr, "missing argument <dir> for 'scan'\n");
                print_help();
                return 1;
            }

            return cmd_scan(argv[2]);
        }
        else if (strcmp(argv[1], "hash") == 0)
        {
            if (argc == 2)
            {
                fprintf(stderr, "missing argument <file> for 'hash'\n");
                print_help();
                return 1;
            }

            return cmd_hash(argv[2]);
        }
        else if (strcmp(argv[1], "init") == 0)
        {
            if (argc == 2)
            {
                fprintf(stderr, "missing argument <path> for 'init'\n");
                print_help();
                return 1;
            }

            return cmd_init_local(argv[2]);
        }
        else if (strcmp(argv[1], "backup") == 0)
        {
            if (argc < 4)
            {
                fprintf(stderr, "missing arguments <source> and <repo> for 'backup'\n");
                print_help();
                return 1;
            }

            return cmd_backup(argv[2], argv[3]);
        }
        else
        {
            fprintf(stderr, "invalid argument '%s'\n", argv[1]);
            print_help();
            return 1;
        }
    }
    else
    {
        fprintf(stderr, "missing arguments\n");
        print_help();
        return 1;
    }
}

static void print_help(void)
{
    const char* help_msg =
        "This is a backup application.\n"
        "Usage: easync_cli <args>\n"
        "<args>:\n" \
        "    --help    / -h           - prints this help message\n"
        "    --version / -v           - prints the application version\n"
        "      scan <dir>             - scans contents of a given directory\n"
        "      hash <file>            - prints index, size and hash of each 1 MiB chunk\n"
        "      init <path>            - initialize a local repository\n"
        "      backup <source> <repo> - backup a selected directory to repo\n";
    
    printf("%s\n", help_msg);
}

static void get_datetime(const uint64_t mtime, char* buf, size_t buf_size)
{
    struct tm tm;
    time_t timestamp = (time_t)((mtime - 116444736000000000ULL) / 10000000ULL);
    if (localtime_s(&tm, &timestamp) != 0)
    {
        snprintf(buf, buf_size, "?");
        return;
    }
    strftime(buf, buf_size, "%Y-%m-%d %H:%M:%S", &tm);
}

static void get_size(const uint64_t size, char* buf, size_t buf_size)
{
    const char* units[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    double value = (double)size;
    size_t unit = 0;

    while (value >= 1024.0 && unit < 5)
    {
        value /= 1024.0;
        unit++;
    }

    if (value == 0.0)
        snprintf(buf, buf_size, "-");
    else if (unit == 0)
        snprintf(buf, buf_size, "%.0f %s", value, units[unit]);
    else
        snprintf(buf, buf_size, "%.2f %s", value, units[unit]);
}

static int cmd_scan(const char* dir)
{
    es_file_list_t list;
    int rc = es_scan(dir, &list);
    if (rc != ES_OK)
    {
        fprintf(stderr, "scan '%s': %s\n", dir, es_strerr(rc));
        return 1;
    }

    for (int i = 0; i < 142; ++i)
        printf("-");
    printf("\n");
    printf("|%-12s %-20s %-5s %-100s|\n", "SIZE", "MTIME", "DIR", "RELATIVE PATH");
    for (int i = 0; i < 142; ++i)
        printf("-");
    printf("\n");
    for (size_t i = 0; i < list.count; ++i)
    {
        char date_buf[20], size_buf[12];
        get_datetime(list.items[i].mtime, date_buf, 20);
        get_size(list.items[i].size, size_buf, 12);

        printf("|%-12s %-20s %-5d %-100s|\n", size_buf, date_buf, list.items[i].is_dir ? 1 : 0, list.items[i].rel_path);
    }
    
    for (int i = 0; i < 140; ++i)
        printf("-");
    printf("\n");

    es_file_list_free(&list);
    
    return ES_OK;
}

static int print_chunk(void* user, const void* data, size_t n)
{
    if (!user || (!data && n))
        return ES_ERR_INVALID;

    size_t* counter = user;

    char out_hex[ES_HASH_HEX_LEN + 1];
    int rc = ES_OK;

    rc = es_hash(data, n, out_hex);
    if (rc != ES_OK)
        return rc;
    
    printf("%zu %zu %s\n", *counter, n, out_hex);
    (*counter)++;

    return rc;
}

static int cmd_hash(const char* path)
{
    size_t chunk_counter = 0;
    int rc = ES_OK;

    rc = es_chunk_file(path, print_chunk, &chunk_counter);
    if (rc != ES_OK)
    {
        fprintf(stderr, "hash '%s': %s\n", path, es_strerr(rc));
        return 1;
    }

    if (chunk_counter == 0)
        printf("(empty file, 0 chunks)\n");

    return 0;
}

static int cmd_init_local(const char* path)
{
    int rc = ES_OK;

    rc = es_local_init(path);
    if (rc != ES_OK)
    {
        fprintf(stderr, "init failed: %s\n", es_strerr(rc));
        return 1;
    }

    return 0;
}

static void print_progress(void* user, uint64_t done_bytes,
    uint64_t total_bytes, const char* current_path)
{
    (void)user;

    unsigned percent = total_bytes ? (unsigned)(done_bytes * 100 / total_bytes) : 100u;
    char size_buf[12];
    get_size(done_bytes, size_buf, sizeof(size_buf));

    /* \r + fixed width: each update overwrites the previous line */
    printf("\r%3u%% %-12s %-60.60s", percent, size_buf, current_path ? current_path : "");
    fflush(stdout);
}

static int cmd_backup(const char* source, const char* repo)
{
    int rc = ES_OK;
    char id[32];

    rc = es_backup(repo, source, print_progress, NULL, NULL, id);
    printf("\n");
    if (rc != ES_OK)
    {
        fprintf(stderr, "backup failed: %s\n", es_strerr(rc));
        return 1;
    }

    printf("snapshot %s\n", id);

    return 0;
}