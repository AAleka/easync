#ifndef BENCH_H
#define BENCH_H

/* Generates random data under workdir/src, then times hashing, a full backup,
   an unchanged backup (fast and --verify) and a restore. workdir must not
   exist or be empty; it is deleted afterwards unless keep is set. */
int cmd_bench(const char* workdir, int small, int keep);

#endif
