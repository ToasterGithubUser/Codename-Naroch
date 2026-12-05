#ifndef _TIME_H
#define _TIME_H 1

#include <stdint.h>

/* Monotonic and wall-clock timespec declarations. */
typedef int32_t time_t;

struct timespec {
    time_t tv_sec;
    int32_t tv_nsec;
};

#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1

#ifdef __cplusplus
extern "C" {
#endif

int clock_gettime(int clock_id, struct timespec* time);
int nanosleep(const struct timespec* request, struct timespec* remaining);

#ifdef __cplusplus
}
#endif

#endif
