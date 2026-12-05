#include <errno.h>
#include <fcntl.h>
#include <graphics.h>
#include <input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int test_child_processes(void) {
    /* Spawn repeatedly to cover scheduling, waitpid, and process cleanup. */
    char* arguments[] = {"child.elf", 0};
    for (int i = 0; i < 12; i++) {
        int status = -1;
        pid_t child = spawn("./child.elf", arguments);
        if (child < 0 || waitpid(child, &status, 0) != child ||
            status != 37) {
            return 0;
        }
    }

    if (spawn("./missing.elf", arguments) >= 0 || errno != ENOENT) {
        return 0;
    }
    if (spawn("./bad.elf", arguments) >= 0 || errno != ENOEXEC) {
        return 0;
    }
    return 1;
}

int main(void) {
    /* Sequence API failures first, then wait for a harness-supplied A key and burst. */
    struct framebuffer_info info;
    if (framebuffer_get_info(&info) != 0 ||
        (info.bpp != 24 && info.bpp != 32) ||
        !info.width || !info.height || !info.pitch || !info.buffer_size) {
        return 1;
    }

    uint8_t* pixels = (uint8_t*)malloc(info.buffer_size);
    if (!pixels) {
        return 2;
    }
    memset(pixels, 0, info.buffer_size);
    if (!framebuffer_put_pixel(pixels, &info, 10, 10, 255, 0, 0) ||
        framebuffer_present_rect(pixels, info.buffer_size,
                                 10, 10, 1, 1) != 0 ||
        framebuffer_present_rect(pixels, info.buffer_size,
                                 info.width, 0, 1, 1) != -1 ||
        errno != EINVAL ||
        framebuffer_present(pixels, info.buffer_size - 1) != -1 ||
        errno != EINVAL) {
        free(pixels);
        return 3;
    }
    free(pixels);

    struct key_event event;
    if (key_poll((struct key_event*)1) != -1 || errno != EFAULT ||
        key_is_down(512) != -1 || errno != EINVAL) {
        return 4;
    }
    if (close(99) != -1 || errno != EBADF) {
        return 5;
    }

    void* initial_break = sbrk(0);
    if (sbrk(64 * 1024 * 1024) != (void*)-1 || errno != ENOMEM ||
        sbrk(0) != initial_break || !test_child_processes()) {
        return 6;
    }

    puts("KEY_READY");
    struct timespec delay = {0, 10000000};
    int saw_key_down = 0;
    for (int attempt = 0; attempt < 1000 && !saw_key_down; attempt++) {
        int result = key_poll(&event);
        if (result < 0) {
            return 7;
        }
        if (result == 1 && event.key == KEY_A && event.pressed) {
            if (key_is_down(KEY_A) != 1) {
                return 8;
            }
            saw_key_down = 1;
        }
        if (!saw_key_down) {
            nanosleep(&delay, 0);
        }
    }
    if (!saw_key_down) {
        return 9;
    }

    puts("KEY_BURST_READY");
    struct timespec burst_wait = {5, 0};
    if (nanosleep(&burst_wait, 0) != 0) {
        return 10;
    }

    uint32_t dropped = 0;
    uint32_t received = 0;
    while (key_poll(&event) == 1) {
        dropped += event.dropped;
        received++;
    }
    if (!dropped) {
        printf("Queue overflow test received %u events without drops.\n",
               received);
        return 11;
    }

    puts("Graphics, input, process, and memory tests passed");
    return 0;
}
