/* Free-space query for the N64 build: not available, so statvfs always fails. */
#ifndef ALEPHONE_N64_SYS_STATVFS_H
#define ALEPHONE_N64_SYS_STATVFS_H
#include <errno.h>
#include <sys/types.h>   /* fsblkcnt_t, fsfilcnt_t */
#ifdef __cplusplus
extern "C" {
#endif
struct statvfs {
    unsigned long f_bsize, f_frsize;
    fsblkcnt_t f_blocks, f_bfree, f_bavail;
    fsfilcnt_t f_files, f_ffree, f_favail;
    unsigned long f_fsid, f_flag, f_namemax;
};
static inline int statvfs(const char *path, struct statvfs *buf) { (void)path; (void)buf; errno = ENOSYS; return -1; }
#ifdef __cplusplus
}
#endif
#endif
