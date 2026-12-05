#ifndef _KERNEL_ATA_H
#define _KERNEL_ATA_H

#include <stdint.h>

/* ATA-backed disk access used by the kernel filesystem and installer. */
#define ATA_SECTOR_SIZE 512

/* Initialize a backing ATA device and report its sector count. */
int ata_init(uint32_t* sector_count);
/* Read or write one 512-byte LBA sector. */
int ata_read_sector(uint32_t lba, void* buffer);
int ata_write_sector(uint32_t lba, const void* buffer);
/* Report the active disk backend name for diagnostics. */
const char* ata_backend_name(void);

#endif
