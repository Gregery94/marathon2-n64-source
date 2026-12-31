/* opendir/readdir/closedir over libdragon's directory API. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <dir.h>                 /* libdragon: dir_t, dir_findfirst/next, its own DT_REG/DT_DIR */
static const int LD_DT_REG = DT_REG, LD_DT_DIR = DT_DIR;
#undef DT_REG
#undef DT_DIR
#include "dirent.h"              /* ours (include/), POSIX values */

struct N64_DIR {
    char *path;
    dir_t it;
    int started, done;
    struct dirent ent;
};

DIR *opendir(const char *path)
{
    if (!path) { errno = ENOENT; return NULL; }
    DIR *d = calloc(1, sizeof *d);
    if (!d) { errno = ENOMEM; return NULL; }
    d->path = strdup(path);
    /* Probe now so a missing directory fails here, as POSIX expects. */
    int r = dir_findfirst(d->path, &d->it);
    if (r < -1) { free(d->path); free(d); return NULL; }   /* errno set by libdragon */
    d->started = 1;
    d->done = (r == -1);
    d->ent.d_ino = 1;
    d->ent.d_type = 0xFF;    /* marks "entry in d->it not consumed yet" */
    return d;
}

struct dirent *readdir(DIR *d)
{
    if (!d || d->done) return NULL;
    if (d->ent.d_type != 0xFF) {             /* advance past the entry already returned */
        if (dir_findnext(d->path, &d->it) < 0) { d->done = 1; return NULL; }
    }
    strncpy(d->ent.d_name, d->it.d_name, sizeof d->ent.d_name - 1);
    d->ent.d_name[sizeof d->ent.d_name - 1] = 0;
    d->ent.d_type = d->it.d_type == LD_DT_DIR ? DT_DIR : d->it.d_type == LD_DT_REG ? DT_REG : DT_UNKNOWN;
    d->ent.d_ino++;
    return &d->ent;
}

int readdir_r(DIR *d, struct dirent *entry, struct dirent **result)
{
    struct dirent *e = readdir(d);
    if (e && entry) { *entry = *e; *result = entry; } else *result = NULL;
    return 0;
}

void rewinddir(DIR *d)
{
    if (!d) return;
    int r = dir_findfirst(d->path, &d->it);
    d->done = (r < 0);
    d->ent.d_type = 0xFF;
}

int closedir(DIR *d)
{
    if (!d) { errno = EBADF; return -1; }
    free(d->path);
    free(d);
    return 0;
}
