/*
 * POSIX directory reading for the N64 build, on top of libdragon's
 * dir_findfirst / dir_findnext (see src/dirent_n64.c). newlib ships no
 * dirent support for this target; Boost.Filesystem needs it.
 */
#ifndef ALEPHONE_N64_DIRENT_H
#define ALEPHONE_N64_DIRENT_H
#include <sys/types.h>
#ifdef __cplusplus
extern "C" {
#endif
#define DT_UNKNOWN 0
#define DT_FIFO    1
#define DT_CHR     2
#define DT_DIR     4
#define DT_BLK     6
#define DT_REG     8
#define DT_LNK     10
#define DT_SOCK    12
#define _DIRENT_HAVE_D_TYPE 1

struct dirent {
    ino_t d_ino;
    unsigned char d_type;
    char d_name[256];
};
typedef struct N64_DIR DIR;

DIR *opendir(const char *path);
struct dirent *readdir(DIR *d);
int readdir_r(DIR *d, struct dirent *entry, struct dirent **result);
void rewinddir(DIR *d);
int closedir(DIR *d);
#ifdef __cplusplus
}
#endif
#endif
