#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>

/* Small user-mode probes for kernel pointer, resource, and privilege checks. */
/* Inputs are intentionally invalid in several cases; run only as test cases. */
static int parse_int(const char *s) {
    /* Parse the leading decimal test selector supplied on the command line. */
    int res = 0;
    while (*s >= '0' && *s <= '9') {
        res = res * 10 + (*s - '0');
        s++;
    }
    return res;
}

int main(int argc, char **argv) {
    /* Each numbered case exercises one syscall or CPU protection boundary. */
    if (argc < 2) {
        printf("Usage: %s <test_num 1..7>\n", argv[0]);
        return 1;
    }

    int test = parse_int(argv[1]);
    printf("Running KP test #%d...\n", test);

    switch (test) {
        case 1: {
            char *kernel_ptr = (char *)0x00100000;
            ssize_t r1 = write(1, kernel_ptr, 64);
            printf("write(kernel_ptr) -> %d (errno=%d)\n", (int)r1, errno);

            int fd = open("test.txt", O_CREAT | O_RDWR);
            ssize_t r2 = read(fd, kernel_ptr, 64);
            printf("read(kernel_ptr) -> %d (errno=%d)\n", (int)r2, errno);
            close(fd);
            break;
        }
        case 2: {
            char buf[16] = "hello";
            ssize_t r = write(1, buf, 0xFFFFFFFF);
            printf("write(overflow) -> %d (errno=%d)\n", (int)r, errno);
            break;
        }
        case 3: {
            for (int i = 0; i < 25; i++) {
                int fd = open("limit.txt", O_CREAT | O_RDONLY);
                if (fd < 0) {
                    printf("open stopped at %d (errno=%d)\n", i, errno);
                    break;
                }
            }
            void *p = malloc(20 * 1024 * 1024);
            printf("malloc(20MB) -> %p\n", p);
            break;
        }
        case 4: {
            char *bad_argv[] = { "./hello.elf", (char *)0x00100000, NULL };
            int pid = spawn("./hello.elf", bad_argv);
            printf("spawn(bad_argv) -> %d (errno=%d)\n", pid, errno);
            break;
        }
        case 5: {
            volatile int x = *(volatile int *)0x00100000;
            printf("FAIL: read kernel memory = %x\n", x);
            break;
        }
        case 6: {
            asm volatile("cli");
            printf("FAIL: cli executed in ring 3!\n");
            break;
        }
        case 7: {
            asm volatile("outb %al, $0x60");
            printf("FAIL: outb executed in ring 3!\n");
            break;
        }
        default:
            puts("Unknown test");
    }

    puts("Test finished without KP!");
    return 0;
}
