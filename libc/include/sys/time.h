#ifndef _SYS_TIME_H
#define _SYS_TIME_H 1

#include <stdint.h>

/* Wall-clock timeval representation and gettimeofday API. */
struct timeval {
    int32_t tv_sec;
    int32_t tv_usec;
};

struct timezone {
    int32_t tz_minuteswest;
    int32_t tz_dsttime;
};

#ifdef __cplusplus
extern "C" {
#endif

int gettimeofday(struct timeval* time, struct timezone* timezone);

#ifdef __cplusplus
}
#endif

#endif
