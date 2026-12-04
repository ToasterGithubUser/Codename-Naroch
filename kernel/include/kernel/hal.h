#ifndef _KERNEL_HAL_H
#define _KERNEL_HAL_H

#include <stdint.h>

/*
 * Naroch Hardware Abstraction Layer (HAL)
 *
 * Kernel subsystems use this interface for CPU and I/O primitives whose
 * implementation depends on the target architecture. The current backend is
 * i386. This is a HAL boundary, not a claim that existing device drivers are
 * portable: port-based devices will need suitable backends or higher-level
 * device interfaces before another architecture can support them.
 *
 * These are privileged kernel operations. They must never be exposed directly
 * to user processes or called before the CPU has entered kernel mode.
 */

/* Access an x86-style I/O port with the requested transfer width. */
uint8_t hal_port_read8(uint16_t port);
uint16_t hal_port_read16(uint16_t port);
uint32_t hal_port_read32(uint16_t port);
void hal_port_write8(uint16_t port, uint8_t value);
void hal_port_write16(uint16_t port, uint16_t value);
void hal_port_write32(uint16_t port, uint32_t value);

/*
 * Transfer a sequence of 16-bit words to/from one fixed data port. These
 * operations let PIO devices move a sector without one C function call per
 * word. The i386 backend uses the CPU's repeated string-I/O instructions.
 */
void hal_port_read_words(uint16_t port, uint16_t* destination,
                         uint32_t word_count);
void hal_port_write_words(uint16_t port, const uint16_t* source,
                          uint32_t word_count);

/*
 * Save the current CPU flags and disable maskable interrupts. Pass the
 * returned token unchanged to hal_irq_restore(); doing so preserves a caller's
 * prior interrupt state and makes nested critical sections safe.
 */
uint32_t hal_irq_save(void);
void hal_irq_restore(uint32_t flags);
void hal_irq_enable(void);
void hal_irq_disable(void);

/*
 * Enter the low-power idle state until an interrupt arrives. Interrupts are
 * enabled atomically with the halt, so an interrupt cannot be lost between
 * checking work and sleeping.
 */
void hal_cpu_idle(void);

/* Stop the CPU permanently; intended for fatal kernel paths and power-off. */
__attribute__((noreturn)) void hal_cpu_halt(void);

#endif
