#include <string.h>

/* Return the byte count before the first NUL terminator. */
size_t strlen(const char* str) {
	size_t len = 0;
	while (str[len])
		len++;
	return len;
}
