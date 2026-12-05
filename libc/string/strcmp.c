#include <string.h>

/* Compare NUL-terminated strings with unsigned-char ordering. */
int strcmp(const char* left, const char* right) {
    while (*left && *left == *right) {
        left++;
        right++;
    }
    return (unsigned char)*left - (unsigned char)*right;
}
