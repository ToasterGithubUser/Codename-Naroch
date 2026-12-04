#ifndef _KERNEL_IO_H
#define _KERNEL_IO_H

/*
 * Compatibility names for older i386 drivers. New code should include
 * kernel/hal.h and call the explicitly named HAL functions directly.
 */
#include <kernel/hal.h>

static inline void outb(uint16_t port, uint8_t val) {
    hal_port_write8(port, val);
}

static inline uint8_t inb(uint16_t port) {
    return hal_port_read8(port);
}

static inline void outw(uint16_t port, uint16_t val) {
    hal_port_write16(port, val);
}

static inline uint16_t inw(uint16_t port) {
    return hal_port_read16(port);
}

static inline void outl(uint16_t port, uint32_t val) {
    hal_port_write32(port, val);
}

static inline uint32_t inl(uint16_t port) {
    return hal_port_read32(port);
}

#endif
