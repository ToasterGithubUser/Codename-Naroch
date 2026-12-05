.section .init
# Epilogue completes the frame opened by crti.S around crtbegin/crtend constructor code.
	/* gcc will nicely put the contents of crtend.o's .init section here. */
	popl %ebp
	ret

.section .fini
	/* gcc will nicely put the contents of crtend.o's .fini section here. */
	popl %ebp
	ret
