#include <stdio.h>
#include <stdlib.h>

/* Report abnormal termination and remain halted if the environment won't exit. */
__attribute__((__noreturn__))
void abort(void) {
#if defined(__is_libk)
	// TODO: Add proper kernel panic.
	printf("kernel: panic: abort()\n");
#else
	printf("abort()\n");
	exit(134);
#endif
	while (1) { }
	__builtin_unreachable();
}
