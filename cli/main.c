#include <stdio.h>
#include <string.h>
#include <time.h>

#define WIN32_LEAN_AND_MEAN 1
#include <windows.h>

#include <easync/easync.h>
#include "scanner.h"
#include "hash.h"
#include "storage.h"
#include "bench.h"

static void print_help(void);
static int cmd_scan(const char* dir);

static int print_chunk(void* user, const void* data, size_t n);
static int cmd_hash(const char* path);
static int cmd_init_local(const char* path);

static void print_progress(void* user, uint64_t done_bytes,
    uint64_t total_bytes, const char* current_path);
static int cmd_backup(const char* source, const char* repo, int verify);

static int cmd_list(const char* repo);

static int cmd_restore(const char* repo, const char* snapshot, const char* target);

static int cmd_verify(const char* repo);

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define MAX_ARGS 3

enum
{
    OPT_VERIFY = 1u << 0,
    OPT_SMALL  = 1u << 1,
    OPT_KEEP   = 1u << 2,
};

typedef struct
{
    const char* name;
    unsigned    bit;
    const char* help;
} option_t;

static const option_t options[] =
{
    { "--verify", OPT_VERIFY, "re-read and hash every file, even unchanged ones" },
    { "--small",  OPT_SMALL,  "16x less data (~70 MB) for a quick run" },
    { "--keep",   OPT_KEEP,   "don't delete <workdir> afterwards" },
};

static int run_scan(char** args, unsigned opts)    { (void)opts; return cmd_scan(args[0]); }
static int run_hash(char** args, unsigned opts)    { (void)opts; return cmd_hash(args[0]); }
static int run_init(char** args, unsigned opts)    { (void)opts; return cmd_init_local(args[0]); }
static int run_backup(char** args, unsigned opts)  { return cmd_backup(args[0], args[1], (opts & OPT_VERIFY) != 0); }
static int run_list(char** args, unsigned opts)    { (void)opts; return cmd_list(args[0]); }
static int run_restore(char** args, unsigned opts) { (void)opts; return cmd_restore(args[0], args[1], args[2]); }
static int run_verify(char** args, unsigned opts)  { (void)opts; return cmd_verify(args[0]); }
static int run_bench(char** args, unsigned opts)   { return cmd_bench(args[0], (opts & OPT_SMALL) != 0, (opts & OPT_KEEP) != 0); }

typedef struct
{
    const char* name;
    const char* args;
    int         nargs;
    unsigned    opts;
    const char* help;
    int         (*run)(char** args, unsigned opts);
} command_t;

static const command_t commands[] =
{
    { "scan",    "<dir>",                      1, 0,          "list what a backup of <dir> would see",            run_scan },
    { "hash",    "<file>",                     1, 0,          "print index, size and hash of each 1 MiB chunk",   run_hash },
    { "init",    "<repo>",                     1, 0,          "create an empty repository",                       run_init },
    { "backup",  "<source> <repo>",            2, OPT_VERIFY, "back up <source>; skips files with unchanged size+mtime", run_backup },
    { "list",    "<repo>",                     1, 0,          "list the snapshots in <repo>",                     run_list },
    { "restore", "<repo> <snapshot> <target>", 3, 0,          "restore a snapshot into a new or empty folder",    run_restore },
    { "verify",  "<repo>",                     1, 0,          "re-hash every object every snapshot needs",        run_verify },
    { "bench",   "<workdir>",                  1, OPT_SMALL | OPT_KEEP,
                                                              "time hash, backup and restore on ~1 GB of generated data", run_bench },
};

static int is_help_flag(const char* s)
{
    return strcmp(s, "--help") == 0 || strcmp(s, "-h") == 0;
}

static const command_t* find_command(const char* name)
{
    for (size_t i = 0; i < ARRAY_LEN(commands); ++i)
        if (strcmp(commands[i].name, name) == 0)
            return &commands[i];
    return NULL;
}

static const option_t* find_option(const char* name)
{
    for (size_t i = 0; i < ARRAY_LEN(options); ++i)
        if (strcmp(options[i].name, name) == 0)
            return &options[i];
    return NULL;
}

/* "backup <source> <repo> [--verify]", returns the number of chars printed */
static int print_synopsis(FILE* f, const command_t* c)
{
    int n = fprintf(f, "%s %s", c->name, c->args);
    for (size_t i = 0; i < ARRAY_LEN(options); ++i)
        if (c->opts & options[i].bit)
            n += fprintf(f, " [%s]", options[i].name);
    return n;
}

static void print_options(FILE* f, const command_t* c, int indent)
{
    for (size_t i = 0; i < ARRAY_LEN(options); ++i)
        if (c->opts & options[i].bit)
            fprintf(f, "%*s%-10s %s\n", indent, "", options[i].name, options[i].help);
}

static void print_command_help(FILE* f, const command_t* c)
{
    fprintf(f, "usage: easync_cli ");
    print_synopsis(f, c);
    fprintf(f, "\n\n%s\n", c->help);
    if (c->opts)
    {
        fprintf(f, "\noptions:\n");
        print_options(f, c, 2);
    }
}

/* Parses argv[2..] for command c: options may appear anywhere, "--" ends
   them (for a path starting with '-'), -h/--help prints the command's help. */
static int run_command(const command_t* c, int argc, char** argv)
{
    char* args[MAX_ARGS] = {0};
    int nargs = 0, options_done = 0;
    unsigned opts = 0;

    for (int i = 2; i < argc; ++i)
    {
        const char* a = argv[i];

        if (!options_done && strcmp(a, "--") == 0)
        {
            options_done = 1;
            continue;
        }

        /* a lone "-" is a (strange) path, not an option */
        if (!options_done && a[0] == '-' && a[1] != '\0')
        {
            if (is_help_flag(a))
            {
                print_command_help(stdout, c);
                return 0;
            }

            const option_t* o = find_option(a);
            if (!o || !(c->opts & o->bit))
            {
                fprintf(stderr, "unknown option '%s' for '%s'\n\n", a, c->name);
                print_command_help(stderr, c);
                return 1;
            }
            opts |= o->bit;
            continue;
        }

        if (nargs == c->nargs)
        {
            fprintf(stderr, "too many arguments for '%s' (unexpected '%s')\n\n", c->name, a);
            print_command_help(stderr, c);
            return 1;
        }
        args[nargs++] = argv[i];
    }

    if (nargs < c->nargs)
    {
        fprintf(stderr, "missing arguments for '%s': expected %s\n\n", c->name, c->args);
        print_command_help(stderr, c);
        return 1;
    }

    return c->run(args, opts);
}

int main(int argc, char** argv)
{
    SetConsoleCP(CP_UTF8);

    if (argc < 2)
    {
        fprintf(stderr, "missing command\n\n");
        print_help();
        return 1;
    }

    const char* cmd = argv[1];

    /* "help" and "help <command>" as well as -h/--help */
    if (is_help_flag(cmd) || strcmp(cmd, "help") == 0)
    {
        const command_t* c = argc > 2 ? find_command(argv[2]) : NULL;
        if (c)
            print_command_help(stdout, c);
        else
            print_help();
        return 0;
    }

    if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "-v") == 0)
    {
        printf("easync version %s\n", es_version());
        return 0;
    }

    const command_t* c = find_command(cmd);
    if (!c)
    {
        fprintf(stderr, "unknown command '%s'\n\n", cmd);
        print_help();
        return 1;
    }

    return run_command(c, argc, argv);
}

static void print_help(void)
{
    /* widest synopsis decides where the descriptions start */
    int width = 0;
    for (size_t i = 0; i < ARRAY_LEN(commands); ++i)
    {
        int n = (int)(strlen(commands[i].name) + 1 + strlen(commands[i].args));
        for (size_t j = 0; j < ARRAY_LEN(options); ++j)
            if (commands[i].opts & options[j].bit)
                n += (int)strlen(options[j].name) + 3;  /* " [" + "]" */
        if (n > width)
            width = n;
    }

    printf("easync - incremental folder backups\n\n"
           "usage: easync_cli <command> [args] [options]\n\n"
           "commands:\n");

    for (size_t i = 0; i < ARRAY_LEN(commands); ++i)
    {
        printf("  ");
        int n = print_synopsis(stdout, &commands[i]);
        printf("%*s  %s\n", width - n, "", commands[i].help);
        print_options(stdout, &commands[i], 6);
    }

    printf("\n"
           "  help [command], -h, --help   show this help, or help for one command\n"
           "  -v, --version                print the version\n");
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

static void get_duration(uint64_t secs, char* buf, size_t buf_size)
{
    if (secs >= 3600)
        snprintf(buf, buf_size, "%llu:%02llu:%02llu",
            secs / 3600, secs / 60 % 60, secs % 60);
    else
        snprintf(buf, buf_size, "%02llu:%02llu", secs / 60, secs % 60);
}

#define PROGRESS_REDRAW_MS 100

/* passed as `user` to print_progress */
typedef struct {
    ULONGLONG start_ms;
    ULONGLONG last_draw_ms;  /* 0 = nothing drawn yet */
    uint64_t  done_bytes;
} progress_state;

static void progress_start(progress_state* st)
{
    st->start_ms = GetTickCount64();
    st->last_draw_ms = 0;
    st->done_bytes = 0;
}

static void print_progress(void* user, uint64_t done_bytes,
    uint64_t total_bytes, const char* current_path)
{
    progress_state* st = user;
    ULONGLONG now = GetTickCount64();

    st->done_bytes = done_bytes;

    /* the console is slow: redraw ~10x per second, but always draw the last update */
    if (st->last_draw_ms && now - st->last_draw_ms < PROGRESS_REDRAW_MS && done_bytes < total_bytes)
        return;
    st->last_draw_ms = now;

    unsigned percent = total_bytes ? (unsigned)(done_bytes * 100 / total_bytes) : 100u;
    char size_buf[12], speed_buf[12], eta_buf[12];
    get_size(done_bytes, size_buf, sizeof(size_buf));

    /* average since start: steadier than the speed of the last chunk */
    double secs = (double)(now - st->start_ms) / 1000.0;
    double speed = secs > 0.0 ? (double)done_bytes / secs : 0.0;
    get_size((uint64_t)speed, speed_buf, sizeof(speed_buf));

    if (speed > 0.0)
        get_duration((uint64_t)((double)(total_bytes - done_bytes) / speed), eta_buf, sizeof(eta_buf));
    else
        snprintf(eta_buf, sizeof(eta_buf), "--:--");

    /* \r + fixed width: each update overwrites the previous line */
    printf("\r%3u%% %-10s %10s/s  ETA %-8s %-40.40s",
        percent, size_buf, speed_buf, eta_buf, current_path ? current_path : "");
    fflush(stdout);
}

static void print_summary(const progress_state* st)
{
    ULONGLONG ms = GetTickCount64() - st->start_ms;
    char size_buf[12], speed_buf[12], time_buf[12];

    get_size(st->done_bytes, size_buf, sizeof(size_buf));
    get_size(ms ? st->done_bytes * 1000 / ms : 0, speed_buf, sizeof(speed_buf));
    get_duration(ms / 1000, time_buf, sizeof(time_buf));

    printf("%s in %s (%.1f s, avg %s/s)\n", size_buf, time_buf, (double)ms / 1000.0, speed_buf);
}

/* only the lines that apply */
static void print_fail(const es_error_info_t* err)
{
    if (err->kind == ES_FAIL_NONE)
        return;

    if (err->snapshot[0] != '\0')
        fprintf(stderr, "  snapshot: %s\n", err->snapshot);
    if (err->path[0] != '\0')
        fprintf(stderr, "  file:     %s\n", err->path);
    fprintf(stderr, "  reason:   %s\n", es_fail_kind_str(err->kind));
    if (err->object_id[0] != '\0')
        fprintf(stderr, "  object:   %s\n", err->object_id);
}

static int cmd_backup(const char* source, const char* repo, int verify)
{
    int rc = ES_OK;
    char id[32];
    progress_state st;
    es_error_info_t err;

    progress_start(&st);
    rc = es_backup(repo, source, print_progress, &st, NULL, id, verify, &err);
    printf("\n");
    if (rc != ES_OK)
    {
        fprintf(stderr, "backup failed: %s\n", es_strerr(rc));
        print_fail(&err);
        if (err.kind == ES_FAIL_MANIFEST)
            fprintf(stderr, "use --verify to back up without reading the damaged snapshot\n");
        return 1;
    }

    print_summary(&st);
    printf("snapshot %s\n", id);

    return 0;
}

static int cmd_list(const char* repo)
{
    int rc = ES_OK;
    es_str_list_t list;

    rc = es_list(repo, &list);
    if (rc != ES_OK)
    {
        fprintf(stderr, "list failed: %s\n", es_strerr(rc));
        return 1;
    }

    for (size_t i = 0; i < list.count; ++i)
        printf("%zu: %s\n", i, list.items[i]);
    
    es_str_list_free(&list);

    return 0;
}

static int cmd_restore(const char* repo, const char* snapshot, const char* target)
{
    int rc = ES_OK;
    progress_state st;
    es_error_info_t err;

    progress_start(&st);
    rc = es_restore(repo, snapshot, target, print_progress, &st, NULL, &err, NULL);
    printf("\n");
    if (rc != ES_OK)
    {
        fprintf(stderr, "restore failed: %s\n", es_strerr(rc));
        print_fail(&err);
        return 1;
    }

    print_summary(&st);
    printf("Restored %s to %s\n", snapshot, target);

    return 0;
}
static void print_verify_fail(void* user, const es_error_info_t* fail)
{
    (void)user;

    /* end the progress line first so the report doesn't land in the middle of it */
    printf("\n");
    fflush(stdout);
    fprintf(stderr, "problem:\n");
    print_fail(fail);
}

static int cmd_verify(const char* repo)
{
    int rc = ES_OK;
    progress_state st;
    es_verify_report_t rep;

    progress_start(&st);
    rc = es_verify(repo, print_progress, print_verify_fail, &st, NULL, &rep);
    printf("\n");
    if (rc != ES_OK && rc != ES_ERR_CORRUPT)
    {
        fprintf(stderr, "verify failed: %s\n", es_strerr(rc));
        return 1;
    }

    print_summary(&st);
    printf("%llu snapshots (%llu unreadable), %llu objects checked (%llu missing or damaged)\n",
        (unsigned long long)rep.snapshots, (unsigned long long)rep.bad_snapshots,
        (unsigned long long)rep.objects, (unsigned long long)rep.bad_objects);

    if (rc == ES_ERR_CORRUPT)
    {
        fflush(stdout);   /* piped stdout is buffered: keep the summary above this line */
        fprintf(stderr, "verify found %llu problem(s)\n", (unsigned long long)rep.problems);
        return 1;
    }

    printf("repository OK\n");
    return 0;
}
