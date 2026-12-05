#ifndef _KERNEL_KEYBOARD_H
#define _KERNEL_KEYBOARD_H

#include <stdint.h>

/* PS/2 keyboard IRQ entry point. */
// Функция, которую будет вызывать IDT при прерывании IRQ 1
void keyboard_handler(void);

#endif
