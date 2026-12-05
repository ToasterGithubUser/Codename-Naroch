#include <string.h>

/* Copy source including its terminating NUL and return destination. */
char* strcpy(char* restrict destination, const char* restrict source) {
    char* result = destination;
    while ((*destination++ = *source++) != '\0') {
    }
    return result;
}
