#include <stdio.h>

/* Write string and its trailing newline. */
int puts(const char* string) {
	return printf("%s\n", string);
}
