#ifndef MANIFEST_H
#define MANIFEST_H

/*
easync-manifest 1\n
source <rest of line>\n
created <16 chars>\n
dir <size> <mtime> <path>\n
file <size> <mtime> <chunk_count> <path>\n
chunk <64 hex>\n
end <entry_count>\n
*/

#include "scanner.h"
#include "hash.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
* uint64_t size;
* uint64_t mtime;
* int      is_dir;
* char*    rel_path;
*/
typedef struct es_manifest_entry {
    es_file_entry_t info;
    size_t          chunk_count;
    size_t          chunk_capacity;
    char            (*ids)[ES_HASH_HEX_LEN + 1];
} es_manifest_entry_t;

/*
* size_t               count;
* size_t               capacity;
* es_manifest_entry_t* items;
* char*                source;
* char                 created[17];
*/
typedef struct es_manifest {
    size_t               count;
    size_t               capacity;
    es_manifest_entry_t* items;
    char*                source;
    char                 created[17];
} es_manifest_t;

int es_manifest_create(const char* source, const char* created, es_manifest_t** out);
int es_manifest_add_entry(es_manifest_t* man, const es_file_entry_t* info);
int es_manifest_add_chunk(es_manifest_t* man, const char* id);
int es_manifest_parse(const void* data, const size_t size, es_manifest_t** out);
int es_manifest_serialize(const es_manifest_t* man, void** data, size_t* size);
void es_manifest_free(es_manifest_t* man);

#ifdef __cplusplus
}
#endif

#endif