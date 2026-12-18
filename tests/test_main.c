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
#include "manifest.h"

/* MSVC Debug builds only: the CRT debug heap tracks every allocation. */
#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#define ES_CRT_DEBUG 1
/* ASan replaces the allocator, so the debug heap sees nothing: configure
   with -DES_ASAN=OFF to get leak checks. */
#ifndef __SANITIZE_ADDRESS__
#define ES_LEAK_CHECK 1
#endif
#endif

static int g_failures = 0;

#ifndef ES_TEST_DIR
#define ES_TEST_DIR "build"
#endif

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", \
                __FILE__, __LINE__, #cond); \
            g_failures++; \
        } \
    } while(0)

#define CHECK_STR_EQ(a, b) \
    do { \
        if (!(a) || !(b)) { \
            fprintf(stderr, "%s:%d: CHECK_STR_EQ failed: passed NULL\n", \
                __FILE__, __LINE__); \
            g_failures++; \
        } \
        else if (strcmp((a), (b)) != 0) { \
            fprintf(stderr, "%s:%d: CHECK_STR_EQ failed: %s != %s\n", \
                __FILE__, __LINE__, (a), (b)); \
            g_failures++; \
        } \
    } while(0)

#define CHECK_STR_NOTEQ(a, b) \
    do { \
        if (!(a) || !(b)) { \
            fprintf(stderr, "%s:%d: CHECK_STR_NOTEQ failed: passed NULL\n", \
                __FILE__, __LINE__); \
            g_failures++; \
        } \
        else if (strcmp((a), (b)) == 0) { \
            fprintf(stderr, "%s:%d: CHECK_STR_NOTEQ failed: %s != %s\n", \
                __FILE__, __LINE__, (a), (b)); \
            g_failures++; \
        } \
    } while(0)

typedef struct {
    const char* name;
    void (*func)(void);
} Test;

#define TEST(fn) { #fn, fn }

static void test_strerr(void)
{
    CHECK_STR_EQ(es_strerr(ES_OK), "Success");
    CHECK(es_strerr(ES_ERR_NOMEM) != NULL);
    CHECK(es_strerr(ES_ERR_INVALID) != NULL);
    CHECK(es_strerr(ES_ERR_IO) != NULL);
    CHECK(es_strerr(ES_ERR_NOT_FOUND) != NULL);
    CHECK(es_strerr(ES_ERR_CORRUPT) != NULL);
    CHECK(es_strerr(ES_ERR_CANCELLED) != NULL);
    CHECK(es_strerr(ES_ERR_NOMEM)[0] != '\0');
    CHECK(es_strerr(ES_ERR_INVALID)[0] != '\0');
    CHECK(es_strerr(ES_ERR_IO)[0] != '\0');
    CHECK(es_strerr(ES_ERR_NOT_FOUND)[0] != '\0');
    CHECK(es_strerr(ES_ERR_CORRUPT)[0] != '\0');
    CHECK(es_strerr(ES_ERR_CANCELLED)[0] != '\0');
    CHECK(es_strerr(42) != NULL);
    CHECK_STR_EQ(es_strerr(42), "unknown error code");
} 

static void test_es_str_list_init(void)
{
    es_str_list_t list;
    es_str_list_init(&list);

    CHECK(list.count == 0);
    CHECK(list.capacity == 0);
    CHECK(list.items == NULL);

    es_str_list_free(&list);

    es_str_list_init(NULL);
}

static void test_es_str_list_push_basic(void)
{
    es_str_list_t list;
    es_str_list_init(&list);

    const char* a = "aa";
    const char* b = "bb";
    const char* c = "cc";

    CHECK(es_str_list_push(&list, a) == ES_OK);
    CHECK(es_str_list_push(&list, b) == ES_OK);
    CHECK(es_str_list_push(&list, c) == ES_OK);

    CHECK(list.count == 3);
    CHECK(list.capacity == 8);
    CHECK_STR_EQ(list.items[0], a);
    CHECK_STR_EQ(list.items[1], b);
    CHECK_STR_EQ(list.items[2], c);

    es_str_list_free(&list);
}

static void test_es_str_list_push_copies(void)
{
    es_str_list_t list;
    es_str_list_init(&list);

    char buf[] = "abc";
    CHECK(es_str_list_push(&list, buf) == ES_OK);
    CHECK(list.items[0] != buf);

    buf[0] = 'd';
    CHECK_STR_NOTEQ(list.items[0], buf);

    es_str_list_free(&list);
}

static void test_es_str_list_growth(void)
{
    es_str_list_t list;
    es_str_list_init(&list);

    const char* a = "aa";
    const char* b = "bb";
    const char* c = "cc";

    CHECK(es_str_list_push(&list, a) == ES_OK);
    CHECK(es_str_list_push(&list, b) == ES_OK);
    CHECK(es_str_list_push(&list, c) == ES_OK);
    CHECK(es_str_list_push(&list, a) == ES_OK);
    CHECK(es_str_list_push(&list, b) == ES_OK);
    CHECK(es_str_list_push(&list, c) == ES_OK);
    CHECK(es_str_list_push(&list, a) == ES_OK);
    CHECK(es_str_list_push(&list, b) == ES_OK);
    CHECK(list.capacity == 8);
    CHECK(es_str_list_push(&list, c) == ES_OK);

    CHECK(list.count == 9);
    CHECK(list.capacity == 16);
    for (size_t i = 0; i < list.count; ++i)
    {
        if (i % 3 == 0)
            CHECK_STR_EQ(list.items[i], a);
        else if (i % 3 == 1)
            CHECK_STR_EQ(list.items[i], b);
        else if (i % 3 == 2)
            CHECK_STR_EQ(list.items[i], c);
    }

    es_str_list_free(&list);
}

static void test_es_str_list_many(void)
{    
    es_str_list_t list;
    es_str_list_init(&list);

    const int num_files = 100000;
    
    for (int i = 0; i < num_files; ++i)
    {
        char file_name[64];
        snprintf(file_name, 64, "file_%d", i);
        CHECK(es_str_list_push(&list, file_name) == ES_OK);
    }

    CHECK(list.count == num_files);
    CHECK(list.capacity == 131072);
    CHECK_STR_EQ(list.items[0], "file_0");
    CHECK_STR_EQ(list.items[50000], "file_50000");
    CHECK_STR_EQ(list.items[99999], "file_99999");

    es_str_list_free(&list);
}

static void test_es_str_list_invalid(void)
{
    es_str_list_t list;
    es_str_list_init(&list);

    CHECK(es_str_list_push(NULL, "x") == ES_ERR_INVALID);
    CHECK(es_str_list_push(&list, NULL) == ES_ERR_INVALID);
    CHECK(list.count == 0);
    CHECK(list.capacity == 0);
    CHECK(list.items == NULL);

    es_str_list_free(&list);
}

static void test_es_str_list_free(void)
{
    es_str_list_t list;
    es_str_list_init(&list);

    const char* a = "aa";
    const char* b = "bb";
    const char* c = "cc";

    CHECK(es_str_list_push(&list, a) == ES_OK);
    CHECK(es_str_list_push(&list, b) == ES_OK);
    CHECK(es_str_list_push(&list, c) == ES_OK);

    CHECK(list.count == 3);
    CHECK(list.capacity == 8);
    CHECK_STR_EQ(list.items[0], a);
    CHECK_STR_EQ(list.items[1], b);
    CHECK_STR_EQ(list.items[2], c);

    es_str_list_free(&list);

    CHECK(list.count == 0);
    CHECK(list.capacity == 0);
    CHECK(list.items == NULL);

    es_str_list_free(&list);

    CHECK(es_str_list_push(&list, a) == ES_OK);
    CHECK(es_str_list_push(&list, b) == ES_OK);
    CHECK(es_str_list_push(&list, c) == ES_OK);

    CHECK(list.count == 3);
    CHECK(list.capacity == 8);
    CHECK_STR_EQ(list.items[0], a);
    CHECK_STR_EQ(list.items[1], b);
    CHECK_STR_EQ(list.items[2], c);

    es_str_list_free(&list);
}

static void test_es_str_list_empty_string(void)
{
    es_str_list_t list;
    es_str_list_init(&list);

    const char* a = "";

    CHECK(es_str_list_push(&list, a) == ES_OK);

    CHECK(list.count == 1);
    CHECK(list.capacity == 8);
    CHECK_STR_EQ(list.items[0], a);

    es_str_list_free(&list);
}

static void test_es_utf8_to_wide(void)
{
    wchar_t* w = NULL;

    CHECK(es_utf8_to_wide("\xC3\x9C\xE6\x97\xA5", &w) == ES_OK);
    CHECK(w != NULL);
    CHECK(wcslen(w) == 2);
    CHECK(w[0] == 0x00DC);
    CHECK(w[1] == 0x65E5);
    free(w);
    w = NULL;

    CHECK(es_utf8_to_wide("\xF0\x9F\x98\x80", &w) == ES_OK);   /* 😀 */
    CHECK(w != NULL);
    CHECK(wcslen(w) == 2);
    CHECK(w[0] == 0xD83D);
    CHECK(w[1] == 0xDE00);
    free(w);
    w = NULL;

    CHECK(es_utf8_to_wide("", &w) == ES_OK);
    CHECK(w != NULL);
    CHECK(wcslen(w) == 0);
    free(w);
    w = NULL;

    CHECK(es_utf8_to_wide("\xFF", &w) == ES_ERR_INVALID);
    CHECK(es_utf8_to_wide(NULL, &w) == ES_ERR_INVALID);
    CHECK(es_utf8_to_wide("a", NULL) == ES_ERR_INVALID);
    CHECK(w == NULL);
}

static void test_es_wide_to_utf8(void)
{
    const wchar_t in[] = { 0x00DC, 0x65E5, 0 };   /* "Ü日" */
    char* out = NULL;

    CHECK(es_wide_to_utf8(in, &out) == ES_OK);
    CHECK(out != NULL);
    CHECK(strlen(out) == 5);
    CHECK_STR_EQ(out, "\xC3\x9C\xE6\x97\xA5");
    free(out);
    out = NULL;

    const wchar_t lone[] = { 0xD800, 0 };
    CHECK(es_wide_to_utf8(lone, &out) == ES_ERR_INVALID);
    CHECK(es_wide_to_utf8(NULL, &out) == ES_ERR_INVALID);
    CHECK(es_wide_to_utf8(in, NULL) == ES_ERR_INVALID);
    CHECK(out == NULL);
}

static void test_es_utf8_to_wide_to_utf8(void)
{
    const char* in[] = {
        "Fotos/\xC3\x9Cn\xC3\xAF" "c\xC3\xB8" "d\xC3\xA9/\xE6\x97\xA5\xE6\x9C\xAC.txt",   /* "Fotos/Ünïcødé/日本.txt" */
        "",
    };

    for (size_t i = 0; i < sizeof(in) / sizeof(in[0]); ++i)
    {
        wchar_t* w = NULL;
        char* out = NULL;

        CHECK(es_utf8_to_wide(in[i], &w) == ES_OK);
        CHECK(es_wide_to_utf8(w, &out) == ES_OK);
        CHECK_STR_EQ(out, in[i]);

        free(w);
        free(out);
    }
}

static void test_es_path_join(void)
{
    char* result = NULL;

    CHECK(es_path_join("/root/", "home/test.txt", &result) == ES_OK);
    CHECK_STR_EQ(result, "/root/home/test.txt");
    free(result);
    result = NULL;

    CHECK(es_path_join("/root", "home/test.txt", &result) == ES_OK);
    CHECK_STR_EQ(result, "/root/home/test.txt");
    free(result);
    result = NULL;

    CHECK(es_path_join("/root/home/test.txt", "", &result) == ES_OK);
    CHECK_STR_EQ(result, "/root/home/test.txt");
    free(result);
    result = NULL;

    CHECK(es_path_join("/root/home/test.txt", NULL, &result) == ES_ERR_INVALID);
    CHECK(es_path_join("/root/home/test.txt", "", NULL) == ES_ERR_INVALID);
    CHECK(es_path_join(NULL, "/root/home/test.txt", &result) == ES_ERR_INVALID);

    CHECK(es_path_join("", "/root/home/test.txt", &result) == ES_OK);
    CHECK_STR_EQ(result, "/root/home/test.txt");
    free(result);
    result = NULL;

    CHECK(es_path_join("C:/Backups", "objects", &result) == ES_OK);
    CHECK_STR_EQ(result, "C:/Backups/objects");
    free(result);
    result = NULL;

    CHECK(es_path_join("C:\\Backups\\", "x", &result) == ES_OK);
    CHECK_STR_EQ(result, "C:\\Backups\\x");
    free(result);
    result = NULL;

    CHECK(es_path_join("C:", "x", &result) == ES_OK);
    CHECK_STR_EQ(result, "C:/x");
    free(result);
    result = NULL;

    CHECK(es_path_join("", "", &result) == ES_ERR_INVALID);
    CHECK(result == NULL);
}

static void test_es_path_full(void)
{
    char *a = NULL, *b = NULL, *cwd = NULL;

    /* absolute: separators normalized, trailing separator dropped */
    CHECK(es_path_full("C:\\Users\\me\\Photos\\", &a) == ES_OK);
    CHECK_STR_EQ(a, "C:/Users/me/Photos");
    free(a);
    a = NULL;

    CHECK(es_path_full("C:/Users/./me/../me/Photos", &a) == ES_OK);
    CHECK_STR_EQ(a, "C:/Users/me/Photos");
    free(a);
    a = NULL;

    /* a drive root keeps its slash */
    CHECK(es_path_full("C:\\", &a) == ES_OK);
    CHECK_STR_EQ(a, "C:/");
    free(a);
    a = NULL;

    /* relative: resolved against the current directory, all spellings agree */
    CHECK(es_path_full(".", &cwd) == ES_OK);
    CHECK(es_path_full("some/dir", &a) == ES_OK);
    CHECK(es_path_full("some\\dir\\", &b) == ES_OK);
    CHECK_STR_EQ(a, b);
    if (a && cwd)
    {
        size_t n = strlen(cwd);
        CHECK(strncmp(a, cwd, n) == 0);
        CHECK_STR_EQ(a + n, "/some/dir");
        CHECK(strchr(a, '\\') == NULL);
    }
    free(a);
    free(b);
    free(cwd);
    a = NULL;

    CHECK(es_path_full(NULL, &a) == ES_ERR_INVALID);
    CHECK(es_path_full("", &a) == ES_ERR_INVALID);
    CHECK(a == NULL);
    CHECK(es_path_full("x", NULL) == ES_ERR_INVALID);
}

static void test_es_hex(void)
{
    uint8_t b[] = { 0x00, 0xAB, 0xFF };
    char out[7];
    es_hex(b, 3, out);
    CHECK_STR_EQ(out, "00abff");

    char empty[1];
    es_hex(b, 0, empty);
    CHECK_STR_EQ(empty, "");

    uint8_t all[] = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF };
    char out2[17];
    es_hex(all, 8, out2);
    CHECK_STR_EQ(out2, "0123456789abcdef");
}

static void test_es_file_list_init(void)
{
    es_file_list_t list;
    es_file_list_init(&list);

    CHECK(list.count == 0);
    CHECK(list.capacity == 0);
    CHECK(list.items == NULL);

    es_file_list_free(&list);

    es_file_list_init(NULL);
}

static void test_es_file_list_push(void)
{
    es_file_list_t list;
    es_file_list_init(&list);

    const int num_entries = 100000;
    
    for (int i = 0; i < num_entries; ++i)
    {
        es_file_entry_t f;
        char rel_path[64];
        if (i % 3 == 0)
        {
            snprintf(rel_path, 64, "/test/dir_%d", i);
            f.is_dir = 1;
            f.rel_path = rel_path;
            f.size = 4324235;
            f.mtime = 54356546;
        }
        else
        {
            snprintf(rel_path, 64, "/test/file_%d", i);
            f.is_dir = 0;
            f.rel_path = rel_path;
            f.size = 3424234;
            f.mtime = 6457568758;
        }

        CHECK(es_file_list_push(&list, &f) == ES_OK);
    }

    CHECK(list.capacity == 131072);
    CHECK_STR_EQ(list.items[1].rel_path, "/test/file_1");
    CHECK(list.items[1].is_dir == 0);
    CHECK(list.items[1].size == 3424234);
    CHECK(list.items[1].mtime == 6457568758);
    CHECK_STR_EQ(list.items[99999].rel_path, "/test/dir_99999");
    CHECK(list.items[99999].is_dir == 1);
    CHECK(list.items[99999].size == 4324235);
    CHECK(list.items[99999].mtime == 54356546);

    es_file_list_free(&list);
}

static void test_es_file_list_free(void)
{
    es_file_list_t list;
    es_file_list_init(&list);

    es_file_entry_t f = {5435345, 3123123213, 0, "/test/test.txt"};
    es_file_entry_t d = {432423445, 3331221313, 1, "/test/tests/"};

    CHECK(es_file_list_push(&list, &f) == ES_OK);
    CHECK(es_file_list_push(&list, &d) == ES_OK);

    CHECK(list.count == 2);
    CHECK(list.capacity == 8);
    CHECK_STR_EQ(list.items[0].rel_path, "/test/test.txt");
    CHECK_STR_EQ(list.items[1].rel_path, "/test/tests/");

    es_file_list_free(&list);

    CHECK(list.count == 0);
    CHECK(list.capacity == 0);
    CHECK(list.items == NULL);

    es_file_list_free(&list);

    CHECK(es_file_list_push(&list, &f) == ES_OK);
    CHECK(es_file_list_push(&list, &d) == ES_OK);

    CHECK(list.count == 2);
    CHECK(list.capacity == 8);
    CHECK_STR_EQ(list.items[0].rel_path, "/test/test.txt");
    CHECK_STR_EQ(list.items[1].rel_path, "/test/tests/");

    es_file_list_free(&list);
}

static int make_dir(const char* root, const char* rel)
{
    char* path = NULL;
    wchar_t* w = NULL;
    int ok = es_path_join(root, rel, &path) == ES_OK
          && es_utf8_to_wide(path, &w) == ES_OK
          && (CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
    free(w);
    free(path);
    return ok;
}

static int make_file(const char* root, const char* rel, unsigned long size)
{
    char* path = NULL;
    wchar_t* w = NULL;
    int ok = es_path_join(root, rel, &path) == ES_OK
          && es_utf8_to_wide(path, &w) == ES_OK;
    free(path);
    if (!ok)
        return 0;

    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE)
        return 0;

    char buf[64];
    memset(buf, 'x', sizeof(buf));
    unsigned long written = 0;
    ok = size <= sizeof(buf) && WriteFile(h, buf, size, &written, NULL) && written == size;
    CloseHandle(h);
    return ok;
}

/* Sorted scan walked backwards gives children before parents. */
static void remove_tree(const char* root)
{
    es_file_list_t list;
    if (es_scan(root, &list) != ES_OK)
        return;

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

    wchar_t* w = NULL;
    if (es_utf8_to_wide(root, &w) == ES_OK)
        RemoveDirectoryW(w);
    free(w);
}

#define UNI_DIR  "\xC3\x9Cn\xC3\xAF" "c\xC3\xB8" "d\xC3\xA9"     /* "Ünïcødé" */
#define UNI_FILE "\xE6\x97\xA5\xE6\x9C\xAC.txt"                 /* "日本.txt" */

static void test_es_scan(void)
{
    const char* root = ES_TEST_DIR "/test_es_scan";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_dir(root, "empty"));
    CHECK(make_dir(root, "nested"));
    CHECK(make_dir(root, "nested/a"));
    CHECK(make_dir(root, "nested/a/b"));
    CHECK(make_dir(root, UNI_DIR));
    CHECK(make_file(root, "nested/a/b/c.txt", 3));
    CHECK(make_file(root, "zero.txt", 0));
    CHECK(make_file(root, "b.txt", 1));
    CHECK(make_file(root, "a.txt", 2));
    CHECK(make_file(root, UNI_DIR "/" UNI_FILE, 5));

    const es_file_entry_t expected[] = {
        { 2, 0, 0, "a.txt" },
        { 1, 0, 0, "b.txt" },
        { 0, 0, 1, "empty" },
        { 0, 0, 1, "nested" },
        { 0, 0, 1, "nested/a" },
        { 0, 0, 1, "nested/a/b" },
        { 3, 0, 0, "nested/a/b/c.txt" },
        { 0, 0, 0, "zero.txt" },
        { 0, 0, 1, UNI_DIR },
        { 5, 0, 0, UNI_DIR "/" UNI_FILE },
    };
    const size_t n = sizeof(expected) / sizeof(expected[0]);

    es_file_list_t list;
    CHECK(es_scan(root, &list) == ES_OK);
    CHECK(list.count == n);
    for (size_t i = 0; i < n && i < list.count; ++i)
    {
        CHECK_STR_EQ(list.items[i].rel_path, expected[i].rel_path);
        CHECK(list.items[i].size == expected[i].size);
        CHECK(list.items[i].is_dir == expected[i].is_dir);
        CHECK(list.items[i].mtime != 0);
        CHECK(strchr(list.items[i].rel_path, '\\') == NULL);
    }
    es_file_list_free(&list);

    char* empty = NULL;
    CHECK(es_path_join(root, "empty", &empty) == ES_OK);
    CHECK(es_scan(empty, &list) == ES_OK);
    CHECK(list.count == 0);
    es_file_list_free(&list);
    free(empty);

    char* file = NULL;
    CHECK(es_path_join(root, "a.txt", &file) == ES_OK);
    CHECK(es_scan(file, &list) == ES_ERR_INVALID);
    free(file);
    CHECK(es_scan(ES_TEST_DIR "/no_such_dir", &list) == ES_ERR_NOT_FOUND);
    CHECK(es_scan("", &list) == ES_ERR_INVALID);
    CHECK(es_scan(NULL, &list) == ES_ERR_INVALID);
    CHECK(es_scan(root, NULL) == ES_ERR_INVALID);

    remove_tree(root);
}

static void test_es_hash(void)
{
    static const struct {
        size_t len;
        const char* expected;
    } cases[] = {
        {
            0,
            "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262"
        },
        {
            1,
            "2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213"
        },
        {
            63,
            "e9bc37a594daad83be9470df7f7b3798297c3d834ce80ba85d6e207627b7db7b"
        },
        {
            64,
            "4eed7141ea4a5cd4b788606bd23f46e212af9cacebacdc7d1f4c6dc7f2511b98"
        },
        {
            65,
            "de1e5fa0be70df6d2be8fffd0e99ceaa8eb6e8c93a63f2d8d1c30ecb6b263dee"
        },
    };

    uint8_t buf[65];
    char out_hex[ES_HASH_HEX_LEN + 1];

    for (size_t i = 0; i < sizeof(buf); ++i)
        buf[i] = (uint8_t)(i % 251);

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        memset(out_hex, 0xAA, sizeof(out_hex));

        CHECK(es_hash(buf, cases[i].len, out_hex) == ES_OK);
        CHECK_STR_EQ(out_hex, cases[i].expected);
        CHECK(strlen(out_hex) == ES_HASH_HEX_LEN);
    }

    CHECK(es_hash(NULL, 1, out_hex) == ES_ERR_INVALID);
    CHECK(es_hash(buf, sizeof(buf), NULL) == ES_ERR_INVALID);

    CHECK(es_hash(NULL, 0, out_hex) == ES_OK);
    CHECK_STR_EQ(out_hex, cases[0].expected);
}

#define MAX_REC_CHUNKS 8

/* What the test callback saw; passed to es_chunk_file as `user`. */
typedef struct {
    size_t count;                                       /* callbacks received */
    size_t sizes[MAX_REC_CHUNKS];
    char   hashes[MAX_REC_CHUNKS][ES_HASH_HEX_LEN + 1];
    size_t stop_after;                                  /* 0 = never; else cancel on that call */
} chunk_rec;

static int on_chunk_cb(void* user, const void* data, size_t n)
{
    chunk_rec* rec = user;
    if (rec->count < MAX_REC_CHUNKS)
    {
        rec->sizes[rec->count] = n;
        es_hash(data, n, rec->hashes[rec->count]);
    }
    rec->count++;

    if (rec->stop_after && rec->count == rec->stop_after)
        return ES_ERR_CANCELLED;
    return ES_OK;
}

static int on_chunk_ignore_user(void* user, const void* data, size_t n)
{
    (void)user;
    (void)data;
    (void)n;
    return ES_OK;
}

/* Byte at file offset i is i % 251, so every 1 MiB chunk has different content
   and a chunk read from the wrong offset gets the wrong hash. */
static void fill_pattern(uint8_t* buf, size_t n, size_t offset)
{
    for (size_t i = 0; i < n; ++i)
        buf[i] = (uint8_t)((offset + i) % 251);
}

static int make_pattern_file(const char* path, size_t size)
{
    wchar_t* w = NULL;
    if (es_utf8_to_wide(path, &w) != ES_OK)
        return 0;

    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE)
        return 0;

    static uint8_t block[64 * 1024];
    size_t done = 0;
    int ok = 1;
    while (ok && done < size)
    {
        size_t want = size - done < sizeof(block) ? size - done : sizeof(block);
        unsigned long written = 0;
        fill_pattern(block, want, done);
        ok = WriteFile(h, block, (DWORD)want, &written, NULL) && written == want;
        done += want;
    }
    CloseHandle(h);
    return ok;
}

/* Writes a pattern file of `size` bytes, chunks it, and checks the number of
   chunks, each chunk's size, and each chunk's hash. */
static void check_chunks(const char* root, const char* name, size_t size)
{
    char* path = NULL;
    CHECK(es_path_join(root, name, &path) == ES_OK);
    CHECK(make_pattern_file(path, size));

    chunk_rec rec;
    memset(&rec, 0, sizeof(rec));
    CHECK(es_chunk_file(path, on_chunk_cb, &rec) == ES_OK);

    size_t expected = (size + ES_CHUNK_SIZE - 1) / ES_CHUNK_SIZE;
    CHECK(rec.count == expected);
    if (rec.count != expected)
        fprintf(stderr, "  %s (%zu bytes): got %zu chunks, expected %zu\n",
            name, size, rec.count, expected);

    uint8_t* want = malloc(ES_CHUNK_SIZE);
    CHECK(want != NULL);
    for (size_t i = 0; want && i < expected && i < MAX_REC_CHUNKS; ++i)
    {
        size_t off = i * ES_CHUNK_SIZE;
        size_t len = size - off < ES_CHUNK_SIZE ? size - off : ES_CHUNK_SIZE;
        char hex[ES_HASH_HEX_LEN + 1];

        CHECK(rec.sizes[i] == len);
        fill_pattern(want, len, off);
        CHECK(es_hash(want, len, hex) == ES_OK);
        CHECK_STR_EQ(rec.hashes[i], hex);
    }
    free(want);
    free(path);
}

static void test_es_chunk_file(void)
{
    const char* root = ES_TEST_DIR "/test_es_chunk_file";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));

    /* chunk counts and boundaries */
    check_chunks(root, "empty.bin", 0);
    check_chunks(root, "small.bin", 1000);
    check_chunks(root, "under.bin", ES_CHUNK_SIZE - 1);
    check_chunks(root, "exact.bin", ES_CHUNK_SIZE);
    check_chunks(root, "over.bin",  ES_CHUNK_SIZE + 1);
    check_chunks(root, "3_5.bin",   3 * ES_CHUNK_SIZE + ES_CHUNK_SIZE / 2);
    check_chunks(root, UNI_FILE,    10);

    char* path = NULL;
    CHECK(es_path_join(root, "3_5.bin", &path) == ES_OK);

    /* callback error stops reading and is returned as-is */
    chunk_rec rec;
    memset(&rec, 0, sizeof(rec));
    rec.stop_after = 1;
    CHECK(es_chunk_file(path, on_chunk_cb, &rec) == ES_ERR_CANCELLED);
    CHECK(rec.count == 1);

    /* user is the caller's business; NULL is allowed */
    CHECK(es_chunk_file(path, on_chunk_ignore_user, NULL) == ES_OK);

    /* errors: callback must never be called */
    char* missing = NULL;
    CHECK(es_path_join(root, "missing.bin", &missing) == ES_OK);
    memset(&rec, 0, sizeof(rec));
    CHECK(es_chunk_file(missing, on_chunk_cb, &rec) == ES_ERR_NOT_FOUND);
    CHECK(es_chunk_file(root, on_chunk_cb, &rec) != ES_OK);    /* a directory */
    CHECK(es_chunk_file(NULL, on_chunk_cb, &rec) == ES_ERR_INVALID);
    CHECK(es_chunk_file(path, NULL, &rec) == ES_ERR_INVALID);
    CHECK(rec.count == 0);

    free(missing);
    free(path);
    remove_tree(root);
}

#define REPO_META "easync-repo 1\n"

/* 1 if the file at root/rel holds exactly n bytes equal to data. */
static int file_equals(const char* root, const char* rel, const void* data, size_t n)
{
    char* path = NULL;
    if (es_path_join(root, rel, &path) != ES_OK)
        return 0;

    FILE* f = NULL;
    fopen_s(&f, path, "rb");
    free(path);
    if (!f)
        return 0;

    char buf[256];
    size_t got = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    return got == n && memcmp(buf, data, n) == 0;
}

/* Number of entries below root/rel, or (size_t)-1 if it can't be scanned. */
static size_t count_entries(const char* root, const char* rel)
{
    char* path = NULL;
    es_file_list_t list;
    size_t count = (size_t)-1;

    if (es_path_join(root, rel, &path) == ES_OK && es_scan(path, &list) == ES_OK)
    {
        count = list.count;
        es_file_list_free(&list);
    }
    free(path);
    return count;
}

static int remove_dir(const char* root, const char* rel)
{
    char* path = NULL;
    wchar_t* w = NULL;
    int ok = es_path_join(root, rel, &path) == ES_OK
          && es_utf8_to_wide(path, &w) == ES_OK
          && RemoveDirectoryW(w);
    free(w);
    free(path);
    return ok;
}

static void test_es_local_init(void)
{
    const char* root = ES_TEST_DIR "/test_es_local_init";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));

    /* fresh repo: folders, meta file with exact bytes, nothing left in tmp */
    CHECK(es_local_init(root) == ES_OK);
    CHECK(count_entries(root, "objects") == 0);
    CHECK(count_entries(root, "snapshots") == 0);
    CHECK(count_entries(root, "tmp") == 0);
    CHECK(file_equals(root, "repository.meta", REPO_META, sizeof(REPO_META) - 1));

    /* second init refuses and leaves the repo untouched */
    CHECK(es_local_init(root) != ES_OK);
    CHECK(file_equals(root, "repository.meta", REPO_META, sizeof(REPO_META) - 1));
    CHECK(count_entries(root, "tmp") == 0);

    /* parent folder doesn't exist: CreateDirectoryW creates one level only */
    CHECK(es_local_init(ES_TEST_DIR "/no_such_parent/repo") == ES_ERR_NOT_FOUND);

    CHECK(es_local_init(NULL) == ES_ERR_INVALID);

    remove_tree(root);
}

static void test_es_local_open(void)
{
    const char* root = ES_TEST_DIR "/test_es_local_open";
    es_storage_t s;

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));

    /* good repo: every function pointer filled, close succeeds */
    CHECK(es_local_init(ES_TEST_DIR "/test_es_local_open/good") == ES_OK);
    int rc = es_local_open(ES_TEST_DIR "/test_es_local_open/good", &s);
    CHECK(rc == ES_OK);
    if (rc == ES_OK)    /* on failure s may not be usable; don't crash the runner */
    {
        CHECK(s.ctx != NULL);
        CHECK(s.has_object != NULL);
        CHECK(s.put_object != NULL);
        CHECK(s.get_object != NULL);
        CHECK(s.put_snapshot != NULL);
        CHECK(s.get_snapshot != NULL);
        CHECK(s.list_snapshots != NULL);
        CHECK(s.close != NULL);
        CHECK(s.close(s.ctx) == ES_OK);
    }

    /* not a repo: no meta file -> NOT_FOUND and out is left all NULL */
    CHECK(make_dir(root, "empty"));
    memset(&s, 0xAB, sizeof(s));
    CHECK(es_local_open(ES_TEST_DIR "/test_es_local_open/empty", &s) == ES_ERR_NOT_FOUND);
    CHECK(s.ctx == NULL && s.close == NULL && s.has_object == NULL);
    CHECK(es_local_open(ES_TEST_DIR "/test_es_local_open/missing", &s) == ES_ERR_NOT_FOUND);

    /* meta with wrong length, and with right length but wrong bytes */
    CHECK(es_local_init(ES_TEST_DIR "/test_es_local_open/short") == ES_OK);
    CHECK(make_file(root, "short/repository.meta", 5));
    CHECK(es_local_open(ES_TEST_DIR "/test_es_local_open/short", &s) == ES_ERR_CORRUPT);

    CHECK(es_local_init(ES_TEST_DIR "/test_es_local_open/samelen") == ES_OK);
    CHECK(make_file(root, "samelen/repository.meta", sizeof(REPO_META) - 1));
    CHECK(es_local_open(ES_TEST_DIR "/test_es_local_open/samelen", &s) == ES_ERR_CORRUPT);

    /* a required folder is missing, or is a file instead of a folder */
    CHECK(es_local_init(ES_TEST_DIR "/test_es_local_open/nosnap") == ES_OK);
    CHECK(remove_dir(root, "nosnap/snapshots"));
    CHECK(es_local_open(ES_TEST_DIR "/test_es_local_open/nosnap", &s) == ES_ERR_CORRUPT);
    CHECK(make_file(root, "nosnap/snapshots", 1));
    CHECK(es_local_open(ES_TEST_DIR "/test_es_local_open/nosnap", &s) == ES_ERR_CORRUPT);

    CHECK(es_local_open(NULL, &s) == ES_ERR_INVALID);
    CHECK(es_local_open(ES_TEST_DIR "/test_es_local_open/good", NULL) == ES_ERR_INVALID);

    remove_tree(root);
}

static void test_es_local_has_object(void)
{
    const char* root = ES_TEST_DIR "/test_es_local_has_object";
    es_storage_t s;
    int exists = -1;

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(es_local_init(root) == ES_OK);
    int rc = es_local_open(root, &s);
    CHECK(rc == ES_OK);
    if (rc != ES_OK)
    {
        remove_tree(root);
        return;
    }

    char id[ES_HASH_HEX_LEN + 1];
    CHECK(es_hash("hello", 5, id) == ES_OK);

    /* not stored yet: a successful "no", not an error */
    CHECK(s.has_object(s.ctx, id, &exists) == ES_OK);
    CHECK(exists == 0);

    /* put a file exactly where the layout says objects/<id[0..1]>/<id> goes */
    char sub[3] = { id[0], id[1], '\0' };
    char* objects = NULL;
    CHECK(es_path_join(root, "objects", &objects) == ES_OK);
    CHECK(make_dir(objects, sub));
    char* rel = NULL;
    CHECK(es_path_join(sub, id, &rel) == ES_OK);
    CHECK(make_file(objects, rel, 5));

    exists = -1;
    CHECK(s.has_object(s.ctx, id, &exists) == ES_OK);
    CHECK(exists == 1);

    /* a folder where an object should be means the repo is damaged */
    char id2[ES_HASH_HEX_LEN + 1];
    CHECK(es_hash("world", 5, id2) == ES_OK);
    char sub2[3] = { id2[0], id2[1], '\0' };
    char* rel2 = NULL;
    CHECK(make_dir(objects, sub2));
    CHECK(es_path_join(sub2, id2, &rel2) == ES_OK);
    CHECK(make_dir(objects, rel2));
    CHECK(s.has_object(s.ctx, id2, &exists) == ES_ERR_CORRUPT);

    /* ids that must never become paths */
    char upper[ES_HASH_HEX_LEN + 1];
    char short_id[ES_HASH_HEX_LEN];
    memset(upper, 'A', ES_HASH_HEX_LEN);
    upper[ES_HASH_HEX_LEN] = '\0';
    memset(short_id, 'a', ES_HASH_HEX_LEN - 1);
    short_id[ES_HASH_HEX_LEN - 1] = '\0';

    CHECK(s.has_object(s.ctx, "../x", &exists) == ES_ERR_INVALID);
    CHECK(s.has_object(s.ctx, "", &exists) == ES_ERR_INVALID);
    CHECK(s.has_object(s.ctx, NULL, &exists) == ES_ERR_INVALID);
    CHECK(s.has_object(s.ctx, upper, &exists) == ES_ERR_INVALID);
    CHECK(s.has_object(s.ctx, short_id, &exists) == ES_ERR_INVALID);
    CHECK(s.has_object(s.ctx, id, NULL) == ES_ERR_INVALID);
    CHECK(s.has_object(NULL, id, &exists) == ES_ERR_INVALID);

    free(rel2);
    free(rel);
    free(objects);
    CHECK(s.close(s.ctx) == ES_OK);
    remove_tree(root);
}

static void test_es_local_put_object(void)
{
    const char* root = ES_TEST_DIR "/test_es_local_put_object";
    es_storage_t s;
    int exists = -1;

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(es_local_init(root) == ES_OK);
    int rc = es_local_open(root, &s);
    CHECK(rc == ES_OK);
    if (rc != ES_OK)
    {
        remove_tree(root);
        return;
    }

    char id[ES_HASH_HEX_LEN + 1];
    CHECK(es_hash("hello", 5, id) == ES_OK);

    /* not stored yet: a successful "no", not an error */
    CHECK(s.has_object(s.ctx, id, &exists) == ES_OK);
    CHECK(exists == 0);

    CHECK(s.put_object(s.ctx, id, "hello", 5) == ES_OK);
    
    CHECK(s.has_object(s.ctx, id, &exists) == ES_OK);
    CHECK(exists == 1);

    /* check data correctness */
    void* data = NULL;
    size_t size = 0;
    CHECK(s.get_object(s.ctx, id, &data, &size) == ES_OK);
    CHECK(size == 5);
    CHECK(data && memcmp(data, "hello", 5) == 0);
    free(data);
    data = NULL;
    size = 0;

    CHECK(es_hash(NULL, 0, id) == ES_OK);
    CHECK(s.put_object(s.ctx, id, NULL, 1) == ES_ERR_INVALID);
    CHECK(s.put_object(s.ctx, id, NULL, 0) == ES_OK);

    CHECK(s.get_object(s.ctx, id, &data, &size) == ES_OK);
    CHECK(size == 0);
    free(data);

    CHECK(s.put_object(NULL, id, "hello", 5) == ES_ERR_INVALID);
    CHECK(s.put_object(s.ctx, NULL, "hello", 5) == ES_ERR_INVALID);
    CHECK(s.put_object(s.ctx, id, NULL, 5) == ES_ERR_INVALID);

    CHECK(s.close(s.ctx) == ES_OK);
    remove_tree(root);
}

/* Fresh repo at root, opened into s. 0 if anything failed (already CHECKed). */
static int open_fresh_repo(const char* root, es_storage_t* s)
{
    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(es_local_init(root) == ES_OK);
    int rc = es_local_open(root, s);
    CHECK(rc == ES_OK);
    if (rc != ES_OK)
    {
        remove_tree(root);
        return 0;
    }
    return 1;
}

/* A valid object id: two given chars, then 62 x fill. */
static void make_id(char out[ES_HASH_HEX_LEN + 1], const char* prefix, char fill)
{
    memset(out, fill, ES_HASH_HEX_LEN);
    out[0] = prefix[0];
    out[1] = prefix[1];
    out[ES_HASH_HEX_LEN] = '\0';
}

static void test_es_local_get_object(void)
{
    const char* root = ES_TEST_DIR "/test_es_local_get_object";
    es_storage_t s;
    if (!open_fresh_repo(root, &s))
        return;

    char id[ES_HASH_HEX_LEN + 1];
    CHECK(es_hash("hello", 5, id) == ES_OK);

    /* missing: NOT_FOUND, and the outputs are reset, not left as junk */
    void* data = (void*)1;
    size_t size = 123;
    CHECK(s.get_object(s.ctx, id, &data, &size) == ES_ERR_NOT_FOUND);
    CHECK(data == NULL);
    CHECK(size == 0);

    /* second put of the same id is a no-op: first contents stay, no tmp leftovers */
    CHECK(s.put_object(s.ctx, id, "hello", 5) == ES_OK);
    CHECK(s.put_object(s.ctx, id, "world", 5) == ES_OK);
    CHECK(count_entries(root, "tmp") == 0);
    CHECK(s.get_object(s.ctx, id, &data, &size) == ES_OK);
    CHECK(size == 5);
    CHECK(data && memcmp(data, "hello", 5) == 0);
    free(data);

    /* two ids with the same prefix share one objects/<xx>/ folder */
    const char* root2 = ES_TEST_DIR "/test_es_local_get_object_prefix";
    es_storage_t s2;
    char id_a[ES_HASH_HEX_LEN + 1];
    char id_b[ES_HASH_HEX_LEN + 1];
    make_id(id_a, "ab", '0');
    make_id(id_b, "ab", '1');
    if (open_fresh_repo(root2, &s2))
    {
        CHECK(s2.put_object(s2.ctx, id_a, "a", 1) == ES_OK);
        CHECK(s2.put_object(s2.ctx, id_b, "b", 1) == ES_OK);
        CHECK(count_entries(root2, "objects") == 3);    /* ab/, ab/<id_a>, ab/<id_b> */
        CHECK(count_entries(root2, "objects/ab") == 2);
        CHECK(s2.close(s2.ctx) == ES_OK);
        remove_tree(root2);
    }

    /* bad arguments */
    CHECK(s.get_object(NULL, id, &data, &size) == ES_ERR_INVALID);
    CHECK(s.get_object(s.ctx, NULL, &data, &size) == ES_ERR_INVALID);
    CHECK(s.get_object(s.ctx, "../x", &data, &size) == ES_ERR_INVALID);
    CHECK(s.get_object(s.ctx, id, NULL, &size) == ES_ERR_INVALID);
    CHECK(s.get_object(s.ctx, id, &data, NULL) == ES_ERR_INVALID);
    CHECK(s.put_object(s.ctx, "../x", "hello", 5) == ES_ERR_INVALID);

    CHECK(s.close(s.ctx) == ES_OK);
    remove_tree(root);
}

static void test_es_local_snapshots(void)
{
    const char* root = ES_TEST_DIR "/test_es_local_snapshots";
    es_storage_t s;
    if (!open_fresh_repo(root, &s))
        return;

    es_str_list_t list;
    void* data = NULL;
    size_t size = 0;

    /* empty repo lists nothing */
    CHECK(s.list_snapshots(s.ctx, &list) == ES_OK);
    CHECK(list.count == 0);
    es_str_list_free(&list);

    /* put -> get round trip, file lands at snapshots/<id> */
    CHECK(s.put_snapshot(s.ctx, "b", "snap-b", 6) == ES_OK);
    CHECK(file_equals(root, "snapshots/b", "snap-b", 6));
    CHECK(s.get_snapshot(s.ctx, "b", &data, &size) == ES_OK);
    CHECK(size == 6);
    CHECK(data && memcmp(data, "snap-b", 6) == 0);
    free(data);

    /* same id again is refused and the first contents survive */
    CHECK(s.put_snapshot(s.ctx, "b", "other!", 6) == ES_ERR_INVALID);
    CHECK(file_equals(root, "snapshots/b", "snap-b", 6));
    CHECK(count_entries(root, "tmp") == 0);

    /* empty snapshot is allowed */
    CHECK(s.put_snapshot(s.ctx, "empty", NULL, 0) == ES_OK);
    CHECK(s.get_snapshot(s.ctx, "empty", &data, &size) == ES_OK);
    CHECK(size == 0);
    free(data);

    /* missing: NOT_FOUND with reset outputs */
    data = (void*)1;
    size = 123;
    CHECK(s.get_snapshot(s.ctx, "nope", &data, &size) == ES_ERR_NOT_FOUND);
    CHECK(data == NULL);
    CHECK(size == 0);

    /* list: sorted, files only, junk names skipped */
    CHECK(s.put_snapshot(s.ctx, "c", "c", 1) == ES_OK);
    CHECK(s.put_snapshot(s.ctx, "a", "a", 1) == ES_OK);
    CHECK(make_file(root, "snapshots/junk.txt", 3));
    CHECK(make_dir(root, "snapshots/sub"));
    CHECK(make_file(root, "snapshots/sub/x", 1));
    CHECK(s.list_snapshots(s.ctx, &list) == ES_OK);
    CHECK(list.count == 4);
    if (list.count == 4)
    {
        CHECK_STR_EQ(list.items[0], "a");
        CHECK_STR_EQ(list.items[1], "b");
        CHECK_STR_EQ(list.items[2], "c");
        CHECK_STR_EQ(list.items[3], "empty");
    }
    es_str_list_free(&list);

    /* bad ids and arguments */
    char long_id[34];
    memset(long_id, 'a', 33);
    long_id[33] = '\0';
    CHECK(s.put_snapshot(s.ctx, "../x", "x", 1) == ES_ERR_INVALID);
    CHECK(s.put_snapshot(s.ctx, "", "x", 1) == ES_ERR_INVALID);
    CHECK(s.put_snapshot(s.ctx, long_id, "x", 1) == ES_ERR_INVALID);
    CHECK(s.put_snapshot(s.ctx, "a2", NULL, 1) == ES_ERR_INVALID);
    CHECK(s.put_snapshot(NULL, "a2", "x", 1) == ES_ERR_INVALID);
    CHECK(s.get_snapshot(s.ctx, "../x", &data, &size) == ES_ERR_INVALID);
    CHECK(s.get_snapshot(s.ctx, NULL, &data, &size) == ES_ERR_INVALID);
    CHECK(s.list_snapshots(NULL, &list) == ES_ERR_INVALID);
    CHECK(s.list_snapshots(s.ctx, NULL) == ES_ERR_INVALID);

    CHECK(s.close(s.ctx) == ES_OK);
    remove_tree(root);
}

#define MAN_SOURCE  "C:/Users/me/Photos"
#define MAN_CREATED "20261121T200945Z"

static void test_es_manifest_create(void)
{
    es_manifest_t* man = NULL;

    int rc = es_manifest_create(MAN_SOURCE, MAN_CREATED, &man);
    CHECK(rc == ES_OK);
    if (rc != ES_OK)
        return;

    CHECK_STR_EQ(man->source, MAN_SOURCE);
    CHECK_STR_EQ(man->created, MAN_CREATED);
    CHECK(man->count == 0);
    CHECK(man->capacity == 0);
    CHECK(man->items == NULL);

    es_manifest_free(man);
    es_manifest_free(NULL);

    /* Windows separators are stored as '/' */
    man = NULL;
    CHECK(es_manifest_create("C:\\Users\\me\\Photos", MAN_CREATED, &man) == ES_OK);
    if (man)
        CHECK_STR_EQ(man->source, MAN_SOURCE);
    es_manifest_free(man);

    /* invalid input: error, *out stays NULL */
    man = NULL;
    CHECK(es_manifest_create(MAN_SOURCE, "2026", &man) == ES_ERR_INVALID);
    CHECK(man == NULL);
    CHECK(es_manifest_create(MAN_SOURCE, MAN_CREATED "0", &man) == ES_ERR_INVALID);
    CHECK(man == NULL);
    CHECK(es_manifest_create(NULL, MAN_CREATED, &man) == ES_ERR_INVALID);
    CHECK(es_manifest_create(MAN_SOURCE, NULL, &man) == ES_ERR_INVALID);
    CHECK(es_manifest_create(MAN_SOURCE, MAN_CREATED, NULL) == ES_ERR_INVALID);
}

static void test_es_manifest_add_entry(void)
{
    es_manifest_t* man = NULL;
    if (es_manifest_create(MAN_SOURCE, MAN_CREATED, &man) != ES_OK)
    {
        CHECK(0);
        return;
    }

    /* manifest must keep its own copy of rel_path */
    char path[64] = "Trips";
    es_file_entry_t d = {0, 111, 1, path};
    CHECK(es_manifest_add_entry(man, &d) == ES_OK);
    snprintf(path, sizeof(path), "XXXXX");
    CHECK_STR_EQ(man->items[0].info.rel_path, "Trips");

    es_file_entry_t f = {2097152, 222, 0, "Trips/a b.jpg"};
    CHECK(es_manifest_add_entry(man, &f) == ES_OK);

    CHECK(man->count == 2);
    CHECK(man->items[0].info.is_dir == 1);
    CHECK(man->items[0].info.mtime == 111);
    CHECK(man->items[1].info.is_dir == 0);
    CHECK(man->items[1].info.size == 2097152);
    CHECK(man->items[1].info.mtime == 222);
    CHECK_STR_EQ(man->items[1].info.rel_path, "Trips/a b.jpg");
    CHECK(man->items[1].chunk_count == 0);
    CHECK(man->items[1].ids == NULL);

    /* invalid paths */
    es_file_entry_t bad = {0, 0, 0, "a\nb"};
    CHECK(es_manifest_add_entry(man, &bad) == ES_ERR_INVALID);
    bad.rel_path = "a\rb";
    CHECK(es_manifest_add_entry(man, &bad) == ES_ERR_INVALID);
    bad.rel_path = "";
    CHECK(es_manifest_add_entry(man, &bad) == ES_ERR_INVALID);
    bad.rel_path = NULL;
    CHECK(es_manifest_add_entry(man, &bad) == ES_ERR_INVALID);
    CHECK(es_manifest_add_entry(man, NULL) == ES_ERR_INVALID);
    CHECK(es_manifest_add_entry(NULL, &f) == ES_ERR_INVALID);
    CHECK(man->count == 2);

    /* growth */
    for (int i = 0; i < 10000; ++i)
    {
        char p[32];
        snprintf(p, sizeof(p), "file_%d", i);
        es_file_entry_t e = {(uint64_t)i, 0, 0, p};
        CHECK(es_manifest_add_entry(man, &e) == ES_OK);
    }
    CHECK(man->count == 10002);
    CHECK_STR_EQ(man->items[10001].info.rel_path, "file_9999");
    CHECK(man->items[10001].info.size == 9999);

    es_manifest_free(man);
}

static void test_es_manifest_add_chunk(void)
{
    es_manifest_t* man = NULL;
    if (es_manifest_create(MAN_SOURCE, MAN_CREATED, &man) != ES_OK)
    {
        CHECK(0);
        return;
    }

    char id_a[ES_HASH_HEX_LEN + 1], id_b[ES_HASH_HEX_LEN + 1];
    make_id(id_a, "9f", '1');
    make_id(id_b, "41", '2');

    /* no entry yet */
    CHECK(es_manifest_add_chunk(man, id_a) == ES_ERR_INVALID);

    /* dirs have no chunks */
    es_file_entry_t d = {0, 0, 1, "Trips"};
    CHECK(es_manifest_add_entry(man, &d) == ES_OK);
    CHECK(es_manifest_add_chunk(man, id_a) == ES_ERR_INVALID);
    CHECK(man->items[0].chunk_count == 0);

    /* chunks go to the last entry, in order */
    es_file_entry_t f = {3 * ES_CHUNK_SIZE, 0, 0, "Trips/a.jpg"};
    CHECK(es_manifest_add_entry(man, &f) == ES_OK);
    CHECK(es_manifest_add_chunk(man, id_a) == ES_OK);
    CHECK(es_manifest_add_chunk(man, id_b) == ES_OK);
    CHECK(es_manifest_add_chunk(man, id_a) == ES_OK);
    CHECK(man->items[1].chunk_count == 3);
    CHECK_STR_EQ(man->items[1].ids[0], id_a);
    CHECK_STR_EQ(man->items[1].ids[1], id_b);
    CHECK_STR_EQ(man->items[1].ids[2], id_a);

    /* invalid ids */
    char bad[ES_HASH_HEX_LEN + 1];
    make_id(bad, "AB", 'c');    /* uppercase */
    CHECK(es_manifest_add_chunk(man, bad) == ES_ERR_INVALID);
    make_id(bad, "zz", 'c');    /* not hex */
    CHECK(es_manifest_add_chunk(man, bad) == ES_ERR_INVALID);
    CHECK(es_manifest_add_chunk(man, "abc") == ES_ERR_INVALID);
    CHECK(es_manifest_add_chunk(man, NULL) == ES_ERR_INVALID);
    CHECK(es_manifest_add_chunk(NULL, id_a) == ES_ERR_INVALID);
    CHECK(man->items[1].chunk_count == 3);

    /* growth */
    es_file_entry_t big = {100 * ES_CHUNK_SIZE, 0, 0, "big.bin"};
    CHECK(es_manifest_add_entry(man, &big) == ES_OK);
    for (int i = 0; i < 100; ++i)
        CHECK(es_manifest_add_chunk(man, i % 2 ? id_a : id_b) == ES_OK);
    CHECK(man->items[2].chunk_count == 100);
    CHECK_STR_EQ(man->items[2].ids[0], id_b);
    CHECK_STR_EQ(man->items[2].ids[99], id_a);

    es_manifest_free(man);
}

static void test_es_manifest_serialize(void)
{
    const char* expected = 
        "easync-manifest 1\n"
        "source C:/Users/me/Photos\n"
        "created 20261126T205617Z\n"
        "dir 5435345 342345 Holiday\n"
        "file 1500000 534532 2 me.jpg\n"
        "chunk af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262\n"
        "chunk 2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213\n"
        "end 2\n";
    
    es_manifest_t* man = NULL;
    es_file_entry_t dir = {5435345, 342345, 1, "Holiday"};
    es_file_entry_t file = {1500000, 534532, 0, "me.jpg"};

    CHECK(es_manifest_create("C:/Users/me/Photos", "20261126T205617Z", &man) == ES_OK);
    if (!man)
        return;

    CHECK(es_manifest_add_entry(man, &dir) == ES_OK);
    CHECK(es_manifest_add_entry(man, &file) == ES_OK);
    CHECK(es_manifest_add_chunk(man, "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262") == ES_OK);
    CHECK(es_manifest_add_chunk(man, "2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213") == ES_OK);

    void* data = NULL;
    size_t size = 0;
    CHECK(es_manifest_serialize(man, &data, &size) == ES_OK);
    CHECK(size == strlen(expected));
    CHECK(memcmp(data, expected, size) == 0);

    CHECK(es_manifest_serialize(NULL, &data, &size) == ES_ERR_INVALID);
    CHECK(es_manifest_serialize(man, NULL, &size) == ES_ERR_INVALID);
    CHECK(es_manifest_serialize(man, &data, NULL) == ES_ERR_INVALID);

    free(data);
    es_manifest_free(man);
}

static void test_manifest_parse(void)
{
    const char* serialized = 
        "easync-manifest 1\n"
        "source C:/Users/me/Photos\n"
        "created 20261126T205617Z\n"
        "dir 5435345 342345 Holiday\n"
        "file 1500000 534532 2 me.jpg\n"
        "chunk af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262\n"
        "chunk 2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213\n"
        "end 2\n";

    es_manifest_t* man = NULL;
    int rc = es_manifest_parse(serialized, strlen(serialized), &man);
    CHECK(rc == ES_OK);
    if (rc != ES_OK)
        return;
    
    CHECK(man->count == 2);
    CHECK_STR_EQ(man->created, "20261126T205617Z");
    CHECK_STR_EQ(man->source, "C:/Users/me/Photos");
    CHECK(man->items[0].info.is_dir == 1);
    CHECK(man->items[0].info.size == 5435345);
    CHECK(man->items[0].info.mtime == 342345);
    CHECK_STR_EQ(man->items[0].info.rel_path, "Holiday");
    CHECK(man->items[1].info.is_dir == 0);
    CHECK(man->items[1].info.size == 1500000);
    CHECK(man->items[1].info.mtime == 534532);
    CHECK_STR_EQ(man->items[1].info.rel_path, "me.jpg");
    CHECK(man->items[1].chunk_count == 2);
    CHECK_STR_EQ(man->items[1].ids[0], 
        "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262");
    CHECK_STR_EQ(man->items[1].ids[1], 
        "2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213");

    es_manifest_free(man);
    man = NULL;

    CHECK(es_manifest_parse(NULL, 1, &man) == ES_ERR_INVALID);
    CHECK(es_manifest_parse(serialized, 0, &man) == ES_ERR_CORRUPT);
    CHECK(es_manifest_parse(serialized, strlen(serialized), NULL) == ES_ERR_INVALID);
}

static void test_es_manifest_roundtrip(void)
{
    const char* expected =
        "easync-manifest 1\n"
        "source C:/Users/me/Photos\n"
        "created 20261126T205617Z\n"
        "dir 0 0 Holiday\n"
        "file 1500000 534532 2 Holiday/me and you.jpg\n"
        "chunk af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262\n"
        "chunk 2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213\n"
        "file 0 534533 0 empty.txt\n"
        "end 3\n";

    es_manifest_t* man = NULL;
    es_manifest_t* out = NULL;
    void* data = NULL;
    void* new_data = NULL;
    size_t size = 0, new_size = 0;
    es_file_entry_t dir = {0, 0, 1, "Holiday"};
    es_file_entry_t file = {1500000, 534532, 0, "Holiday/me and you.jpg"};
    es_file_entry_t empty = {0, 534533, 0, "empty.txt"};

    CHECK(es_manifest_create("C:/Users/me/Photos", "20261126T205617Z", &man) == ES_OK);
    if (!man)
        return;

    CHECK(es_manifest_add_entry(man, &dir) == ES_OK);
    CHECK(es_manifest_add_entry(man, &file) == ES_OK);
    CHECK(es_manifest_add_chunk(man, "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262") == ES_OK);
    CHECK(es_manifest_add_chunk(man, "2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213") == ES_OK);
    CHECK(es_manifest_add_entry(man, &empty) == ES_OK);

    CHECK(es_manifest_serialize(man, &data, &size) == ES_OK);
    CHECK(size == strlen(expected));
    CHECK(data && memcmp(data, expected, size) == 0);

    /* serialize -> parse -> serialize gives identical bytes */
    CHECK(es_manifest_parse(data, size, &out) == ES_OK);
    if (out)
    {
        CHECK(es_manifest_serialize(out, &new_data, &new_size) == ES_OK);
        CHECK(new_size == size);
        CHECK(new_data && memcmp(new_data, data, new_size) == 0);
    }

    free(new_data);
    free(data);
    es_manifest_free(out);
    es_manifest_free(man);
}

static void test_es_manifest_parse_corrupt(void)
{
    const char* valid =
        "easync-manifest 1\n"
        "source C:/src\n"
        "created 20261126T205617Z\n"
        "dir 0 0 d\n"
        "file 1500000 1 2 d/a.jpg\n"
        "chunk af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262\n"
        "chunk 2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213\n"
        "end 2\n";

#define MAN_HEAD "easync-manifest 1\nsource C:/src\ncreated 20261126T205617Z\n"
#define MAN_ID   "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262"

    const char* bad[] = {
        "easync-manifest 2\nsource C:/src\ncreated 20261126T205617Z\nend 0\n",   /* version */
        "easync-manifest 1\r\nsource C:/src\r\ncreated 20261126T205617Z\r\nend 0\r\n", /* CRLF */
        "easync-manifest 1\ncreated 20261126T205617Z\nsource C:/src\nend 0\n",   /* header order */
        MAN_HEAD "dir 5x0 0 d\nend 1\n",                        /* garbage in number */
        MAN_HEAD "dir 0  0 d\nend 1\n",                         /* double space */
        MAN_HEAD "dir -1 0 d\nend 1\n",                         /* negative */
        MAN_HEAD "dir 007 0 d\nend 1\n",                        /* leading zero */
        MAN_HEAD "dir 18446744073709551616 0 d\nend 1\n",       /* overflow */
        MAN_HEAD "dir 0 0 \nend 1\n",                           /* empty path */
        MAN_HEAD "file 1500000 1 1 a\nchunk " MAN_ID "\nend 1\n",               /* count != size */
        MAN_HEAD "file 1500000 1 2 a\nchunk " MAN_ID "\nend 1\n",               /* missing chunk */
        MAN_HEAD "file 1 1 1 a\nchunk " MAN_ID "\nchunk " MAN_ID "\nend 1\n",   /* extra chunk */
        MAN_HEAD "dir 0 0 d\nchunk " MAN_ID "\nend 1\n",        /* chunk after dir */
        MAN_HEAD "file 1 1 1 a\nchunk AF1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262\nend 1\n", /* uppercase id */
        MAN_HEAD "foo 1\nend 0\n",                              /* unknown keyword */
        MAN_HEAD "\nend 0\n",                                   /* empty line */
        MAN_HEAD "end 1\n",                                     /* wrong count */
        MAN_HEAD "end 0x\n",                                    /* trailing garbage */
        MAN_HEAD "end 0\ndir 0 0 d\n",                          /* line after end */
        MAN_HEAD "dir 0 0 d\n",                                 /* no end */
        MAN_HEAD "end 0",                                       /* no final newline */
    };

#undef MAN_HEAD
#undef MAN_ID

    es_manifest_t* man = NULL;

    /* sanity: the valid one parses */
    CHECK(es_manifest_parse(valid, strlen(valid), &man) == ES_OK);
    es_manifest_free(man);

    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        man = NULL;
        int rc = es_manifest_parse(bad[i], strlen(bad[i]), &man);
        if (rc != ES_ERR_CORRUPT)
            fprintf(stderr, "  bad[%zu] gave %d\n", i, rc);
        CHECK(rc == ES_ERR_CORRUPT);
        CHECK(man == NULL);
        es_manifest_free(man);
    }

    /* NUL byte inside the data */
    char with_nul[64];
    memcpy(with_nul, valid, sizeof(with_nul));
    with_nul[30] = '\0';
    CHECK(es_manifest_parse(with_nul, sizeof(with_nul), &man) == ES_ERR_CORRUPT);

    /* every truncation of a valid manifest must fail */
    size_t len = strlen(valid);
    for (size_t n = 0; n < len; ++n)
    {
        man = NULL;
        int rc = es_manifest_parse(valid, n, &man);
        CHECK(rc != ES_OK);
        CHECK(man == NULL);
        es_manifest_free(man);
    }
}

/* Damage one byte at a time. Any result is fine (a flipped letter in a path
   is still valid), but parse must never crash, leak, or hand back a manifest
   on error. Run under ASan to catch out-of-bounds reads. */
static void test_es_manifest_parse_flip(void)
{
    const char* valid =
        "easync-manifest 1\n"
        "source C:/src\n"
        "created 20261126T205617Z\n"
        "dir 0 0 d\n"
        "file 1500000 1 2 d/a b.jpg\n"
        "chunk af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262\n"
        "chunk 2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213\n"
        "file 0 2 0 empty.txt\n"
        "end 3\n";

    const unsigned char masks[] = { 0x01, 0x20, 0x80 };
    size_t len = strlen(valid);
    char buf[512];

    CHECK(len <= sizeof(buf));
    if (len > sizeof(buf))
        return;

    size_t ok = 0, corrupt = 0;
    for (size_t m = 0; m < sizeof(masks); ++m)
    {
        for (size_t i = 0; i < len; ++i)
        {
            memcpy(buf, valid, len);
            buf[i] ^= masks[m];

            es_manifest_t* man = NULL;
            int rc = es_manifest_parse(buf, len, &man);
            if (rc == ES_OK)
            {
                CHECK(man != NULL);
                ok++;
            }
            else
            {
                CHECK(rc == ES_ERR_CORRUPT);
                CHECK(man == NULL);
                corrupt++;
            }
            es_manifest_free(man);
        }
    }

    /* most single-byte damage must be detected */
    CHECK(corrupt > ok);
}

static void test_nested_source_repo(void)
{
    int inside;
    CHECK(es_path_is_inside("C:\\Documents\\important", "C:\\Backups\\", &inside) == ES_OK);
    CHECK(inside == 0);

    CHECK(es_path_is_inside("C:\\Documents\\important", "C:\\Documents", &inside) == ES_OK);
    CHECK(inside == 1);

    CHECK(es_path_is_inside("C:\\Documents\\important", "C:\\Documents\\", &inside) == ES_OK);
    CHECK(inside == 1);

    CHECK(es_path_is_inside("C:\\Documents\\important", "C:\\documents", &inside) == ES_OK);
    CHECK(inside == 1);

    CHECK(es_path_is_inside("C:\\Documents2", "C:\\Documents", &inside) == ES_OK);
    CHECK(inside == 0);

    CHECK(es_path_is_inside("C:\\Documents", "C:\\Documents", &inside) == ES_OK);
    CHECK(inside == 1);

    CHECK(es_path_is_inside("C:\\Other", "C:\\Docs1", &inside) == ES_OK);
    CHECK(inside == 0);
}

/* Number of regular files below root/rel, or (size_t)-1 if it can't be scanned. */
static size_t count_files(const char* root, const char* rel)
{
    char* path = NULL;
    es_file_list_t list;
    size_t count = (size_t)-1;

    if (es_path_join(root, rel, &path) == ES_OK && es_scan(path, &list) == ES_OK)
    {
        count = 0;
        for (size_t i = 0; i < list.count; ++i)
            if (!list.items[i].is_dir)
                count++;
        es_file_list_free(&list);
    }
    free(path);
    return count;
}

/* Source tree used by the backup tests. Distinct chunks:
   "xxxxx" (a.txt and dup.txt share it), "xxx", and 3 from big.bin = 5. */
#define BACKUP_ENTRIES 7
#define BACKUP_OBJECTS 5
#define BACKUP_BIG     (2u * 1024u * 1024u + 512u * 1024u)  /* 2.5 MiB -> 3 chunks */
#define BACKUP_TOTAL   (5u + 5u + 3u + 0u + BACKUP_BIG)

static int make_backup_source(const char* src)
{
    char* big = NULL;
    int ok = make_dir(src, "")
          && make_dir(src, "emptydir")
          && make_dir(src, "sub")
          && make_file(src, "sub/a.txt", 5)
          && make_file(src, "dup.txt", 5)
          && make_file(src, "b.txt", 3)
          && make_file(src, "empty.txt", 0)
          && es_path_join(src, "big.bin", &big) == ES_OK
          && make_pattern_file(big, BACKUP_BIG);
    free(big);
    return ok;
}

typedef struct {
    int           calls;
    uint64_t      last_done;
    uint64_t      last_total;
    volatile int* cancel_on_first;  /* if set, progress sets it on its first call */
} progress_rec;

static void record_progress(void* user, uint64_t done, uint64_t total, const char* path)
{
    progress_rec* r = user;
    CHECK(path != NULL);
    CHECK(done >= r->last_done);
    r->calls++;
    r->last_done = done;
    r->last_total = total;
    if (r->cancel_on_first)
        *r->cancel_on_first = 1;
}

/* Snapshot ids in the repo, sorted. 0 on failure (already CHECKed). */
static int list_repo_snapshots(const char* repo, es_str_list_t* out)
{
    es_storage_t s;
    int rc = es_local_open(repo, &s);
    CHECK(rc == ES_OK);
    if (rc != ES_OK)
        return 0;
    rc = s.list_snapshots(s.ctx, out);
    CHECK(rc == ES_OK);
    s.close(s.ctx);
    return rc == ES_OK;
}

static void test_es_backup(void)
{
    const char* root = ES_TEST_DIR "/test_es_backup";
    const char* src  = ES_TEST_DIR "/test_es_backup/src";
    const char* repo = ES_TEST_DIR "/test_es_backup/repo";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_backup_source(src));
    CHECK(es_local_init(repo) == ES_OK);

    /* first backup stores every distinct chunk once, progress reaches the total */
    char id1[32] = {0};
    progress_rec rec = {0};
    CHECK(es_backup(repo, src, record_progress, &rec, NULL, id1, 0, NULL) == ES_OK);
    CHECK(strlen(id1) == 16);
    CHECK(es_validate_snapshot_id(id1) == ES_OK);
    CHECK(count_files(repo, "objects") == BACKUP_OBJECTS);
    CHECK(count_entries(repo, "tmp") == 0);
    CHECK(rec.calls == 3 + 3);  /* a.txt, dup.txt, b.txt + 3 big.bin chunks */
    CHECK(rec.last_done == BACKUP_TOTAL);
    CHECK(rec.last_total == BACKUP_TOTAL);

    /* the snapshot is a parseable manifest of the whole tree */
    es_storage_t s;
    void* data = NULL;
    size_t size = 0;
    es_manifest_t* man = NULL;
    CHECK(es_local_open(repo, &s) == ES_OK);
    CHECK(s.get_snapshot(s.ctx, id1, &data, &size) == ES_OK);
    s.close(s.ctx);
    CHECK(es_manifest_parse(data, size, &man) == ES_OK);
    free(data);
    if (man)
    {
        CHECK(man->count == BACKUP_ENTRIES);
        CHECK_STR_EQ(man->created, id1);
        for (size_t i = 0; i < man->count; ++i)
        {
            const es_manifest_entry_t* e = &man->items[i];
            if (strcmp(e->info.rel_path, "big.bin") == 0)
                CHECK(e->chunk_count == 3);
            else if (strcmp(e->info.rel_path, "empty.txt") == 0 || e->info.is_dir)
                CHECK(e->chunk_count == 0);
            else
                CHECK(e->chunk_count == 1);
        }
        es_manifest_free(man);
    }

    /* second backup of the unchanged tree: 0 new objects, one more snapshot.
       Ids have 1 s resolution, so wait to get a distinct one. */
    Sleep(1100);
    char id2[32] = {0};
    CHECK(es_backup(repo, src, NULL, NULL, NULL, id2, 0, NULL) == ES_OK);
    CHECK(strcmp(id1, id2) < 0);
    CHECK(count_files(repo, "objects") == BACKUP_OBJECTS);
    CHECK(count_entries(repo, "tmp") == 0);

    es_str_list_t list;
    if (list_repo_snapshots(repo, &list))
    {
        CHECK(list.count == 2);
        if (list.count == 2)
        {
            CHECK_STR_EQ(list.items[0], id1);
            CHECK_STR_EQ(list.items[1], id2);
        }
        es_str_list_free(&list);
    }

    remove_tree(root);
}

static void test_es_backup_cancel(void)
{
    const char* root = ES_TEST_DIR "/test_es_backup_cancel";
    const char* src  = ES_TEST_DIR "/test_es_backup_cancel/src";
    const char* repo = ES_TEST_DIR "/test_es_backup_cancel/repo";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_backup_source(src));
    CHECK(es_local_init(repo) == ES_OK);

    /* cancelled before start: nothing stored at all */
    char id[32] = {0};
    volatile int cancel = 1;
    CHECK(es_backup(repo, src, NULL, NULL, &cancel, id, 0, NULL) == ES_ERR_CANCELLED);
    CHECK(count_files(repo, "objects") == 0);
    CHECK(count_entries(repo, "snapshots") == 0);

    /* cancelled after the first chunk: stops early, still no snapshot */
    cancel = 0;
    progress_rec rec = {0};
    rec.cancel_on_first = &cancel;
    CHECK(es_backup(repo, src, record_progress, &rec, &cancel, id, 0, NULL) == ES_ERR_CANCELLED);
    CHECK(rec.calls == 1);
    CHECK(count_files(repo, "objects") == 1);
    CHECK(count_entries(repo, "snapshots") == 0);
    CHECK(count_entries(repo, "tmp") == 0);

    /* not cancelled: a normal backup still works on the same repo */
    cancel = 0;
    CHECK(es_backup(repo, src, NULL, NULL, &cancel, id, 0, NULL) == ES_OK);
    CHECK(count_files(repo, "objects") == BACKUP_OBJECTS);
    CHECK(count_entries(repo, "snapshots") == 1);

    remove_tree(root);
}

static void test_es_backup_invalid(void)
{
    const char* root = ES_TEST_DIR "/test_es_backup_invalid";
    const char* src  = ES_TEST_DIR "/test_es_backup_invalid/src";
    const char* repo = ES_TEST_DIR "/test_es_backup_invalid/repo";
    char id[32] = {0};

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_backup_source(src));
    CHECK(es_local_init(repo) == ES_OK);

    /* repo inside source (or equal to it) is refused before anything is written */
    CHECK(es_local_init(ES_TEST_DIR "/test_es_backup_invalid/src/repo") == ES_OK);
    CHECK(es_backup(ES_TEST_DIR "/test_es_backup_invalid/src/repo", src,
        NULL, NULL, NULL, id, 0, NULL) == ES_ERR_INVALID);
    CHECK(count_entries(src, "repo/snapshots") == 0);
    CHECK(es_backup(src, src, NULL, NULL, NULL, id, 0, NULL) == ES_ERR_INVALID);

    /* missing source, missing or uninitialized repo */
    CHECK(es_backup(repo, ES_TEST_DIR "/test_es_backup_invalid/nope",
        NULL, NULL, NULL, id, 0, NULL) == ES_ERR_NOT_FOUND);
    CHECK(count_entries(repo, "snapshots") == 0);
    CHECK(es_backup(ES_TEST_DIR "/test_es_backup_invalid/nope", src,
        NULL, NULL, NULL, id, 0, NULL) != ES_OK);
    CHECK(es_backup(src, repo, NULL, NULL, NULL, id, 0, NULL) != ES_OK);  /* src has no repository.meta */

    CHECK(es_backup(NULL, src, NULL, NULL, NULL, id, 0, NULL) == ES_ERR_INVALID);
    CHECK(es_backup(repo, NULL, NULL, NULL, NULL, id, 0, NULL) == ES_ERR_INVALID);
    CHECK(es_backup(repo, src, NULL, NULL, NULL, NULL, 0, NULL) == ES_ERR_INVALID);

    remove_tree(root);
}

/* 1 if the files at a and b hold exactly the same bytes. */
static int files_equal(const char* a, const char* b)
{
    static char buf_a[64 * 1024], buf_b[64 * 1024];
    wchar_t *wa = NULL, *wb = NULL;
    FILE *fa = NULL, *fb = NULL;
    int same = 0;

    if (es_utf8_to_wide(a, &wa) == ES_OK && es_utf8_to_wide(b, &wb) == ES_OK
        && _wfopen_s(&fa, wa, L"rb") == 0 && _wfopen_s(&fb, wb, L"rb") == 0)
    {
        size_t na = 0, nb = 0;
        same = 1;
        do
        {
            na = fread(buf_a, 1, sizeof(buf_a), fa);
            nb = fread(buf_b, 1, sizeof(buf_b), fb);
            if (na != nb || memcmp(buf_a, buf_b, na) != 0)
                same = 0;
        } while (same && na > 0);
    }

    if (fa) fclose(fa);
    if (fb) fclose(fb);
    free(wa);
    free(wb);
    return same;
}

/* 1 if both trees have the same entries (path, type, size, file mtime) and the
   same file bytes. Prints the first difference to stderr. */
static int trees_equal(const char* a, const char* b)
{
    es_file_list_t la, lb;
    if (es_scan(a, &la) != ES_OK)
        return 0;
    if (es_scan(b, &lb) != ES_OK)
    {
        es_file_list_free(&la);
        return 0;
    }

    int same = la.count == lb.count;
    if (!same)
        fprintf(stderr, "trees differ: %zu vs %zu entries\n", la.count, lb.count);

    for (size_t i = 0; same && i < la.count; ++i)
    {
        const es_file_entry_t* x = &la.items[i];
        const es_file_entry_t* y = &lb.items[i];

        /* directory mtimes change when children are created, so only files */
        same = strcmp(x->rel_path, y->rel_path) == 0
            && x->is_dir == y->is_dir
            && x->size == y->size
            && (x->is_dir || x->mtime == y->mtime);

        if (same && !x->is_dir)
        {
            char *pa = NULL, *pb = NULL;
            same = es_path_join(a, x->rel_path, &pa) == ES_OK
                && es_path_join(b, y->rel_path, &pb) == ES_OK
                && files_equal(pa, pb);
            free(pa);
            free(pb);
        }

        if (!same)
            fprintf(stderr, "trees differ at '%s' / '%s'\n", x->rel_path, y->rel_path);
    }

    es_file_list_free(&la);
    es_file_list_free(&lb);
    return same;
}

/* Number of files below root whose path ends with suffix, or (size_t)-1. */
static size_t count_suffix(const char* root, const char* suffix)
{
    es_file_list_t list;
    if (es_scan(root, &list) != ES_OK)
        return (size_t)-1;

    size_t count = 0, n = strlen(suffix);
    for (size_t i = 0; i < list.count; ++i)
    {
        size_t len = strlen(list.items[i].rel_path);
        if (len >= n && strcmp(list.items[i].rel_path + len - n, suffix) == 0)
            count++;
    }
    es_file_list_free(&list);
    return count;
}

static int path_exists(const char* root, const char* rel)
{
    char* path = NULL;
    wchar_t* w = NULL;
    int exists = es_path_join(root, rel, &path) == ES_OK
              && es_utf8_to_wide(path, &w) == ES_OK
              && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
    free(w);
    free(path);
    return exists;
}

static int delete_file(const char* root, const char* rel)
{
    char* path = NULL;
    wchar_t* w = NULL;
    int ok = es_path_join(root, rel, &path) == ES_OK
          && es_utf8_to_wide(path, &w) == ES_OK
          && DeleteFileW(w);
    free(w);
    free(path);
    return ok;
}

/* Copies chunk id `index` of the entry at rel_path in snapshot snap into out_id. */
static int snapshot_chunk_id(const char* repo, const char* snap, const char* rel_path,
    size_t index, char out_id[ES_HASH_HEX_LEN + 1])
{
    es_storage_t s;
    void* data = NULL;
    size_t size = 0;
    es_manifest_t* man = NULL;
    int found = 0;

    if (es_local_open(repo, &s) != ES_OK)
        return 0;
    if (s.get_snapshot(s.ctx, snap, &data, &size) == ES_OK
        && es_manifest_parse(data, size, &man) == ES_OK)
    {
        for (size_t i = 0; i < man->count; ++i)
        {
            const es_manifest_entry_t* e = &man->items[i];
            if (strcmp(e->info.rel_path, rel_path) == 0 && index < e->chunk_count)
            {
                memcpy(out_id, e->ids[index], ES_HASH_HEX_LEN + 1);
                found = 1;
            }
        }
    }
    es_manifest_free(man);
    free(data);
    s.close(s.ctx);
    return found;
}

/* The backup tree plus a dot file and a Unicode dir/file. */
static int make_restore_source(const char* src)
{
    return make_backup_source(src)
        && make_file(src, ".gitignore", 2)
        && make_dir(src, UNI_DIR)
        && make_file(src, UNI_DIR "/" UNI_FILE, 4);
}

#define RESTORE_TOTAL (BACKUP_TOTAL + 2u + 4u)

/* the restore tests run once on one thread and once on 8 */
#define RESTORE_WORKER_RUNS(body) \
    do { \
        es_restore_opts_t one = { 1 }, eight = { 8 }; \
        body(&one); \
        body(&eight); \
    } while (0)

static void restore_basic(const es_restore_opts_t* o)
{
    const char* root  = ES_TEST_DIR "/test_es_restore";
    const char* src   = ES_TEST_DIR "/test_es_restore/src";
    const char* repo  = ES_TEST_DIR "/test_es_restore/repo";
    const char* out   = ES_TEST_DIR "/test_es_restore/out";
    const char* empty = ES_TEST_DIR "/test_es_restore/empty";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_restore_source(src));
    CHECK(es_local_init(repo) == ES_OK);

    char id[32] = {0};
    CHECK(es_backup(repo, src, NULL, NULL, NULL, id, 0, NULL) == ES_OK);

    /* es_list sees exactly that snapshot */
    es_str_list_t list;
    CHECK(es_list(repo, &list) == ES_OK);
    CHECK(list.count == 1);
    if (list.count == 1)
        CHECK_STR_EQ(list.items[0], id);
    es_str_list_free(&list);

    /* missing target is created; the result is byte-identical, incl. file mtimes */
    progress_rec rec = {0};
    CHECK(es_restore(repo, id, out, record_progress, &rec, NULL, NULL, o) == ES_OK);
    CHECK(trees_equal(src, out));
    CHECK(rec.last_done == RESTORE_TOTAL);
    CHECK(rec.last_total == RESTORE_TOTAL);

    /* non-empty target is refused and left alone */
    CHECK(es_restore(repo, id, out, NULL, NULL, NULL, NULL, o) == ES_ERR_INVALID);
    CHECK(trees_equal(src, out));

    /* existing empty target is fine; a reused error struct comes back cleared */
    es_error_info_t err;
    memset(&err, 'x', sizeof(err));
    CHECK(make_dir(empty, ""));
    CHECK(es_restore(repo, id, empty, NULL, NULL, NULL, &err, o) == ES_OK);
    CHECK(trees_equal(src, empty));
    CHECK(err.kind == ES_FAIL_NONE);
    CHECK(err.path[0] == '\0');
    CHECK(err.object_id[0] == '\0');

    /* a bad argument is not corruption: no details */
    CHECK(es_restore(repo, id, out, NULL, NULL, NULL, &err, o) == ES_ERR_INVALID);
    CHECK(err.kind == ES_FAIL_NONE);

    remove_tree(root);
}

static void test_es_restore(void)
{
    RESTORE_WORKER_RUNS(restore_basic);
}

static void restore_corrupt(const es_restore_opts_t* o)
{
    const char* root = ES_TEST_DIR "/test_es_restore_corrupt";
    const char* src  = ES_TEST_DIR "/test_es_restore_corrupt/src";
    const char* repo = ES_TEST_DIR "/test_es_restore_corrupt/repo";
    const char* out1 = ES_TEST_DIR "/test_es_restore_corrupt/out1";
    const char* out2 = ES_TEST_DIR "/test_es_restore_corrupt/out2";
    const char* out3 = ES_TEST_DIR "/test_es_restore_corrupt/out3";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_backup_source(src));
    CHECK(es_local_init(repo) == ES_OK);

    char snap[32] = {0};
    CHECK(es_backup(repo, src, NULL, NULL, NULL, snap, 0, NULL) == ES_OK);

    /* same object name and size, different bytes: only the re-hash can catch it,
       and the half-written big.bin.vstmp is cleaned up. (Chunk 1 holds the
       pattern from offset 1 MiB; rewriting it from offset 0 changes every byte.) */
    char id[ES_HASH_HEX_LEN + 1] = {0};
    char rel[128];
    char* obj = NULL;
    es_storage_t s;
    void* good = NULL;
    size_t good_size = 0;
    CHECK(snapshot_chunk_id(repo, snap, "big.bin", 1, id));
    CHECK(es_local_open(repo, &s) == ES_OK);
    CHECK(s.get_object(s.ctx, id, &good, &good_size) == ES_OK);  /* to repair it below */
    snprintf(rel, sizeof(rel), "objects/%.2s/%s", id, id);
    CHECK(es_path_join(repo, rel, &obj) == ES_OK);
    CHECK(make_pattern_file(obj, ES_CHUNK_SIZE));
    free(obj);
    es_error_info_t err;
    CHECK(es_restore(repo, snap, out1, NULL, NULL, NULL, &err, o) == ES_ERR_CORRUPT);
    CHECK(count_suffix(out1, ".vstmp") == 0);
    CHECK(!path_exists(out1, "big.bin"));
    CHECK(err.kind == ES_FAIL_HASH);
    CHECK_STR_EQ(err.path, "big.bin");
    CHECK_STR_EQ(err.object_id, id);

    /* repair it, so the next case has exactly one problem: with several
       workers, which of two damaged files fails first is a race */
    CHECK(delete_file(repo, rel));
    CHECK(s.put_object(s.ctx, id, good, good_size) == ES_OK);
    free(good);

    /* missing object: still CORRUPT (NOT_FOUND means "no such snapshot"), but the kind says why */
    CHECK(snapshot_chunk_id(repo, snap, "b.txt", 0, id));
    snprintf(rel, sizeof(rel), "objects/%.2s/%s", id, id);
    CHECK(delete_file(repo, rel));
    CHECK(es_restore(repo, snap, out2, NULL, NULL, NULL, &err, o) == ES_ERR_CORRUPT);
    CHECK(count_suffix(out2, ".vstmp") == 0);
    CHECK(err.kind == ES_FAIL_MISSING);
    CHECK_STR_EQ(err.path, "b.txt");
    CHECK_STR_EQ(err.object_id, id);

    /* snapshot file that doesn't parse: no file to name, but the kind says so */
    const char garbage[] = "not a manifest\n";
    CHECK(s.put_snapshot(s.ctx, "garbage", garbage, sizeof(garbage) - 1) == ES_OK);
    s.close(s.ctx);
    CHECK(es_restore(repo, "garbage", out3, NULL, NULL, NULL, &err, o) == ES_ERR_CORRUPT);
    CHECK(err.kind == ES_FAIL_MANIFEST);
    CHECK(err.path[0] == '\0');
    CHECK(err.object_id[0] == '\0');

    remove_tree(root);
}

static void test_es_restore_corrupt(void)
{
    RESTORE_WORKER_RUNS(restore_corrupt);
}

/* Two files damaged at once: with several workers both can fail at the same
   time, and the reported path and object id must still be one file's pair.
   Each file is one chunk of its own (different sizes = different content). */
#define DAMAGED_FILES 16
#define DAMAGED_RUNS  20

static void test_es_restore_two_damaged(void)
{
    const char* root = ES_TEST_DIR "/test_es_restore_two_damaged";
    const char* src  = ES_TEST_DIR "/test_es_restore_two_damaged/src";
    const char* repo = ES_TEST_DIR "/test_es_restore_two_damaged/repo";
    const char* bad[2] = { "f03.txt", "f12.txt" };
    char ids[2][ES_HASH_HEX_LEN + 1] = {{0}};
    char name[32], rel[128];

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_dir(src, ""));
    for (int i = 0; i < DAMAGED_FILES; ++i)
    {
        snprintf(name, sizeof(name), "f%02d.txt", i);
        CHECK(make_file(src, name, (unsigned long)(i + 1)));
    }
    CHECK(es_local_init(repo) == ES_OK);

    char snap[32] = {0};
    CHECK(es_backup(repo, src, NULL, NULL, NULL, snap, 0, NULL) == ES_OK);

    /* a 7-byte pattern where 'x' bytes were: the re-hash fails for both */
    for (int k = 0; k < 2; ++k)
    {
        char* obj = NULL;
        CHECK(snapshot_chunk_id(repo, snap, bad[k], 0, ids[k]));
        snprintf(rel, sizeof(rel), "objects/%.2s/%s", ids[k], ids[k]);
        CHECK(es_path_join(repo, rel, &obj) == ES_OK);
        CHECK(make_pattern_file(obj, 7));
        free(obj);
    }

    es_restore_opts_t o = { 8 };
    for (int run = 0; run < DAMAGED_RUNS; ++run)
    {
        char out[128];
        snprintf(out, sizeof(out), "%s/out%02d", root, run);

        es_error_info_t err;
        CHECK(es_restore(repo, snap, out, NULL, NULL, NULL, &err, &o) == ES_ERR_CORRUPT);
        CHECK(err.kind == ES_FAIL_HASH);
        CHECK(count_suffix(out, ".vstmp") == 0);

        int which = strcmp(err.path, bad[0]) == 0 ? 0
                  : strcmp(err.path, bad[1]) == 0 ? 1 : -1;
        CHECK(which >= 0);
        if (which >= 0)
            CHECK_STR_EQ(err.object_id, ids[which]);
    }

    remove_tree(root);
}

static void test_es_restore_traversal(void)
{
    const char* root = ES_TEST_DIR "/test_es_restore_traversal";
    const char* repo = ES_TEST_DIR "/test_es_restore_traversal/repo";
    const char* out  = ES_TEST_DIR "/test_es_restore_traversal/out";
    const char* bad[] = {
        "../escaped.txt",
        "sub/../../escaped.txt",
        "/escaped.txt",
        "C:/escaped.txt",
        "..\\escaped.txt",
        "ok.txt:stream",
    };

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(es_local_init(repo) == ES_OK);

    es_storage_t s;
    CHECK(es_local_open(repo, &s) == ES_OK);

    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        /* a valid first entry, so a restore that doesn't validate up front would write it */
        es_file_entry_t good = {0};
        good.rel_path = "first.txt";
        es_file_entry_t evil = {0};
        evil.rel_path = (char*)bad[i];

        es_manifest_t* man = NULL;
        void* buf = NULL;
        size_t len = 0;
        char snap[32];
        snprintf(snap, sizeof(snap), "evil%zu", i);

        CHECK(es_manifest_create("C:/src", MAN_CREATED, &man) == ES_OK);
        CHECK(es_manifest_add_entry(man, &good) == ES_OK);
        CHECK(es_manifest_add_entry(man, &evil) == ES_OK);
        CHECK(es_manifest_serialize(man, &buf, &len) == ES_OK);
        CHECK(s.put_snapshot(s.ctx, snap, buf, len) == ES_OK);
        es_manifest_free(man);
        free(buf);

        es_error_info_t err;
        CHECK(es_restore(repo, snap, out, NULL, NULL, NULL, &err, NULL) == ES_ERR_CORRUPT);
        /* paths are checked before the target is even created */
        CHECK(!path_exists(out, ""));
        CHECK(err.kind == ES_FAIL_PATH);
        CHECK_STR_EQ(err.path, bad[i]);
    }
    s.close(s.ctx);

    CHECK(!path_exists(root, "escaped.txt"));
    CHECK(!path_exists(ES_TEST_DIR, "escaped.txt"));

    remove_tree(root);
}

static void restore_cancel(const es_restore_opts_t* o)
{
    const char* root = ES_TEST_DIR "/test_es_restore_cancel";
    const char* src  = ES_TEST_DIR "/test_es_restore_cancel/src";
    const char* repo = ES_TEST_DIR "/test_es_restore_cancel/repo";
    const char* out1 = ES_TEST_DIR "/test_es_restore_cancel/out1";
    const char* out2 = ES_TEST_DIR "/test_es_restore_cancel/out2";
    const char* out3 = ES_TEST_DIR "/test_es_restore_cancel/out3";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_backup_source(src));
    CHECK(es_local_init(repo) == ES_OK);

    char snap[32] = {0};
    CHECK(es_backup(repo, src, NULL, NULL, NULL, snap, 0, NULL) == ES_OK);

    /* cancelled before start */
    volatile int cancel = 1;
    CHECK(es_restore(repo, snap, out1, NULL, NULL, &cancel, NULL, o) == ES_ERR_CANCELLED);
    CHECK(count_suffix(out1, ".vstmp") == 0);

    /* cancelled from the first progress call, which comes before any file is
       started: no file is written, no temp files left. (calls >= 1, not == 1:
       a slow machine may get a 100 ms progress tick in before the join.) */
    cancel = 0;
    progress_rec rec = {0};
    rec.cancel_on_first = &cancel;
    CHECK(es_restore(repo, snap, out2, record_progress, &rec, &cancel, NULL, o) == ES_ERR_CANCELLED);
    CHECK(rec.calls >= 1);
    CHECK(rec.last_done == 0);
    CHECK(count_suffix(out2, ".vstmp") == 0);
    CHECK(!path_exists(out2, "big.bin"));
    CHECK(!path_exists(out2, "b.txt"));

    /* not cancelled: a full restore still works */
    cancel = 0;
    CHECK(es_restore(repo, snap, out3, NULL, NULL, &cancel, NULL, o) == ES_OK);
    CHECK(trees_equal(src, out3));

    remove_tree(root);
}

static void test_es_restore_cancel(void)
{
    RESTORE_WORKER_RUNS(restore_cancel);
}

static void test_es_local_open_cleans_tmp(void)
{
    const char* root = ES_TEST_DIR "/test_es_local_open_cleans_tmp";
    const char* repo = ES_TEST_DIR "/test_es_local_open_cleans_tmp/repo";
    es_storage_t s;

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(es_local_init(repo) == ES_OK);

    /* leftovers of a killed backup: plain files go, a folder we never create is left alone */
    CHECK(make_file(repo, "tmp/abc123", 10));
    CHECK(make_file(repo, "tmp/def456", 0));
    CHECK(make_dir(repo, "tmp/keepdir"));
    CHECK(make_file(repo, "tmp/keepdir/inner", 1));
    CHECK(es_local_open(repo, &s) == ES_OK);
    s.close(s.ctx);
    CHECK(!path_exists(repo, "tmp/abc123"));
    CHECK(!path_exists(repo, "tmp/def456"));
    CHECK(path_exists(repo, "tmp/keepdir/inner"));

    /* a file another writer still holds open can't be deleted; open must still succeed */
    char* busy = NULL;
    wchar_t* busy_wide = NULL;
    HANDLE h = INVALID_HANDLE_VALUE;
    CHECK(es_path_join(repo, "tmp/busy", &busy) == ES_OK);
    CHECK(es_utf8_to_wide(busy, &busy_wide) == ES_OK);
    if (busy_wide)
        h = CreateFileW(busy_wide, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK(es_local_open(repo, &s) == ES_OK);
    s.close(s.ctx);
    CHECK(path_exists(repo, "tmp/busy"));
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    free(busy);
    free(busy_wide);

    /* once released, the next open removes it */
    CHECK(es_local_open(repo, &s) == ES_OK);
    s.close(s.ctx);
    CHECK(!path_exists(repo, "tmp/busy"));

    remove_tree(root);
}

static void test_es_backup_killed_keeps_old(void)
{
    const char* root = ES_TEST_DIR "/test_es_backup_killed_keeps_old";
    const char* src  = ES_TEST_DIR "/test_es_backup_killed_keeps_old/src";
    const char* repo = ES_TEST_DIR "/test_es_backup_killed_keeps_old/repo";
    const char* out  = ES_TEST_DIR "/test_es_backup_killed_keeps_old/out";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_backup_source(src));
    CHECK(es_local_init(repo) == ES_OK);

    char snap_a[32] = {0};
    CHECK(es_backup(repo, src, NULL, NULL, NULL, snap_a, 0, NULL) == ES_OK);

    /* a crashed run leaves a half-written file in tmp/; the next run is cancelled mid-way */
    char snap_b[32] = {0};
    volatile int cancel = 0;
    progress_rec rec = {0};
    rec.cancel_on_first = &cancel;
    CHECK(make_file(src, "new.txt", 7));
    CHECK(make_file(repo, "tmp/half-written", 20));
    CHECK(es_backup(repo, src, record_progress, &rec, &cancel, snap_b, 0, NULL) == ES_ERR_CANCELLED);
    CHECK(!path_exists(repo, "tmp/half-written"));

    /* only A is visible, and it still restores to exactly what was backed up */
    es_str_list_t list;
    CHECK(es_list(repo, &list) == ES_OK);
    CHECK(list.count == 1);
    if (list.count == 1)
        CHECK_STR_EQ(list.items[0], snap_a);
    es_str_list_free(&list);

    CHECK(delete_file(src, "new.txt"));
    CHECK(es_restore(repo, snap_a, out, NULL, NULL, NULL, NULL, NULL) == ES_OK);
    CHECK(trees_equal(src, out));

    remove_tree(root);
}

static void test_es_backup_corrupt_prev(void)
{
    const char* root = ES_TEST_DIR "/test_es_backup_corrupt_prev";
    const char* src  = ES_TEST_DIR "/test_es_backup_corrupt_prev/src";
    const char* repo = ES_TEST_DIR "/test_es_backup_corrupt_prev/repo";
    const char* out1 = ES_TEST_DIR "/test_es_backup_corrupt_prev/out1";
    const char* out2 = ES_TEST_DIR "/test_es_backup_corrupt_prev/out2";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_backup_source(src));
    CHECK(es_local_init(repo) == ES_OK);

    char snap_a[32] = {0};
    CHECK(es_backup(repo, src, NULL, NULL, NULL, snap_a, 0, NULL) == ES_OK);

    /* newest snapshot damaged: fast mode would trust it, so backup stops and names it */
    char rel[64];
    snprintf(rel, sizeof(rel), "snapshots/%s", snap_a);
    CHECK(make_file(repo, rel, 9));

    char id[32] = {0};
    es_error_info_t err;
    memset(&err, 'x', sizeof(err));
    Sleep(1100);
    CHECK(es_backup(repo, src, NULL, NULL, NULL, id, 0, &err) == ES_ERR_CORRUPT);
    CHECK(err.kind == ES_FAIL_MANIFEST);
    CHECK_STR_EQ(err.snapshot, snap_a);
    CHECK(err.path[0] == '\0');
    CHECK(err.object_id[0] == '\0');
    CHECK(count_entries(repo, "snapshots") == 1);

    /* restore of the damaged one says the same */
    CHECK(es_restore(repo, snap_a, out1, NULL, NULL, NULL, &err, NULL) == ES_ERR_CORRUPT);
    CHECK(err.kind == ES_FAIL_MANIFEST);
    CHECK_STR_EQ(err.snapshot, snap_a);

    /* --verify never reads the old snapshot: the way past it */
    char snap_b[32] = {0};
    CHECK(es_backup(repo, src, NULL, NULL, NULL, snap_b, 1, &err) == ES_OK);
    CHECK(err.kind == ES_FAIL_NONE);
    CHECK(count_entries(repo, "snapshots") == 2);

    /* the good snapshot is now the newest, so fast mode works again */
    char snap_c[32] = {0};
    Sleep(1100);
    CHECK(es_backup(repo, src, NULL, NULL, NULL, snap_c, 0, &err) == ES_OK);
    CHECK(es_restore(repo, snap_c, out2, NULL, NULL, NULL, NULL, NULL) == ES_OK);
    CHECK(trees_equal(src, out2));

    remove_tree(root);
}

/* every chunk identical, so one object is used several times by the same file */
static int make_zero_file(const char* root, const char* rel, size_t size)
{
    char* path = NULL;
    wchar_t* w = NULL;
    int ok = es_path_join(root, rel, &path) == ES_OK
          && es_utf8_to_wide(path, &w) == ES_OK;
    free(path);
    if (!ok)
        return 0;

    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE)
        return 0;

    static const uint8_t block[64 * 1024] = {0};
    size_t done = 0;
    while (ok && done < size)
    {
        size_t want = size - done < sizeof(block) ? size - done : sizeof(block);
        unsigned long written = 0;
        ok = WriteFile(h, block, (DWORD)want, &written, NULL) && written == want;
        done += want;
    }
    CloseHandle(h);
    return ok;
}

#define VERIFY_MAX_FAILS 16

typedef struct {
    progress_rec    prog;   /* first, so record_progress can take the same pointer */
    size_t          count;
    es_error_info_t fails[VERIFY_MAX_FAILS];
} verify_rec;

static void record_fail(void* user, const es_error_info_t* fail)
{
    verify_rec* r = user;
    CHECK(fail->kind != ES_FAIL_NONE);
    if (r->count < VERIFY_MAX_FAILS)
        r->fails[r->count] = *fail;
    r->count++;
}

/* how many recorded failures match; NULL snapshot / path = any */
static size_t count_fails(const verify_rec* r, es_fail_kind kind, const char* snapshot, const char* path)
{
    size_t n = 0;
    for (size_t i = 0; i < r->count && i < VERIFY_MAX_FAILS; ++i)
        if (r->fails[i].kind == kind
            && (!snapshot || strcmp(r->fails[i].snapshot, snapshot) == 0)
            && (!path || strcmp(r->fails[i].path, path) == 0))
            n++;
    return n;
}

static int overwrite_object(const char* repo, const char* id, unsigned long size)
{
    char rel[128];
    snprintf(rel, sizeof(rel), "objects/%.2s/%s", id, id);
    return make_file(repo, rel, size);
}

static int delete_object(const char* repo, const char* id)
{
    char rel[128];
    snprintf(rel, sizeof(rel), "objects/%.2s/%s", id, id);
    return delete_file(repo, rel);
}

static void test_es_verify(void)
{
    const char* root = ES_TEST_DIR "/test_es_verify";
    const char* src  = ES_TEST_DIR "/test_es_verify/src";
    const char* repo = ES_TEST_DIR "/test_es_verify/repo";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_backup_source(src));
    CHECK(make_zero_file(src, "zeros.bin", 2u * ES_CHUNK_SIZE));
    CHECK(es_local_init(repo) == ES_OK);

    /* empty repo: nothing to check, nothing wrong */
    es_verify_report_t rep;
    CHECK(es_verify(repo, NULL, NULL, NULL, NULL, &rep) == ES_OK);
    CHECK(rep.snapshots == 0 && rep.objects == 0 && rep.problems == 0);

    /* two snapshots sharing almost everything; B adds one file */
    char snap_a[32] = {0}, snap_b[32] = {0};
    CHECK(es_backup(repo, src, NULL, NULL, NULL, snap_a, 0, NULL) == ES_OK);
    Sleep(1100);
    CHECK(make_file(src, "new.txt", 7));
    CHECK(es_backup(repo, src, NULL, NULL, NULL, snap_b, 0, NULL) == ES_OK);

    /* clean: every distinct object once (backup set + zeros + new.txt), progress reaches the end */
    verify_rec rec = {0};
    CHECK(es_verify(repo, record_progress, record_fail, &rec, NULL, &rep) == ES_OK);
    CHECK(rep.snapshots == 2);
    CHECK(rep.objects == BACKUP_OBJECTS + 2);
    CHECK(rep.problems == 0 && rep.bad_objects == 0 && rep.bad_snapshots == 0);
    CHECK(rec.count == 0);
    CHECK(rec.prog.last_done == rec.prog.last_total);
    CHECK(rec.prog.last_total == BACKUP_BIG + 5 + 3 + 2u * ES_CHUNK_SIZE / 2 + 7);

    /* damage: the object sub/a.txt and dup.txt share, the zero chunk, a big.bin chunk, a snapshot */
    char id_shared[ES_HASH_HEX_LEN + 1] = {0};
    char id_zero[ES_HASH_HEX_LEN + 1] = {0};
    char id_big[ES_HASH_HEX_LEN + 1] = {0};
    CHECK(snapshot_chunk_id(repo, snap_a, "dup.txt", 0, id_shared));
    CHECK(snapshot_chunk_id(repo, snap_a, "zeros.bin", 0, id_zero));
    CHECK(snapshot_chunk_id(repo, snap_a, "big.bin", 0, id_big));
    CHECK(overwrite_object(repo, id_shared, 4));   /* "xxxx": 5 would rewrite the same bytes */
    CHECK(overwrite_object(repo, id_zero, 3));
    CHECK(delete_object(repo, id_big));

    es_storage_t s;
    const char garbage[] = "not a manifest\n";
    CHECK(es_local_open(repo, &s) == ES_OK);
    CHECK(s.put_snapshot(s.ctx, "garbage", garbage, sizeof(garbage) - 1) == ES_OK);
    s.close(s.ctx);

    /* everything is found in one run, not just the first problem */
    memset(&rec, 0, sizeof(rec));
    CHECK(es_verify(repo, record_progress, record_fail, &rec, NULL, &rep) == ES_ERR_CORRUPT);
    CHECK(rep.snapshots == 3);
    CHECK(rep.bad_snapshots == 1);
    CHECK(rep.objects == BACKUP_OBJECTS + 2);
    CHECK(rep.bad_objects == 3);
    /* garbage + shared (2 files x 2 snapshots) + zeros (once per snapshot, not per chunk) + big (2) */
    CHECK(rep.problems == 1 + 4 + 2 + 2);
    CHECK(rec.count == rep.problems);

    CHECK(count_fails(&rec, ES_FAIL_MANIFEST, "garbage", "") == 1);
    CHECK(count_fails(&rec, ES_FAIL_HASH, snap_a, "dup.txt") == 1);
    CHECK(count_fails(&rec, ES_FAIL_HASH, snap_a, "sub/a.txt") == 1);
    CHECK(count_fails(&rec, ES_FAIL_HASH, snap_b, "dup.txt") == 1);
    CHECK(count_fails(&rec, ES_FAIL_HASH, snap_b, "sub/a.txt") == 1);
    CHECK(count_fails(&rec, ES_FAIL_HASH, snap_a, "zeros.bin") == 1);
    CHECK(count_fails(&rec, ES_FAIL_HASH, snap_b, "zeros.bin") == 1);
    CHECK(count_fails(&rec, ES_FAIL_MISSING, snap_a, "big.bin") == 1);
    CHECK(count_fails(&rec, ES_FAIL_MISSING, snap_b, "big.bin") == 1);
    for (size_t i = 0; i < rec.count && i < VERIFY_MAX_FAILS; ++i)
    {
        if (strcmp(rec.fails[i].path, "big.bin") == 0)
            CHECK_STR_EQ(rec.fails[i].object_id, id_big);
        else if (strcmp(rec.fails[i].path, "zeros.bin") == 0)
            CHECK_STR_EQ(rec.fails[i].object_id, id_zero);
        else if (rec.fails[i].kind == ES_FAIL_HASH)
            CHECK_STR_EQ(rec.fails[i].object_id, id_shared);
    }

    /* without callbacks the counts alone still tell */
    CHECK(es_verify(repo, NULL, NULL, NULL, NULL, &rep) == ES_ERR_CORRUPT);
    CHECK(rep.problems == 1 + 4 + 2 + 2);

    /* cancel stops it */
    volatile int cancel = 1;
    CHECK(es_verify(repo, NULL, NULL, NULL, &cancel, &rep) == ES_ERR_CANCELLED);

    CHECK(es_verify(NULL, NULL, NULL, NULL, NULL, &rep) == ES_ERR_INVALID);
    CHECK(es_verify(src, NULL, NULL, NULL, NULL, &rep) != ES_OK);   /* not a repo */

    remove_tree(root);
}

static void test_es_verify_unsafe_path(void)
{
    const char* root = ES_TEST_DIR "/test_es_verify_unsafe_path";
    const char* repo = ES_TEST_DIR "/test_es_verify_unsafe_path/repo";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(es_local_init(repo) == ES_OK);

    /* a snapshot restore would refuse: verify must say so too */
    es_storage_t s;
    es_manifest_t* man = NULL;
    void* buf = NULL;
    size_t len = 0;
    es_file_entry_t evil = {0};
    evil.rel_path = "../escaped.txt";
    CHECK(es_local_open(repo, &s) == ES_OK);
    CHECK(es_manifest_create("C:/src", MAN_CREATED, &man) == ES_OK);
    CHECK(es_manifest_add_entry(man, &evil) == ES_OK);
    CHECK(es_manifest_serialize(man, &buf, &len) == ES_OK);
    CHECK(s.put_snapshot(s.ctx, "evil", buf, len) == ES_OK);
    es_manifest_free(man);
    free(buf);
    s.close(s.ctx);

    verify_rec rec = {0};
    es_verify_report_t rep;
    CHECK(es_verify(repo, NULL, record_fail, &rec, NULL, &rep) == ES_ERR_CORRUPT);
    CHECK(rep.problems == 1);
    CHECK(count_fails(&rec, ES_FAIL_PATH, "evil", "../escaped.txt") == 1);

    remove_tree(root);
}

static void test_es_restore_invalid(void)
{
    const char* root = ES_TEST_DIR "/test_es_restore_invalid";
    const char* src  = ES_TEST_DIR "/test_es_restore_invalid/src";
    const char* repo = ES_TEST_DIR "/test_es_restore_invalid/repo";
    const char* out  = ES_TEST_DIR "/test_es_restore_invalid/out";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_backup_source(src));
    CHECK(es_local_init(repo) == ES_OK);

    char snap[32] = {0};
    CHECK(es_backup(repo, src, NULL, NULL, NULL, snap, 0, NULL) == ES_OK);

    CHECK(es_restore(NULL, snap, out, NULL, NULL, NULL, NULL, NULL) == ES_ERR_INVALID);
    CHECK(es_restore(repo, NULL, out, NULL, NULL, NULL, NULL, NULL) == ES_ERR_INVALID);
    CHECK(es_restore(repo, snap, NULL, NULL, NULL, NULL, NULL, NULL) == ES_ERR_INVALID);
    es_restore_opts_t negative = { -1 };
    CHECK(es_restore(repo, snap, out, NULL, NULL, NULL, NULL, &negative) == ES_ERR_INVALID);

    /* bad and unknown snapshot ids */
    CHECK(es_restore(repo, "../snap", out, NULL, NULL, NULL, NULL, NULL) == ES_ERR_INVALID);
    CHECK(es_restore(repo, "20000101T000000Z", out, NULL, NULL, NULL, NULL, NULL) == ES_ERR_NOT_FOUND);

    /* target inside the repo, or a file */
    CHECK(es_restore(repo, snap, ES_TEST_DIR "/test_es_restore_invalid/repo/out",
        NULL, NULL, NULL, NULL, NULL) == ES_ERR_INVALID);
    CHECK(es_restore(repo, snap, ES_TEST_DIR "/test_es_restore_invalid/src/b.txt",
        NULL, NULL, NULL, NULL, NULL) == ES_ERR_INVALID);

    /* not a repository */
    CHECK(es_restore(src, snap, out, NULL, NULL, NULL, NULL, NULL) != ES_OK);
    CHECK(!path_exists(out, ""));

    remove_tree(root);
}

static int get_mtime(const char* root, const char* rel, FILETIME* out)
{
    char* path = NULL;
    wchar_t* w = NULL;
    WIN32_FILE_ATTRIBUTE_DATA fa = {0};
    int ok = es_path_join(root, rel, &path) == ES_OK
          && es_utf8_to_wide(path, &w) == ES_OK
          && GetFileAttributesExW(w, GetFileExInfoStandard, &fa);
    if (ok)
        *out = fa.ftLastWriteTime;
    free(w);
    free(path);
    return ok;
}

/* Replaces the file's bytes with data, then sets its mtime to *mtime. Same
   size + same mtime is exactly what fast mode can't tell apart. */
static int write_with_mtime(const char* root, const char* rel, const char* data, const FILETIME* mtime)
{
    char* path = NULL;
    wchar_t* w = NULL;
    int ok = es_path_join(root, rel, &path) == ES_OK
          && es_utf8_to_wide(path, &w) == ES_OK;
    free(path);
    if (!ok)
    {
        free(w);
        return 0;
    }

    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE)
        return 0;

    DWORD n = (DWORD)strlen(data), written = 0;
    ok = WriteFile(h, data, n, &written, NULL) && written == n
      && SetFileTime(h, NULL, NULL, mtime);  /* after the write, or the write bumps it */
    CloseHandle(h);
    return ok;
}

static int rename_file(const char* root, const char* from, const char* to)
{
    char *pf = NULL, *pt = NULL;
    wchar_t *wf = NULL, *wt = NULL;
    int ok = es_path_join(root, from, &pf) == ES_OK
          && es_path_join(root, to, &pt) == ES_OK
          && es_utf8_to_wide(pf, &wf) == ES_OK
          && es_utf8_to_wide(pt, &wt) == ES_OK
          && MoveFileExW(wf, wt, 0);
    free(wf);
    free(wt);
    free(pf);
    free(pt);
    return ok;
}

/* Distinct chunks: x5, x3, x9, x6, x4 and 3 from big.bin = 8. */
#define INC_OBJECTS 8

static int make_incremental_source(const char* src)
{
    char* big = NULL;
    int ok = make_dir(src, "")
          && make_dir(src, "sub")
          && make_file(src, "keep.txt", 5)
          && make_file(src, "edit.txt", 3)
          && make_file(src, "del.txt", 9)
          && make_file(src, "sub/ren.txt", 6)
          && make_file(src, "trick.txt", 4)
          && es_path_join(src, "big.bin", &big) == ES_OK
          && make_pattern_file(big, BACKUP_BIG);
    free(big);
    return ok;
}

static void test_es_backup_incremental(void)
{
    const char* root  = ES_TEST_DIR "/test_es_backup_incremental";
    const char* src   = ES_TEST_DIR "/test_es_backup_incremental/src";
    const char* repo  = ES_TEST_DIR "/test_es_backup_incremental/repo";
    const char* out_a = ES_TEST_DIR "/test_es_backup_incremental/out_a";
    const char* out_a2 = ES_TEST_DIR "/test_es_backup_incremental/out_a2";
    const char* out_b = ES_TEST_DIR "/test_es_backup_incremental/out_b";
    const char* out_c = ES_TEST_DIR "/test_es_backup_incremental/out_c";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_incremental_source(src));
    CHECK(es_local_init(repo) == ES_OK);

    /* snapshot A, and a restore of it taken before anything changes */
    char id_a[32] = {0}, id_b[32] = {0}, id_c[32] = {0};
    CHECK(es_backup(repo, src, NULL, NULL, NULL, id_a, 0, NULL) == ES_OK);
    CHECK(count_files(repo, "objects") == INC_OBJECTS);
    CHECK(es_restore(repo, id_a, out_a, NULL, NULL, NULL, NULL, NULL) == ES_OK);
    CHECK(trees_equal(src, out_a));

    /* edit (new size), delete, rename, add a dir + file, and the trick file:
       new bytes, same size, old mtime */
    FILETIME trick_mtime;
    CHECK(get_mtime(src, "trick.txt", &trick_mtime));
    CHECK(make_file(src, "edit.txt", 7));
    CHECK(delete_file(src, "del.txt"));
    CHECK(rename_file(src, "sub/ren.txt", "sub/renamed.txt"));
    CHECK(make_dir(src, "newdir"));
    CHECK(make_file(src, "newdir/added.txt", 2));
    CHECK(write_with_mtime(src, "trick.txt", "yyyy", &trick_mtime));

    /* snapshot B (fast mode): only x7 and x2 are new. The rename re-reads but
       dedups to x6; trick.txt is never opened, so "yyyy" is not stored. */
    Sleep(1100);
    progress_rec rec = {0};
    CHECK(es_backup(repo, src, record_progress, &rec, NULL, id_b, 0, NULL) == ES_OK);
    CHECK(strcmp(id_a, id_b) < 0);
    CHECK(count_files(repo, "objects") == INC_OBJECTS + 2);
    CHECK(rec.last_done == rec.last_total);  /* skipped files count once, not twice */

    CHECK(es_restore(repo, id_b, out_b, NULL, NULL, NULL, NULL, NULL) == ES_OK);
    CHECK(file_equals(out_b, "trick.txt", "xxxx", 4));
    CHECK(file_equals(out_b, "sub/renamed.txt", "xxxxxx", 6));
    CHECK(!path_exists(out_b, "del.txt"));
    CHECK(!path_exists(out_b, "sub/ren.txt"));

    /* snapshot C with verify: everything is re-read, so "yyyy" is caught */
    Sleep(1100);
    CHECK(es_backup(repo, src, NULL, NULL, NULL, id_c, 1, NULL) == ES_OK);
    CHECK(count_files(repo, "objects") == INC_OBJECTS + 3);
    CHECK(es_restore(repo, id_c, out_c, NULL, NULL, NULL, NULL, NULL) == ES_OK);
    CHECK(trees_equal(src, out_c));

    /* with trick.txt put back, B matches the source exactly */
    CHECK(write_with_mtime(src, "trick.txt", "xxxx", &trick_mtime));
    CHECK(trees_equal(src, out_b));

    /* A is untouched by the later snapshots */
    CHECK(es_restore(repo, id_a, out_a2, NULL, NULL, NULL, NULL, NULL) == ES_OK);
    CHECK(trees_equal(out_a, out_a2));

    remove_tree(root);
}

/* Fast mode keys on the absolute source: another spelling of the same folder
   still reuses the previous manifest, a different folder never does. */
static void test_es_backup_incremental_source(void)
{
    const char* root = ES_TEST_DIR "/test_es_backup_inc_src";
    const char* src  = ES_TEST_DIR "/test_es_backup_inc_src/src";
    const char* src2 = ES_TEST_DIR "/test_es_backup_inc_src/src2";
    const char* repo = ES_TEST_DIR "/test_es_backup_inc_src/repo";

    remove_tree(root);
    CHECK(make_dir(ES_TEST_DIR, ""));
    CHECK(make_dir(root, ""));
    CHECK(make_dir(src, ""));
    CHECK(make_file(src, "trick.txt", 4));
    CHECK(es_local_init(repo) == ES_OK);

    char id[32] = {0};
    CHECK(es_backup(repo, src, NULL, NULL, NULL, id, 0, NULL) == ES_OK);
    CHECK(count_files(repo, "objects") == 1);

    FILETIME mtime;
    CHECK(get_mtime(src, "trick.txt", &mtime));
    CHECK(write_with_mtime(src, "trick.txt", "yyyy", &mtime));

    /* same folder, other spelling: fast mode, "yyyy" not read */
    Sleep(1100);
    CHECK(es_backup(repo, ES_TEST_DIR "/test_es_backup_inc_src/./src/",
        NULL, NULL, NULL, id, 0, NULL) == ES_OK);
    CHECK(count_files(repo, "objects") == 1);

    /* different folder, same rel path + size + mtime: must be read */
    CHECK(make_dir(src2, ""));
    CHECK(write_with_mtime(src2, "trick.txt", "zzzz", &mtime));
    Sleep(1100);
    CHECK(es_backup(repo, src2, NULL, NULL, NULL, id, 0, NULL) == ES_OK);
    CHECK(count_files(repo, "objects") == 2);

    remove_tree(root);
}

static void test_validate_rel_path(void)
{
    CHECK(es_validate_rel_path(NULL) == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("/a") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("a/../b") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("..") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("a//b") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("a/") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("C:/x") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("a\\b") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("./a") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path(".") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("../a") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("a/..") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("a/.") == ES_ERR_INVALID);
    CHECK(es_validate_rel_path("a/./b") == ES_ERR_INVALID);

    CHECK(es_validate_rel_path("a") == ES_OK);
    CHECK(es_validate_rel_path(".gitignore") == ES_OK);
    CHECK(es_validate_rel_path("a/.config/b") == ES_OK);
    CHECK(es_validate_rel_path("..a/b..") == ES_OK);
    CHECK(es_validate_rel_path("a b/c.txt") == ES_OK);
    CHECK(es_validate_rel_path("日本/x") == ES_OK);
}

int main(int argc, char** argv)
{
#ifdef ES_CRT_DEBUG
    /* Send CRT reports (leaks, heap corruption, abort) to stderr instead of
       a message box, so ctest never hangs waiting for someone to click OK. */
    _CrtSetReportMode(_CRT_WARN,   _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_WARN,   _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR,  _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR,  _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);

    /* To find where block {N} from a leak report was allocated, uncomment
       and run under the debugger: it breaks on that malloc. */
    /* _CrtSetBreakAlloc(N); */
#endif
#ifndef ES_LEAK_CHECK
    printf("note: leak check disabled (ASan build or non-MSVC/Debug)\n");
#endif

    Test tests[] = {
        TEST(test_strerr),
        TEST(test_es_str_list_init),
        TEST(test_es_str_list_push_basic),
        TEST(test_es_str_list_push_copies),
        TEST(test_es_str_list_growth),
        TEST(test_es_str_list_many),
        TEST(test_es_str_list_invalid),
        TEST(test_es_str_list_free),
        TEST(test_es_str_list_empty_string),
        TEST(test_es_utf8_to_wide),
        TEST(test_es_wide_to_utf8),
        TEST(test_es_utf8_to_wide_to_utf8),
        TEST(test_es_path_join),
        TEST(test_es_path_full),
        TEST(test_es_hex),
        TEST(test_es_file_list_init),
        TEST(test_es_file_list_push),
        TEST(test_es_file_list_free),
        TEST(test_es_scan),
        TEST(test_es_hash),
        TEST(test_es_chunk_file),
        TEST(test_es_local_init),
        TEST(test_es_local_open),
        TEST(test_es_local_open_cleans_tmp),
        TEST(test_es_local_has_object),
        TEST(test_es_local_put_object),
        TEST(test_es_local_get_object),
        TEST(test_es_local_snapshots),
        TEST(test_es_manifest_create),
        TEST(test_es_manifest_add_entry),
        TEST(test_es_manifest_add_chunk),
        TEST(test_es_manifest_serialize),
        TEST(test_manifest_parse),
        TEST(test_es_manifest_roundtrip),
        TEST(test_es_manifest_parse_corrupt),
        TEST(test_es_manifest_parse_flip),
        TEST(test_nested_source_repo),
        TEST(test_es_backup),
        TEST(test_es_backup_cancel),
        TEST(test_es_backup_invalid),
        TEST(test_validate_rel_path),
        TEST(test_es_restore),
        TEST(test_es_restore_corrupt),
        TEST(test_es_restore_two_damaged),
        TEST(test_es_restore_traversal),
        TEST(test_es_restore_cancel),
        TEST(test_es_backup_killed_keeps_old),
        TEST(test_es_backup_corrupt_prev),
        TEST(test_es_verify),
        TEST(test_es_verify_unsafe_path),
        TEST(test_es_restore_invalid),
        TEST(test_es_backup_incremental),
        TEST(test_es_backup_incremental_source),
    };
    /* No argument: run every test. One argument: run only the test with that
       name (ctest registers each test this way, see CMakeLists.txt). */
    const char* only = argc > 1 ? argv[1] : NULL;
    int ran = 0;
    size_t len = sizeof(tests) / sizeof(tests[0]);
    for (size_t i = 0; i < len; ++i)
    {
        if (only && strcmp(only, tests[i].name) != 0)
            continue;
        printf("TEST %s\n", tests[i].name);
        ran++;
#ifdef ES_LEAK_CHECK
        _CrtMemState mem_before, mem_after, mem_diff;
        _CrtMemCheckpoint(&mem_before);
#endif

        tests[i].func();

#ifdef ES_LEAK_CHECK
        /* Anything still allocated that wasn't before this test is a leak. */
        _CrtMemCheckpoint(&mem_after);
        if (_CrtMemDifference(&mem_diff, &mem_before, &mem_after))
        {
            fprintf(stderr, "MEMORY LEAK in %s:\n", tests[i].name);
            _CrtMemDumpAllObjectsSince(&mem_before);
            g_failures++;
        }
#endif
    }

    return g_failures ? 1 : 0;
}