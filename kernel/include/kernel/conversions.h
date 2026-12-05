#ifndef _KERNEL_CONVERSIONS_H
#define _KERNEL_CONVERSIONS_H
#include <stdint.h>

/* Kernel number-to-text helpers for signed decimal and hexadecimal output. */
void inttostr(int num, char* str);
void inttohex(uint32_t num, char* str);
#endif