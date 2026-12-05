#ifndef _KERNEL_SYSCALL_H
#define _KERNEL_SYSCALL_H

#include <stdint.h>
#include "build_no.h" 

/* Numeric ABI shared by the kernel's interrupt handler and user libc stubs. */
enum {
    SYSCALL_WRITE = 1,
    SYSCALL_EXIT = 2,
    SYSCALL_READ = 3,
    SYSCALL_OPEN = 4,
    SYSCALL_CLOSE = 5,
    SYSCALL_BRK = 6,
    SYSCALL_LSEEK = 7,
    SYSCALL_SPAWN = 8,
    SYSCALL_WAITPID = 9,
    SYSCALL_GETPID = 10,
    SYSCALL_STAT = 11,
    SYSCALL_FSTAT = 12,
    SYSCALL_GETTIMEOFDAY = 13,
    SYSCALL_NANOSLEEP = 14,
    SYSCALL_CLOCK_GETTIME = 15,
    SYSCALL_VIDEO_INFO = 16,
    SYSCALL_VIDEO_PRESENT = 17,
    SYSCALL_KEY_POLL = 18,
    SYSCALL_KEY_IS_DOWN = 19,
    SYSCALL_VIDEO_PRESENT_RECT = 20,
    SYSCALL_WINDOW_CREATE = 21,
    SYSCALL_WINDOW_DESTROY = 22,
    SYSCALL_WINDOW_PRESENT = 23,
    SYSCALL_WINDOW_POLL_EVENT = 24,
    SYSCALL_VIDEO_FONT = 25,
    SYSCALL_TERMINAL_OUTPUT_READ = 26,
    SYSCALL_SHELL_EXECUTE = 27,
    SYSCALL_WINDOW_PRESENT_RECT = 28,
    SYSCALL_STDOUT = 1,
    SYSCALL_STDERR = 2,
    SYSCALL_MAX_IO = 256
};

/* Open flags understood by the kernel's file-descriptor implementation. */
enum {
    SYSCALL_O_RDONLY = 0,
    SYSCALL_O_WRONLY = 1,
    SYSCALL_O_RDWR = 2,
    SYSCALL_O_ACCMODE = 3,
    SYSCALL_O_CREAT = 0x40,
    SYSCALL_O_TRUNC = 0x200,
    SYSCALL_O_APPEND = 0x400
};

/* Seek origins and fixed upper bounds for the process-spawn argument ABI. */
enum {
    SYSCALL_SEEK_SET = 0,
    SYSCALL_SEEK_CUR = 1,
    SYSCALL_SEEK_END = 2,
    SYSCALL_SPAWN_MAX_ARGS = 16,
    SYSCALL_SPAWN_MAX_ARG_LENGTH = 256
};

/* Route console input and key transitions to the foreground user process. */
int syscall_console_input(char character);
int syscall_keyboard_event(uint16_t key, int pressed, char character);
/* Change the process that receives console input; zero selects the shell. */
void syscall_set_foreground_pid(int pid);
static inline int syscall_return_build_num(void) {
    return KERNEL_BUILD_NUMBER;
}

#endif
