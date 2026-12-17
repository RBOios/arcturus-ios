#pragma once
#include "emu.h"

/* Game data source: folder or zip (read-only, never extracted) + writable overlay in save_dir/files */
typedef struct VFile VFile;

int    vfs_init(const char *source, char *err, int errlen);
int    vfs_stat(const char *rel, u32 *size);          /* 0 none, 1 file, 2 directory */
VFile *vfs_open(const char *rel);                     /* read handle (overlay first), NULL if missing */
u32    vfs_size(VFile *f);
u32    vfs_read(VFile *f, u32 pos, void *dst, u32 n); /* thread safe */
void   vfs_close(VFile *f);
int    vfs_write_at(const char *rel, u32 pos, const u8 *data, u32 n, int truncate_first);
int    vfs_set_size(const char *rel, u32 size);
int    vfs_remove(const char *rel);
int    vfs_notfound_first(const char *rel);   /* 1 the first time a missing path is reported (log dedup) */
int    vfs_stream(const char *rel, int (*sink)(void *ud, const u8 *d, int n), void *ud);   /* sink returns 0 to stop */
extern const char *const vfs_exe_names[];
int    vfs_load(const char *rel, u8 **data, u32 *size);
void   vfs_normalize(const char *guest, char *rel, int rellen);
int    vfs_list(const char *pattern, int idx, char *name, int namelen, u32 *size, int *isdir);
extern volatile int vfs_index_progress;               /* 0..100 while indexing a compressed zip, -1 idle */

int    vfs_need_index(void);                            /* number of big compressed files without an index */
int    vfs_build_indexes(void);
