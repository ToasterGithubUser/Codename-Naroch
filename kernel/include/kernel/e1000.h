#ifndef _KERNEL_E1000_H
#define _KERNEL_E1000_H

#include <stdint.h>

/* Minimal E1000 Ethernet controller API for packet setup and polling. */
int e1000_init(void);
int e1000_is_available(void);
/* MAC bytes remain valid while the driver is installed. */
const uint8_t* e1000_mac_address(void);
int e1000_send(const void* frame, uint16_t length);
/* Copy at most capacity bytes of a received frame; return count or status. */
int e1000_receive(void* frame, uint16_t capacity);

#endif
