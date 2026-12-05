#ifndef _ERRNO_H
#define _ERRNO_H 1

/* Process-local errno variable and the libc errno constants. */
#ifdef __cplusplus
extern "C" {
#endif

extern int errno;

#ifdef __cplusplus
}
#endif

#define EPERM 1
#define ENOENT 2
#define ESRCH 3
#define EINTR 4
#define EIO 5
#define ENXIO 6
#define ENODEV 19
#define E2BIG 7
#define ENOEXEC 8
#define ENOSYS 38
#define EBADF 9
#define ECHILD 10
#define EAGAIN 11
#define ENOMEM 12
#define EACCES 13
#define EFAULT 14
#define EBUSY 16
#define EEXIST 17
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define EMFILE 24
#define ENOSPC 28
#define EFBIG 27
#define ESPIPE 29
#define EROFS 30
#define ENOTTY 25
#define EOVERFLOW 75

#endif
