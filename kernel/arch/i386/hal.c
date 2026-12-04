#include <kernel/hal.h>

/*
 * i386 implementation of the Naroch HAL.
 *
 * Keep architecture-specific instructions in this backend rather than
 * duplicating them in device drivers or common kernel code. The port functions
 * include a compiler memory clobber so ordinary memory accesses are not moved
 * across hardware I/O by the optimizer.
 */

uint8_t hal_port_read8(uint16_t port) {
    uint8_t value;
    asm volatile("inb %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

uint16_t hal_port_read16(uint16_t port) {
    uint16_t value;
    asm volatile("inw %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

uint32_t hal_port_read32(uint16_t port) {
    uint32_t value;
    asm volatile("inl %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

void hal_port_write8(uint16_t port, uint8_t value) {
    asm volatile("outb %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

void hal_port_write16(uint16_t port, uint16_t value) {
    asm volatile("outw %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

void hal_port_write32(uint16_t port, uint32_t value) {
    asm volatile("outl %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

void hal_port_read_words(uint16_t port, uint16_t* destination,
                         uint32_t word_count) {
    /*
     * insw reads repeatedly from the same port and advances the destination.
     * Clear DF so the transfer progresses forward as required by the kernel
     * ABI; the function also leaves DF clear on return.
     */
    asm volatile("cld; rep insw"
                 : "+D"(destination), "+c"(word_count)
                 : "d"(port)
                 : "memory", "cc");
}

void hal_port_write_words(uint16_t port, const uint16_t* source,
                          uint32_t word_count) {
    /*
     * outsw advances through the source buffer but always writes to the same
     * port. ATA PIO uses exactly this fixed-port, sequential-buffer pattern.
     */
    asm volatile("cld; rep outsw"
                 : "+S"(source), "+c"(word_count)
                 : "d"(port)
                 : "memory", "cc");
}

uint32_t hal_irq_save(void) {
    uint32_t flags;
    /* Capture the caller's full flags before disabling maskable interrupts. */
    asm volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

void hal_irq_restore(uint32_t flags) {
    /* The token is expected to come from hal_irq_save(), not user input. */
    asm volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}

void hal_irq_enable(void) {
    asm volatile("sti" : : : "memory");
}

void hal_irq_disable(void) {
    asm volatile("cli" : : : "memory");
}

void hal_cpu_idle(void) {
    /*
     * STI's interrupt shadow makes the following HLT atomic with enabling
     * interrupts: a pending IRQ wakes the CPU instead of being missed.
     */
    asm volatile("sti; hlt" : : : "memory");
}

__attribute__((noreturn)) void hal_cpu_halt(void) {
    for (;;) {
        /* A fatal halt must not be resumed by ordinary maskable interrupts. */
        asm volatile("cli; hlt" : : : "memory");
    }
}
