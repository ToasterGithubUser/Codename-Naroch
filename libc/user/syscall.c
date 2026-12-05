#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <graphics.h>
#include <input.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <window.h>

/* Fixed syscall numbers and C wrappers for Naroch kernel services. */
#define USER_SYSCALL_WRITE 1
#define USER_SYSCALL_EXIT 2
#define USER_SYSCALL_READ 3
#define USER_SYSCALL_OPEN 4
#define USER_SYSCALL_CLOSE 5
#define USER_SYSCALL_BRK 6
#define USER_SYSCALL_LSEEK 7
#define USER_SYSCALL_SPAWN 8
#define USER_SYSCALL_WAITPID 9
#define USER_SYSCALL_GETPID 10
#define USER_SYSCALL_STAT 11
#define USER_SYSCALL_FSTAT 12
#define USER_SYSCALL_GETTIMEOFDAY 13
#define USER_SYSCALL_NANOSLEEP 14
#define USER_SYSCALL_CLOCK_GETTIME 15
#define USER_SYSCALL_VIDEO_INFO 16
#define USER_SYSCALL_VIDEO_PRESENT 17
#define USER_SYSCALL_KEY_POLL 18
#define USER_SYSCALL_KEY_IS_DOWN 19
#define USER_SYSCALL_VIDEO_PRESENT_RECT 20
#define USER_SYSCALL_WINDOW_CREATE 21
#define USER_SYSCALL_WINDOW_DESTROY 22
#define USER_SYSCALL_WINDOW_PRESENT 23
#define USER_SYSCALL_WINDOW_POLL_EVENT 24
#define USER_SYSCALL_VIDEO_FONT 25
#define USER_SYSCALL_TERMINAL_OUTPUT_READ 26
#define USER_SYSCALL_SHELL_EXECUTE 27
#define USER_SYSCALL_WINDOW_PRESENT_RECT 28
#define USER_SYSCALL_STDOUT 1
#define USER_SYSCALL_MAX_IO 256
#define USER_SYSCALL_MAX_ARGS 16

int errno;

/* Invoke a syscall with up to three register arguments. */
static int invoke_syscall(uint32_t number, uint32_t first,
                          uint32_t second, uint32_t third) {
    int result;
    asm volatile("int $0x80"
                 : "=a"(result)
                 : "0"(number), "b"(first), "c"(second), "d"(third)
                 : "memory", "cc");
    return result;
}

/* The rectangle variant also passes one pointer in esi. */
static int invoke_syscall_four(uint32_t number, uint32_t first,
                               uint32_t second, uint32_t third,
                               uint32_t fourth) {
    int result;
    asm volatile("int $0x80"
                 : "=a"(result)
                 : "0"(number), "b"(first), "c"(second), "d"(third),
                   "S"(fourth)
                 : "memory", "cc");
    return result;
}

/* Negative syscall results become errno and a -1 C return value. */
static int syscall_result(int result) {
    if (result < 0) {
        errno = result == -1 ? EIO : -result;
        return -1;
    }
    return result;
}

/* Fetch the 8x16 font; the kernel requires exactly 4096 bytes. */
int framebuffer_get_font(uint8_t* font, size_t length) {
    if (!font || length != 256U * 16U) {
        errno = EINVAL;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_VIDEO_FONT, (uint32_t)font, 0, 0));
}

/* Create a titled window and copy its title into the kernel request. */
int window_create(const char* title, int32_t x, int32_t y,
                  uint32_t width, uint32_t height, uint32_t* window_id) {
    if (!title || !window_id) {
        errno = EFAULT;
        return -1;
    }
    size_t title_length = strlen(title);
    if (!title_length || title_length >= WINDOW_TITLE_LENGTH) {
        errno = EINVAL;
        return -1;
    }
    window_create_request_t request = {
        .x = x,
        .y = y,
        .width = width,
        .height = height
    };
    memcpy(request.title, title, title_length + 1);
    int result = syscall_result(invoke_syscall(
        USER_SYSCALL_WINDOW_CREATE, (uint32_t)&request,
        (uint32_t)window_id, 0));
    return result;
}

int window_destroy(uint32_t window_id) {
    return syscall_result(invoke_syscall(
        USER_SYSCALL_WINDOW_DESTROY, window_id, 0, 0));
}

int window_present(uint32_t window_id, const void* pixels, size_t length) {
    if (!pixels) {
        errno = EFAULT;
        return -1;
    }
    if (length > UINT32_MAX) {
        errno = EINVAL;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_WINDOW_PRESENT, window_id,
        (uint32_t)pixels, (uint32_t)length));
}

int window_present_rect(uint32_t window_id, const void* pixels, size_t length,
                        uint32_t x, uint32_t y,
                        uint32_t width, uint32_t height) {
    if (!pixels) {
        errno = EFAULT;
        return -1;
    }
    struct framebuffer_rect rectangle = {x, y, width, height};
    return syscall_result(invoke_syscall_four(
        USER_SYSCALL_WINDOW_PRESENT_RECT, window_id, (uint32_t)pixels,
        (uint32_t)length, (uint32_t)&rectangle));
}

int window_poll_event(window_event_t* event) {
    if (!event) {
        errno = EFAULT;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_WINDOW_POLL_EVENT, (uint32_t)event, 0, 0));
}

int window_terminal_output_read(void* buffer, size_t length) {
    if ((!buffer && length) || length > USER_SYSCALL_MAX_IO) {
        errno = EINVAL;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_TERMINAL_OUTPUT_READ, (uint32_t)buffer,
        (uint32_t)length, 0));
}

int window_shell_execute(const char* command) {
    if (!command) {
        errno = EFAULT;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_SHELL_EXECUTE, (uint32_t)command, 0, 0));
}

/* Read up to count bytes in chunks limited by the kernel I/O ABI. */
ssize_t read(int file_descriptor, void* buffer, size_t count) {
    if (!count) {
        return 0;
    }
    if (!buffer) {
        errno = EFAULT;
        return -1;
    }

    unsigned char* bytes = (unsigned char*)buffer;
    size_t written = 0;
    while (written < count) {
        size_t chunk = count - written;
        if (chunk > USER_SYSCALL_MAX_IO) {
            chunk = USER_SYSCALL_MAX_IO;
        }
        int result = invoke_syscall(USER_SYSCALL_READ,
                                    (uint32_t)file_descriptor,
                                    (uint32_t)(bytes + written),
                                    (uint32_t)chunk);
        if (result <= 0) {
            return written ? (ssize_t)written : syscall_result(result);
        }
        written += (size_t)result;
        if ((size_t)result < chunk) {
            break;
        }
    }
    return (ssize_t)written;
}

/* Write in bounded chunks and return partial counts when a write stops early. */
ssize_t write(int file_descriptor, const void* buffer, size_t count) {
    if (!count) {
        return 0;
    }
    if (!buffer) {
        errno = EFAULT;
        return -1;
    }

    const unsigned char* bytes = (const unsigned char*)buffer;
    size_t written = 0;
    while (written < count) {
        size_t chunk = count - written;
        if (chunk > USER_SYSCALL_MAX_IO) {
            chunk = USER_SYSCALL_MAX_IO;
        }
        int result = invoke_syscall(USER_SYSCALL_WRITE,
                                   (uint32_t)file_descriptor,
                                   (uint32_t)(bytes + written),
                                   (uint32_t)chunk);
        if (result <= 0) {
            return written ? (ssize_t)written : syscall_result(result);
        }
        written += (size_t)result;
        if ((size_t)result < chunk) {
            break;
        }
    }
    return (ssize_t)written;
}

int open(const char* path, int flags, ...) {
    if (!path) {
        errno = EFAULT;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_OPEN, (uint32_t)path, (uint32_t)flags, 0));
}

int close(int file_descriptor) {
    return syscall_result(invoke_syscall(
        USER_SYSCALL_CLOSE, (uint32_t)file_descriptor, 0, 0));
}

int32_t lseek(int file_descriptor, int32_t offset, int whence) {
    return syscall_result(invoke_syscall(
        USER_SYSCALL_LSEEK, (uint32_t)file_descriptor,
        (uint32_t)offset, (uint32_t)whence));
}

int isatty(int file_descriptor) {
    if (file_descriptor < 0) {
        errno = EBADF;
        return 0;
    }
    if (file_descriptor <= 2) {
        return 1;
    }
    struct stat status;
    if (fstat(file_descriptor, &status) < 0) {
        return 0;
    }
    errno = ENOTTY;
    return 0;
}

int stat(const char* path, struct stat* buffer) {
    if (!path || !buffer) {
        errno = EFAULT;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_STAT, (uint32_t)path, (uint32_t)buffer, 0));
}

int fstat(int file_descriptor, struct stat* buffer) {
    if (!buffer) {
        errno = EFAULT;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_FSTAT, (uint32_t)file_descriptor,
        (uint32_t)buffer, 0));
}

int gettimeofday(struct timeval* time, struct timezone* timezone) {
    if (!time) {
        errno = EFAULT;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_GETTIMEOFDAY, (uint32_t)time,
        (uint32_t)timezone, 0));
}

int clock_gettime(int clock_id, struct timespec* time) {
    if (!time) {
        errno = EFAULT;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_CLOCK_GETTIME, (uint32_t)clock_id,
        (uint32_t)time, 0));
}

int framebuffer_get_info(struct framebuffer_info* info) {
    if (!info) {
        errno = EFAULT;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_VIDEO_INFO, (uint32_t)info, 0, 0));
}

int framebuffer_present(const void* pixels, size_t length) {
    if (!pixels) {
        errno = EFAULT;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_VIDEO_PRESENT, (uint32_t)pixels,
        (uint32_t)length, 0));
}

int framebuffer_present_rect(const void* pixels, size_t length,
                             uint32_t x, uint32_t y,
                             uint32_t width, uint32_t height) {
    if (!pixels) {
        errno = EFAULT;
        return -1;
    }
    struct framebuffer_rect rectangle = {x, y, width, height};
    return syscall_result(invoke_syscall(
        USER_SYSCALL_VIDEO_PRESENT_RECT, (uint32_t)pixels,
        (uint32_t)length, (uint32_t)&rectangle));
}

int key_poll(struct key_event* event) {
    if (!event) {
        errno = EFAULT;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_KEY_POLL, (uint32_t)event, 0, 0));
}

int key_is_down(uint16_t key) {
    return syscall_result(invoke_syscall(
        USER_SYSCALL_KEY_IS_DOWN, key, 0, 0));
}

int nanosleep(const struct timespec* request, struct timespec* remaining) {
    if (!request) {
        errno = EFAULT;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_NANOSLEEP, (uint32_t)request,
        (uint32_t)remaining, 0));
}

pid_t spawn(const char* path, char* const arguments[]) {
    if (!path || !arguments) {
        errno = EFAULT;
        return -1;
    }
    uint32_t count = 0;
    while (count <= USER_SYSCALL_MAX_ARGS && arguments[count]) {
        count++;
    }
    if (!count || count > USER_SYSCALL_MAX_ARGS) {
        errno = E2BIG;
        return -1;
    }
    return syscall_result(invoke_syscall(
        USER_SYSCALL_SPAWN, (uint32_t)path, (uint32_t)arguments, count));
}

pid_t waitpid(pid_t process_id, int* status, int options) {
    return syscall_result(invoke_syscall(
        USER_SYSCALL_WAITPID, (uint32_t)process_id,
        (uint32_t)status, (uint32_t)options));
}

pid_t getpid(void) {
    return syscall_result(invoke_syscall(USER_SYSCALL_GETPID, 0, 0, 0));
}

/* Query or move the program break, with overflow and kernel error checks. */
void* sbrk(intptr_t increment) {
    int current = invoke_syscall(USER_SYSCALL_BRK, 0, 0, 0);
    if (current < 0) {
        errno = current == -1 ? ENOMEM : -current;
        return (void*)-1;
    }
    if (!increment) {
        return (void*)(uintptr_t)current;
    }

    uintptr_t next = (uintptr_t)current + (uintptr_t)increment;
    if ((increment > 0 && next < (uintptr_t)current) ||
        (increment < 0 && next > (uintptr_t)current)) {
        errno = ENOMEM;
        return (void*)-1;
    }
    int result = invoke_syscall(USER_SYSCALL_BRK, (uint32_t)next, 0, 0);
    if (result < 0) {
        errno = result == -1 ? ENOMEM : -result;
        return (void*)-1;
    }
    return (void*)(uintptr_t)current;
}

/* Halt only after attempting the kernel exit; never return to userspace. */
__attribute__((__noreturn__))
void _exit(int status) {
    (void)invoke_syscall(USER_SYSCALL_EXIT, (uint32_t)status, 0, 0);
    for (;;) {
        asm volatile("hlt");
    }
}

/* Run library and C++ terminators before requesting process exit. */
__attribute__((__noreturn__))
void exit(int status) {
    extern void __libc_fini_array(void);
    extern void __cxa_finalize(void*);
    __libc_fini_array();
    __cxa_finalize(0);
    _exit(status);
}
