#ifndef _KERNEL_USB_H
#define _KERNEL_USB_H

#include <stdint.h>

/* UHCI mass-storage disk API for sector-level disk access. */
/* Initialize a directly attached UHCI mass-storage device and report sectors. */
int uhci_msc_init(uint32_t* sector_count);
/* Transfer exactly one 512-byte logical block after successful initialization. */
int uhci_msc_read_sector(uint32_t lba, void* buffer);
int uhci_msc_write_sector(uint32_t lba, const void* buffer);

#endif
