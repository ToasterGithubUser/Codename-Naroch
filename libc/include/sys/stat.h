#ifndef _SYS_STAT_H
#define _SYS_STAT_H 1

#include <sys/types.h>

/* Filesystem metadata and file-type/permission predicates. */
struct stat {
    dev_t st_dev;
    ino_t st_ino;
    mode_t st_mode;
    uint32_t st_nlink;
    uint32_t st_uid;
    uint32_t st_gid;
    dev_t st_rdev;
    off_t st_size;
    int32_t st_blksize;
    int32_t st_blocks;
    int32_t st_atime;
    int32_t st_mtime;
    int32_t st_ctime;
};

#define S_IFMT 0170000
#define S_IFREG 0100000
#define S_IFDIR 0040000
#define S_IFCHR 0020000
#define S_IRUSR 0000400
#define S_IWUSR 0000200
#define S_IXUSR 0000100
#define S_IRGRP 0000040
#define S_IWGRP 0000020
#define S_IXGRP 0000010
#define S_IROTH 0000004
#define S_IWOTH 0000002
#define S_IXOTH 0000001
#define S_ISREG(mode) (((mode) & S_IFMT) == S_IFREG)
#define S_ISDIR(mode) (((mode) & S_IFMT) == S_IFDIR)
#define S_ISCHR(mode) (((mode) & S_IFMT) == S_IFCHR)

#ifdef __cplusplus
extern "C" {
#endif

int stat(const char* path, struct stat* buffer);
int fstat(int file_descriptor, struct stat* buffer);

#ifdef __cplusplus
}
#endif

#endif
