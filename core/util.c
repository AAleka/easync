#include <string.h>
#include <stdlib.h>

#define WIN32_LEAN_AND_MEAN 1
#include <windows.h>
#include <sysinfoapi.h>

#include <easync/easync.h>
#include "util.h"
#include "hash.h"

char* es_strdup(const char* s)
{
    if (!s)
        return NULL;

    size_t len = strlen(s);

    char* copy;
    if ((copy = malloc(len + 1)) == NULL)
    {
        return NULL;
    }

    memcpy(copy, s, len + 1);

    return copy;
}

void es_str_list_init(es_str_list_t* list)
{
    if (!list)
        return;

    memset(list, 0, sizeof(*list));
}

int es_str_list_push(es_str_list_t* list, const char *s)
{
    if (!list || !s)
        return ES_ERR_INVALID;

    if (list->count == list->capacity)
    {
        size_t temp_capacity = list->capacity ? list->capacity * 2 : 8;

        char** temp_items = realloc(list->items, temp_capacity * sizeof(*list->items));
        if (!temp_items)
            return ES_ERR_NOMEM;
        
        list->items = temp_items;
        list->capacity = temp_capacity;
    }

    char* str_copy = es_strdup(s);
    if (!str_copy)
        return ES_ERR_NOMEM;
    
    list->items[list->count++] = str_copy;

    return ES_OK;
}

void es_str_list_free(es_str_list_t* list)
{
    if (!list)
        return;
    
    for (size_t i = 0; i < list->count; ++i)
        free(list->items[i]);
    
    free(list->items);
    memset(list, 0, sizeof(*list));
}

int es_utf8_to_wide(const char* s, wchar_t** out)
{
    if (!s || !out)
        return ES_ERR_INVALID;

    int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);  // just get len
    if (len == 0)
        return ES_ERR_INVALID;

    wchar_t* buf;
    if ((buf = malloc(len * sizeof(wchar_t))) == NULL)
        return ES_ERR_NOMEM;

    int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, buf, len);  // actually convert
    if (written == 0)
    {
        free(buf);
        return ES_ERR_INVALID;
    }

    *out = buf;

    return ES_OK;
}

int es_wide_to_utf8(const wchar_t* s, char** out)
{
    if (!s || !out)
        return ES_ERR_INVALID;
    
    int len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, NULL, 0, NULL, NULL);
    if (len == 0)
        return ES_ERR_INVALID;
    
    char* buf;
    if ((buf = malloc(len)) == NULL)
        return ES_ERR_NOMEM;
    
    int written = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, buf, len, NULL, NULL);
    if (written == 0)
    {
        free(buf);
        return ES_ERR_INVALID;
    }

    *out = buf;

    return ES_OK;
}

int es_path_join(const char* a, const char* b, char** out)
{
    if (!a || !b || !out)
        return ES_ERR_INVALID;
    
    size_t len_a = strlen(a), len_b = strlen(b);
    if (len_a == 0 && len_b == 0)
        return ES_ERR_INVALID;
    
    int need_sep = len_a > 0
            && len_b > 0
            && a[len_a - 1] != '/'
            && a[len_a - 1] != '\\';

    char* buf;
    if ((buf = malloc(len_a + need_sep + len_b + 1)) == NULL)
        return ES_ERR_NOMEM;
    
    memcpy(buf + 0, a, len_a);
    if (need_sep)
        buf[len_a] = '/';
    memcpy(buf + len_a + need_sep, b, len_b);
    buf[len_a + need_sep + len_b] = '\0';

    *out = buf;

    return ES_OK;
}

void es_hex(const uint8_t* bytes, size_t n, char* out)
{
    if (!bytes || !out)
        return;
    
    static const char digits[] = "0123456789abcdef";

    for (size_t i = 0; i < n; ++i)
    {
        out[2*i]     = digits[ bytes[i] >> 4 ];
        out[2*i + 1] = digits[ bytes[i] & 0x0F ];
    }
    out[2*n] = '\0';
}

int es_map_win_error(unsigned long err)
{
    switch (err)
    {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return ES_ERR_NOT_FOUND;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return ES_ERR_NOMEM;
    case ERROR_INVALID_NAME:
    case ERROR_DIRECTORY:
    case ERROR_INVALID_PARAMETER:
        return ES_ERR_INVALID;
    default:
        return ES_ERR_IO;       /* access denied, sharing violation, disk errors, ... */
    }
}

int es_validate_object_id(const char* id)
{
    if (!id || strlen(id) != ES_HASH_HEX_LEN)
        return ES_ERR_INVALID;
    
    while (*id != '\0')
    {
        if (!((*id >= '0' && *id <= '9') ||
            (*id >= 'a' && *id <= 'f')))
            return ES_ERR_INVALID;
        id++;
    }

    return ES_OK;
}

int es_validate_snapshot_id(const char* id)
{
    if (!id || strlen(id) > 32 || strlen(id) < 1)
        return ES_ERR_INVALID;
    
    while (*id != '\0')
    {
        if (!((*id >= '0' && *id <= '9') ||
            (*id >= 'a' && *id <= 'z') ||
            (*id >= 'A' && *id <= 'Z')))
            return ES_ERR_INVALID;

        id++;
    }

    return ES_OK;
}

int es_path_is_inside(const char* child, const char* parent, int* inside)
{
    if (!child || !parent || !inside)
        return ES_ERR_INVALID;

    *inside = 1;

    int rc = ES_OK;
    wchar_t *child_w = NULL, *parent_w = NULL;
    wchar_t child_w_full[MAX_PATH], parent_w_full[MAX_PATH];
    DWORD len = 0;

    rc = es_utf8_to_wide(child, &child_w);
    if (rc != ES_OK)
        goto cleanup;

    rc = es_utf8_to_wide(parent, &parent_w);
    if (rc != ES_OK)
        goto cleanup;

    len = GetFullPathNameW(child_w, MAX_PATH, child_w_full, NULL);
    if (len == 0)
    {
        rc = es_map_win_error(GetLastError());
        goto cleanup;
    }

    if (len >= MAX_PATH)
    {
        rc = ES_ERR_INVALID;
        goto cleanup;
    }

    len = GetFullPathNameW(parent_w, MAX_PATH, parent_w_full, NULL);
    if (len == 0)
    {
        rc = es_map_win_error(GetLastError());
        goto cleanup;
    }

    if (len >= MAX_PATH)
    {
        rc = ES_ERR_INVALID;
        goto cleanup;
    }

    size_t parent_len = wcslen(parent_w_full);
    if (parent_w_full[parent_len-1] == '\\')
    {
        parent_w_full[parent_len-1] = '\0';
        parent_len--;
    }

    if (_wcsnicmp(child_w_full, parent_w_full, parent_len) == 0 && 
        (child_w_full[parent_len] == '\\' ||
        child_w_full[parent_len] == '\0'))
        goto cleanup;

    *inside = 0;

cleanup:
    free(child_w);
    free(parent_w);

    return rc;
}

/* Absolute form of path, '/' separators, no trailing '/' (except a drive root
   like "C:/"). "src", "src/" and "D:\x\src" all give the same string. */
int es_path_full(const char* path, char** out)
{
    if (!path || !*path || !out)
        return ES_ERR_INVALID;

    *out = NULL;

    int rc = ES_OK;
    wchar_t *path_w = NULL, *full_w = NULL;

    rc = es_utf8_to_wide(path, &path_w);
    if (rc != ES_OK)
        goto cleanup;

    /* first call returns the needed size incl. the terminator */
    DWORD need = GetFullPathNameW(path_w, 0, NULL, NULL);
    if (need == 0)
    {
        rc = es_map_win_error(GetLastError());
        goto cleanup;
    }

    full_w = malloc(need * sizeof(wchar_t));
    if (!full_w)
    {
        rc = ES_ERR_NOMEM;
        goto cleanup;
    }

    DWORD len = GetFullPathNameW(path_w, need, full_w, NULL);
    if (len == 0 || len >= need)
    {
        rc = (len == 0) ? es_map_win_error(GetLastError()) : ES_ERR_IO;
        goto cleanup;
    }

    if (len > 3 && (full_w[len - 1] == L'\\' || full_w[len - 1] == L'/'))
        full_w[--len] = L'\0';

    rc = es_wide_to_utf8(full_w, out);
    if (rc != ES_OK)
        goto cleanup;

    for (char* p = *out; *p; ++p)
        if (*p == '\\')
            *p = '/';

cleanup:
    free(path_w);
    free(full_w);

    return rc;
}

int es_validate_rel_path(const char* p)
{
    if (!p)
        return ES_ERR_INVALID;

    size_t len = strlen(p);

    if (p[0] == '\0')
        return ES_ERR_INVALID;

    if (p[0] == '/')
        return ES_ERR_INVALID;

    /* only a whole "." or ".." component is bad, ".gitignore" is a normal file */
    if (strcmp(p, ".") == 0 || strcmp(p, "..") == 0 ||
        strncmp(p, "./", 2) == 0 || strncmp(p, "../", 3) == 0)
        return ES_ERR_INVALID;

    if (p[len - 1] == '/')
        return ES_ERR_INVALID;

    if (strchr(p, ':') || strchr(p, '\\'))
        return ES_ERR_INVALID;

    if (strstr(p, "//") || strstr(p, "/../") || strstr(p, "/./"))
        return ES_ERR_INVALID;

    if (len >= 3 && strcmp(p + len - 3, "/..") == 0)
        return ES_ERR_INVALID;

    if (len >= 2 && strcmp(p + len - 2, "/.") == 0)
        return ES_ERR_INVALID;

    return ES_OK;
}

int es_create_dir(const char* path)
{
    if (!path)
        return ES_ERR_INVALID;
    
    wchar_t* path_wide = NULL;
    int rc = ES_OK;

    rc = es_utf8_to_wide(path, &path_wide);
    if (rc != ES_OK)
        return rc;
    
    if (!CreateDirectoryW(path_wide, NULL))
    {
        DWORD err = GetLastError();
        if (err != ERROR_ALREADY_EXISTS)
        {
            rc = es_map_win_error(err);
            goto cleanup;
        }
    }

cleanup:
    free(path_wide);

    return rc;
}