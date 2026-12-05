#include <kernel/ata.h>
#include <kernel/conversions.h>
#include <kernel/fat16.h>
#include <kernel/heap.h>
#include <kernel/tty.h>
#include <stdio.h>
#include <string.h>

/*
 * FAT16/FAT32 volume layer over the selected ATA-compatible sector backend.
 * It handles partition discovery, cluster allocation, short and VFAT names,
 * file I/O, formatting, and the installer workflow.
 */
#define FAT16_PARTITION_TYPE_CHS 0x04
#define FAT16_PARTITION_TYPE_LBA 0x06
#define FAT16_PARTITION_TYPE_LBA_EXT 0x0E
#define FAT32_PARTITION_TYPE_CHS 0x0B
#define FAT32_PARTITION_TYPE_LBA 0x0C
#define FAT16_ROOT_ENTRIES_PER_SECTOR (ATA_SECTOR_SIZE / sizeof(fat16_dir_entry_t))
#define FAT16_LFN_ATTRIBUTE 0x0F
#define FAT16_LFN_MAX_LENGTH 255
#define FAT16_LFN_MAX_ENTRIES 20
#define FAT16_MAX_DIRECTORY_DEPTH 16
#define FAT16_FORMAT_RESERVED_SECTORS 1
#define FAT16_FORMAT_FAT_COUNT 2
#define FAT16_FORMAT_ROOT_ENTRIES 512
#define FAT16_FORMAT_ROOT_SECTORS \
    (FAT16_FORMAT_ROOT_ENTRIES * sizeof(fat16_dir_entry_t) / ATA_SECTOR_SIZE)
#define FAT16_MIN_CLUSTERS 4085
#define FAT16_MAX_CLUSTERS 65524
#define FAT32_MIN_CLUSTERS 65525
#define FAT32_MAX_CLUSTERS 0x0FFFFFEF
#define FAT32_FORMAT_RESERVED_SECTORS 32

typedef struct __attribute__((packed)) {
    uint8_t order;
    uint16_t name1[5];
    uint8_t attrib;
    uint8_t type;
    uint8_t checksum;
    uint16_t name2[6];
    uint16_t first_cluster_low;
    uint16_t name3[2];
} fat16_lfn_entry_t;

typedef struct {
    uint16_t characters[FAT16_LFN_MAX_ENTRIES * 13];
    uint8_t expected_order;
    uint8_t checksum;
    int valid;
} fat16_lfn_state_t;

typedef struct __attribute__((packed)) {
    /* MBR partition entry; sector offsets are relative to the whole disk. */
    uint8_t boot_indicator;
    uint8_t start_chs[3];
    uint8_t partition_type;
    uint8_t end_chs[3];
    uint32_t start_lba;
    uint32_t sector_count;
} partition_entry_t;

typedef struct __attribute__((packed)) {
    uint32_t sectors_per_fat;
    uint16_t flags;
    uint16_t version;
    uint32_t root_cluster;
    uint16_t fsinfo_sector;
    uint16_t backup_boot_sector;
    uint8_t reserved[12];
    uint8_t drive_number;
    uint8_t reserved1;
    uint8_t boot_signature;
    uint32_t volume_id;
    char volume_label[11];
    char fs_type[8];
} fat32_bpb_extension_t;

static fat16_bpb_t bpb;
static uint32_t disk_sector_count;
static uint32_t partition_start_lba;
static uint32_t partition_sector_count;
static uint32_t volume_sector_count;
static uint32_t fat_start_sector;
static uint32_t fat_sector_count;
static uint32_t root_start_sector;
static uint32_t data_start_sector;
static uint32_t max_cluster;
static uint32_t root_cluster;
static int mounted;
static int fat32_volume;
static uint16_t current_directory_depth;
static uint32_t directory_cluster_stack[FAT16_MAX_DIRECTORY_DEPTH + 1];
static uint16_t directory_path_lengths[FAT16_MAX_DIRECTORY_DEPTH + 1];
static char current_directory_path[FAT16_LFN_MAX_LENGTH + 1] = "/";

static int read_root_entry(uint32_t index, fat16_dir_entry_t* entry,
                           uint8_t* sector_buffer);
static int directory_entry_at(uint32_t directory_cluster, uint32_t index,
                              fat16_dir_entry_t* entry,
                              uint8_t* sector_buffer);
static int write_directory_entry(uint32_t directory_cluster, uint32_t index,
                                 const void* entry,
                                 uint8_t* sector_buffer);
static int find_free_entries(uint32_t directory_cluster, uint32_t required,
                             uint32_t* start_index,
                             uint8_t* sector_buffer);
static int write_long_name_entries(uint32_t directory_cluster,
                                   const char* filename, size_t length,
                                   uint32_t short_entry_index,
                                   const fat16_dir_entry_t* short_entry,
                                   uint8_t* sector_buffer);

static char ascii_lower(char c) {
    if (c >= 'A' && c <= 'Z') {
        return c + ('a' - 'A');
    }
    return c;
}

static int filename_equal(const char* a, const char* b) {
    while (*a && *b && ascii_lower(*a) == ascii_lower(*b)) {
        a++;
        b++;
    }
    return *a == *b;
}

static uint32_t entry_first_cluster(const fat16_dir_entry_t* entry) {
    /* FAT32 uses the high cluster word; FAT16 uses only the low word. */
    return fat32_volume
        ? (((uint32_t)entry->first_cluster_high << 16) |
           entry->first_cluster_low) & 0x0FFFFFFF
        : entry->first_cluster_low;
}

static void entry_set_first_cluster(fat16_dir_entry_t* entry,
                                    uint32_t cluster) {
    entry->first_cluster_low = (uint16_t)cluster;
    entry->first_cluster_high =
        fat32_volume ? (uint16_t)(cluster >> 16) : 0;
}

static int fat_entry_is_end(uint32_t value) {
    return fat32_volume ? value >= 0x0FFFFFF8U : value >= 0xFFF8U;
}

static uint32_t fat_entry_end_marker(void) {
    return fat32_volume ? 0x0FFFFFFFU : 0xFFFFU;
}

static int volume_read_sector(uint32_t sector, uint8_t* buffer) {
    /* Translate a volume-relative sector while checking partition bounds. */
    if (sector >= volume_sector_count ||
        sector >= partition_sector_count ||
        partition_start_lba > UINT32_MAX - sector) {
        return 0;
    }
    return ata_read_sector(partition_start_lba + sector, buffer);
}

static int volume_write_sector(uint32_t sector, const uint8_t* buffer) {
    /* Keep filesystem writes inside the mounted partition. */
    if (sector >= volume_sector_count ||
        sector >= partition_sector_count ||
        partition_start_lba > UINT32_MAX - sector) {
        return 0;
    }
    return ata_write_sector(partition_start_lba + sector, buffer);
}

static int is_supported_partition_type(uint8_t type) {
    return type == FAT16_PARTITION_TYPE_CHS ||
        type == FAT16_PARTITION_TYPE_LBA ||
        type == FAT16_PARTITION_TYPE_LBA_EXT ||
        type == FAT32_PARTITION_TYPE_CHS ||
        type == FAT32_PARTITION_TYPE_LBA;
}

static int update_partition_type(uint32_t start_lba, int fat32,
                                 uint32_t volume_sectors) {
    if (!start_lba) {
        return 1;
    }

    uint8_t sector[ATA_SECTOR_SIZE];
    if (!ata_read_sector(0, sector)) {
        return 0;
    }
    uint16_t signature;
    memcpy(&signature, sector + 510, sizeof(signature));
    if (signature != 0xAA55) {
        return 1;
    }

    partition_entry_t* entries = (partition_entry_t*)(sector + 446);
    for (uint32_t i = 0; i < 4; i++) {
        if (entries[i].start_lba != start_lba ||
            !is_supported_partition_type(entries[i].partition_type)) {
            continue;
        }
        entries[i].partition_type = fat32 ? FAT32_PARTITION_TYPE_LBA
            : volume_sectors <= UINT16_MAX
                ? FAT16_PARTITION_TYPE_CHS : FAT16_PARTITION_TYPE_LBA;
        return ata_write_sector(0, sector);
    }
    return 1;
}

static int try_mount(uint32_t start_lba, uint32_t sector_count,
                     const uint8_t* boot_sector) {
    /* Validate the BPB and derive the FAT, root, and data region boundaries. */
    fat16_bpb_t candidate;
    memcpy(&candidate, boot_sector, sizeof(candidate));

    uint16_t signature;
    memcpy(&signature, boot_sector + 510, sizeof(signature));
    uint32_t fat32_fat_sectors;
    uint32_t candidate_root_cluster;
    memcpy(&fat32_fat_sectors, boot_sector + 36, sizeof(fat32_fat_sectors));
    memcpy(&candidate_root_cluster, boot_sector + 44,
           sizeof(candidate_root_cluster));
    candidate_root_cluster &= 0x0FFFFFFF;
    int is_fat32 = candidate.root_dir_entries == 0 &&
        candidate.sectors_per_fat == 0 && fat32_fat_sectors != 0;
    uint32_t sectors_per_fat =
        is_fat32 ? fat32_fat_sectors : candidate.sectors_per_fat;
    if (signature != 0xAA55 || candidate.bytes_per_sector != ATA_SECTOR_SIZE ||
        !candidate.sectors_per_cluster ||
        (candidate.sectors_per_cluster & (candidate.sectors_per_cluster - 1)) ||
        !candidate.reserved_sectors || !candidate.num_fats ||
        !sectors_per_fat || (is_fat32 && candidate_root_cluster < 2) ||
        (!is_fat32 && !candidate.root_dir_entries)) {
        return 0;
    }

    uint32_t total_sectors = candidate.total_sectors_short
        ? candidate.total_sectors_short
        : candidate.total_sectors_large;
    if (!total_sectors || total_sectors > sector_count ||
        start_lba > disk_sector_count ||
        total_sectors > disk_sector_count - start_lba) {
        return 0;
    }

    uint32_t candidate_root_sectors =
        ((uint32_t)candidate.root_dir_entries * sizeof(fat16_dir_entry_t)
         + ATA_SECTOR_SIZE - 1) / ATA_SECTOR_SIZE;
    uint64_t candidate_root_start = (uint64_t)candidate.reserved_sectors +
        (uint64_t)candidate.num_fats * sectors_per_fat;
    uint64_t candidate_data_start =
        is_fat32 ? candidate_root_start
                 : candidate_root_start + candidate_root_sectors;
    if (candidate_data_start >= total_sectors ||
        candidate_root_start > UINT32_MAX ||
        candidate_data_start > UINT32_MAX) {
        return 0;
    }

    uint32_t cluster_count =
        (total_sectors - (uint32_t)candidate_data_start) /
        candidate.sectors_per_cluster;
    if ((!is_fat32 && (cluster_count < FAT16_MIN_CLUSTERS ||
                       cluster_count > FAT16_MAX_CLUSTERS)) ||
        (is_fat32 && (cluster_count < FAT32_MIN_CLUSTERS ||
                      cluster_count > FAT32_MAX_CLUSTERS ||
                      candidate_root_cluster > cluster_count + 1))) {
        return 0;
    }

    uint64_t required_fat_bytes =
        ((uint64_t)cluster_count + 2) *
        (is_fat32 ? sizeof(uint32_t) : sizeof(uint16_t));
    uint64_t fat_bytes =
        (uint64_t)sectors_per_fat * ATA_SECTOR_SIZE;
    if (required_fat_bytes > fat_bytes) {
        return 0;
    }

    bpb = candidate;
    partition_start_lba = start_lba;
    partition_sector_count = sector_count;
    volume_sector_count = total_sectors;
    fat_start_sector = candidate.reserved_sectors;
    fat_sector_count = sectors_per_fat;
    root_start_sector = (uint32_t)candidate_root_start;
    data_start_sector = (uint32_t)candidate_data_start;
    max_cluster = cluster_count + 1;
    root_cluster = is_fat32 ? candidate_root_cluster : 0;
    fat32_volume = is_fat32;
    mounted = 1;
    current_directory_depth = 0;
    directory_cluster_stack[0] = 0;
    directory_path_lengths[0] = 1;
    current_directory_path[0] = '/';
    current_directory_path[1] = '\0';
    return 1;
}

void fat16_init(void) {
    /* Probe the selected block device, then mount a supported MBR partition. */
    uint8_t sector[ATA_SECTOR_SIZE];
    uint32_t sector_count = 0;

    mounted = 0;
    fat32_volume = 0;
    disk_sector_count = 0;
    volume_sector_count = 0;
    fat_sector_count = 0;
    if (!ata_init(&sector_count)) {
        printf("FAT: No supported AHCI, ATA PIO, or UHCI USB disk was found.\n");
        return;
    }
    disk_sector_count = sector_count;

    if (!ata_read_sector(0, sector)) {
        printf("FAT: Could not read the disk partition table.\n");
        return;
    }

    uint16_t signature;
    memcpy(&signature, sector + 510, sizeof(signature));
    if (signature == 0xAA55) {
        partition_entry_t* entries = (partition_entry_t*)(sector + 446);
        for (uint32_t i = 0; i < 4; i++) {
            uint32_t start = entries[i].start_lba;
            uint32_t size = entries[i].sector_count;
            if (!is_supported_partition_type(entries[i].partition_type) ||
                !size || start >= disk_sector_count ||
                size > disk_sector_count - start ||
                !ata_read_sector(start, sector)) {
                continue;
            }
            if (try_mount(start, size, sector)) {
                printf("%s: Mounted partition %s using %s.\n",
                       fat32_volume ? "FAT32" : "FAT16",
                       i == 0 ? "1" : i == 1 ? "2" : i == 2 ? "3" : "4",
                       ata_backend_name());
                return;
            }
        }
    }

    // Keep existing superfloppy-format FAT16 images usable as whole-disk volumes.
    if (!ata_read_sector(0, sector)) {
        printf("FAT: Could not reread the disk boot sector.\n");
        return;
    }
    if (try_mount(0, disk_sector_count, sector)) {
        printf("%s: Mounted whole-disk volume using %s.\n",
               fat32_volume ? "FAT32" : "FAT16",
               ata_backend_name());
        return;
    }

    printf("FAT: No valid FAT16 or FAT32 volume found.\n");
}

/* Choose FAT parameters that satisfy the cluster-count rules for each format. */
static int fat_format_layout(int fat32, uint32_t available_sectors,
                             uint32_t* volume_sectors,
                             uint8_t* sectors_per_cluster,
                             uint32_t* sectors_per_fat) {
    uint32_t min_clusters = fat32 ? FAT32_MIN_CLUSTERS : FAT16_MIN_CLUSTERS;
    uint32_t max_clusters = fat32 ? FAT32_MAX_CLUSTERS : FAT16_MAX_CLUSTERS;
    uint32_t reserved_sectors = fat32 ? FAT32_FORMAT_RESERVED_SECTORS
                                      : FAT16_FORMAT_RESERVED_SECTORS;
    uint32_t root_sectors = fat32 ? 0 : FAT16_FORMAT_ROOT_SECTORS;
    uint32_t entry_size = fat32 ? sizeof(uint32_t) : sizeof(uint16_t);
    uint32_t max_fat_sectors =
        ((max_clusters + 2) * entry_size + ATA_SECTOR_SIZE - 1) /
        ATA_SECTOR_SIZE;
    uint32_t max_cluster_sectors = fat32 ? 128 : 64;
    for (uint32_t cluster_sectors = 1;
         cluster_sectors <= max_cluster_sectors;
         cluster_sectors *= 2) {
        uint64_t max_volume =
            (uint64_t)max_clusters * cluster_sectors +
            reserved_sectors +
            FAT16_FORMAT_FAT_COUNT * max_fat_sectors +
            root_sectors;
        if (available_sectors > max_volume &&
            cluster_sectors < max_cluster_sectors) {
            continue;
        }

        uint32_t total = available_sectors < max_volume
            ? available_sectors : (uint32_t)max_volume;
        uint32_t fat_sectors = 1;
        uint32_t clusters = 0;
        for (uint32_t pass = 0; pass < 8; pass++) {
            uint32_t overhead = reserved_sectors +
                FAT16_FORMAT_FAT_COUNT * fat_sectors +
                root_sectors;
            if (total <= overhead) {
                break;
            }
            clusters = (total - overhead) / cluster_sectors;
            uint32_t required_fat_sectors =
                ((clusters + 2) * entry_size + ATA_SECTOR_SIZE - 1) /
                ATA_SECTOR_SIZE;
            if (required_fat_sectors == fat_sectors) {
                break;
            }
            fat_sectors = required_fat_sectors;
        }

        uint32_t overhead = reserved_sectors +
            FAT16_FORMAT_FAT_COUNT * fat_sectors +
            root_sectors;
        clusters = total > overhead
            ? (total - overhead) / cluster_sectors : 0;
        if (clusters >= min_clusters && clusters <= max_clusters) {
            *volume_sectors = total;
            *sectors_per_cluster = (uint8_t)cluster_sectors;
            *sectors_per_fat = fat_sectors;
            return 1;
        }
    }
    return 0;
}

static void fat_format_progress(const char* fs_name, uint32_t completed,
                                uint32_t total, uint32_t* last_percent) {
    if (!total) {
        return;
    }

    uint32_t percent = completed >= total
        ? 100
        : (uint32_t)(((uint64_t)completed * 100) / total);
    if (percent == *last_percent && completed != total) {
        return;
    }

    uint32_t filled = percent / 5;
    printf("\r%s: [", fs_name);
    for (uint32_t i = 0; i < 20; i++) {
        printf(i < filled ? "=" : " ");
    }
    printf("] %u%%", percent);
    *last_percent = percent;
}

/* Write a fresh FAT volume and, when needed, replace the disk partition table. */
static int fat_format(int fat32) {
    const char* fs_name = fat32 ? "FAT32" : "FAT16";
    if (!disk_sector_count) {
        printf("%s: Cannot format because no disk is available.\n", fs_name);
        return 0;
    }

    int create_partition = !mounted;
    uint32_t start = mounted ? partition_start_lba : 2048;
    uint32_t available = mounted
        ? volume_sector_count
        : disk_sector_count > start ? disk_sector_count - start : 0;
    if (!available || start >= disk_sector_count ||
        available > disk_sector_count - start) {
        printf("%s: Disk is too small for a supported volume.\n", fs_name);
        return 0;
    }

    uint32_t total_sectors;
    uint8_t cluster_sectors;
    uint32_t fat_sectors;
    if (!fat_format_layout(fat32, available, &total_sectors,
                           &cluster_sectors, &fat_sectors)) {
        printf("%s: Disk is too small for a valid volume.\n", fs_name);
        return 0;
    }

    fat16_bpb_t new_bpb;
    memset(&new_bpb, 0, sizeof(new_bpb));
    new_bpb.jmp[0] = 0xEB;
    new_bpb.jmp[1] = 0x3C;
    new_bpb.jmp[2] = 0x90;
    memcpy(new_bpb.oem_name, "NAROCH  ", sizeof(new_bpb.oem_name));
    new_bpb.bytes_per_sector = ATA_SECTOR_SIZE;
    new_bpb.sectors_per_cluster = cluster_sectors;
    uint16_t reserved_sectors = fat32 ? FAT32_FORMAT_RESERVED_SECTORS
                                      : FAT16_FORMAT_RESERVED_SECTORS;
    new_bpb.reserved_sectors = reserved_sectors;
    new_bpb.num_fats = FAT16_FORMAT_FAT_COUNT;
    new_bpb.root_dir_entries = fat32 ? 0 : FAT16_FORMAT_ROOT_ENTRIES;
    if (total_sectors <= UINT16_MAX) {
        new_bpb.total_sectors_short = (uint16_t)total_sectors;
    } else {
        new_bpb.total_sectors_large = total_sectors;
    }
    new_bpb.media_type = 0xF8;
    new_bpb.sectors_per_fat = fat32 ? 0 : (uint16_t)fat_sectors;
    new_bpb.sectors_per_track = 63;
    new_bpb.num_heads = 255;
    new_bpb.hidden_sectors = start;
    new_bpb.drive_number = 0x80;
    new_bpb.boot_signature = 0x29;
    new_bpb.volume_id = 0x4E41524F;
    memcpy(new_bpb.volume_label, "NAROCH     ", sizeof(new_bpb.volume_label));
    memcpy(new_bpb.fs_type, fat32 ? "FAT32   " : "FAT16   ",
           sizeof(new_bpb.fs_type));

    mounted = 0;
    fat32_volume = fat32;
    uint8_t sector[ATA_SECTOR_SIZE];
    uint32_t root_sectors = fat32 ? cluster_sectors : FAT16_FORMAT_ROOT_SECTORS;
    uint64_t progress_total =
        (uint64_t)FAT16_FORMAT_FAT_COUNT * fat_sectors + root_sectors;
    uint32_t progress_completed = 0;
    uint32_t last_percent = UINT32_MAX;
    if (progress_total > UINT32_MAX) {
        progress_total = UINT32_MAX;
    }

    fat_format_progress(fs_name, 0, (uint32_t)progress_total, &last_percent);
    memset(sector, 0, sizeof(sector));
    for (uint32_t fat = 0; fat < FAT16_FORMAT_FAT_COUNT; fat++) {
        for (uint32_t index = 0; index < fat_sectors; index++) {
            if (!index) {
                if (fat32) {
                    uint32_t reserved_entries[3] = {
                        0x0FFFFFF8, 0xFFFFFFFF, 0x0FFFFFFF
                    };
                    memcpy(sector, reserved_entries, sizeof(reserved_entries));
                } else {
                    sector[0] = new_bpb.media_type;
                    sector[1] = 0xFF;
                    sector[2] = 0xFF;
                    sector[3] = 0xFF;
                }
            }
            uint32_t lba = start + reserved_sectors +
                fat * fat_sectors + index;
            if (!ata_write_sector(lba, sector)) {
                printf("\n%s: Failed to initialize FAT at sector %u.\n",
                       fs_name, lba);
                return 0;
            }
            progress_completed++;
            fat_format_progress(fs_name, progress_completed,
                                (uint32_t)progress_total, &last_percent);
            if (!index) {
                memset(sector, 0, sizeof(sector));
            }
        }
    }

    uint32_t root_start = start + reserved_sectors +
        FAT16_FORMAT_FAT_COUNT * fat_sectors;
    memset(sector, 0, sizeof(sector));
    for (uint32_t index = 0; index < root_sectors; index++) {
        if (!ata_write_sector(root_start + index, sector)) {
            printf("\n%s: Failed to clear root directory at sector %u.\n",
                   fs_name, root_start + index);
            return 0;
        }
        progress_completed++;
        fat_format_progress(fs_name, progress_completed,
                            (uint32_t)progress_total, &last_percent);
    }
    printf("\n");

    memset(sector, 0, sizeof(sector));
    if (fat32) {
        fat32_bpb_extension_t extension;
        memset(&extension, 0, sizeof(extension));
        extension.sectors_per_fat = fat_sectors;
        extension.root_cluster = 2;
        extension.fsinfo_sector = 1;
        extension.backup_boot_sector = 6;
        extension.drive_number = 0x80;
        extension.boot_signature = 0x29;
        extension.volume_id = 0x4E41524F;
        memcpy(extension.volume_label, "NAROCH     ",
               sizeof(extension.volume_label));
        memcpy(extension.fs_type, "FAT32   ", sizeof(extension.fs_type));
        memcpy(sector, &new_bpb, 36);
        memcpy(sector + 36, &extension, sizeof(extension));
    } else {
        memcpy(sector, &new_bpb, sizeof(new_bpb));
    }
    uint16_t boot_signature = 0xAA55;
    memcpy(sector + 510, &boot_signature, sizeof(boot_signature));
    if (!ata_write_sector(start, sector)) {
        printf("%s: Failed to write the volume boot sector.\n", fs_name);
        return 0;
    }
    if (fat32) {
        if (!ata_write_sector(start + 6, sector)) {
            printf("FAT32: Failed to write the backup boot sector.\n");
            return 0;
        }
        memset(sector, 0, sizeof(sector));
        uint32_t fsinfo_lead = 0x41615252;
        uint32_t fsinfo_struct = 0x61417272;
        uint32_t fsinfo_trail = 0xAA550000;
        uint32_t free_clusters = UINT32_MAX;
        uint32_t next_free = UINT32_MAX;
        memcpy(sector, &fsinfo_lead, sizeof(fsinfo_lead));
        memcpy(sector + 484, &fsinfo_struct, sizeof(fsinfo_struct));
        memcpy(sector + 488, &free_clusters, sizeof(free_clusters));
        memcpy(sector + 492, &next_free, sizeof(next_free));
        memcpy(sector + 508, &fsinfo_trail, sizeof(fsinfo_trail));
        if (!ata_write_sector(start + 1, sector) ||
            !ata_write_sector(start + 7, sector)) {
            printf("FAT32: Failed to initialize FSInfo.\n");
            return 0;
        }
    }

    if (create_partition) {
        memset(sector, 0, sizeof(sector));
        partition_entry_t* entry = (partition_entry_t*)(sector + 446);
        entry->partition_type = fat32 ? FAT32_PARTITION_TYPE_LBA
            : total_sectors <= UINT16_MAX
                ? FAT16_PARTITION_TYPE_CHS : FAT16_PARTITION_TYPE_LBA;
        memset(entry->start_chs, 0xFF, sizeof(entry->start_chs));
        memset(entry->end_chs, 0xFF, sizeof(entry->end_chs));
        entry->start_chs[0] = 0xFE;
        entry->end_chs[0] = 0xFE;
        entry->start_lba = start;
        entry->sector_count = total_sectors;
        memcpy(sector + 510, &boot_signature, sizeof(boot_signature));
        if (!ata_write_sector(0, sector)) {
            printf("%s: Failed to write the partition table.\n", fs_name);
            return 0;
        }
    }
    if (!create_partition &&
        !update_partition_type(start, fat32, total_sectors)) {
        printf("%s: Could not update the MBR partition type.\n", fs_name);
        return 0;
    }

    if (!ata_read_sector(start, sector)) {
        printf("%s: Could not reread the formatted boot sector.\n", fs_name);
        return 0;
    }
    if (!try_mount(start, total_sectors, sector)) {
        printf("%s: The formatted volume could not be mounted.\n", fs_name);
        return 0;
    }
    printf("%s: Formatted %u sectors using %s.\n", fs_name, total_sectors,
           ata_backend_name());
    return 1;
}

int fat16_format(void) {
    return fat_format(0);
}

int fat32_format(void) {
    return fat_format(1);
}

/* Format the target and populate its bootloader files and bundled applications. */
int fat32_install_system(const void* kernel, size_t kernel_size,
                         const void* grub_boot, size_t grub_boot_size,
                         const void* grub_core, size_t grub_core_size,
                         const void* desktop, size_t desktop_size,
                         const void* terminal, size_t terminal_size,
                         const void* client, size_t client_size) {
    if (!kernel || !kernel_size || kernel_size > UINT32_MAX ||
        !grub_boot || grub_boot_size != ATA_SECTOR_SIZE ||
        !grub_core || !grub_core_size ||
        grub_core_size > (size_t)2047 * ATA_SECTOR_SIZE ||
        !desktop || !desktop_size || desktop_size > UINT32_MAX ||
        !terminal || !terminal_size || terminal_size > UINT32_MAX ||
        !client || !client_size || client_size > UINT32_MAX ||
        !disk_sector_count || disk_sector_count <= 2048) {
        printf("Installer: Invalid installer payload or disk size.\n");
        return 0;
    }

    uint32_t test_volume_sectors;
    uint8_t test_cluster_sectors;
    uint32_t test_fat_sectors;
    if (!fat_format_layout(1, disk_sector_count - 2048,
                           &test_volume_sectors, &test_cluster_sectors,
                           &test_fat_sectors)) {
        printf("Installer: Primary-master disk is too small for FAT32.\n");
        return 0;
    }

    mounted = 0;
    volume_sector_count = 0;
    partition_sector_count = 0;
    partition_start_lba = 0;
    if (!fat_format(1)) {
        return 0;
    }

    uint8_t sector[ATA_SECTOR_SIZE];
    const uint8_t* core = (const uint8_t*)grub_core;
    uint32_t core_sectors =
        (uint32_t)((grub_core_size + ATA_SECTOR_SIZE - 1) / ATA_SECTOR_SIZE);
    for (uint32_t i = 0; i < core_sectors; i++) {
        memset(sector, 0, sizeof(sector));
        size_t offset = (size_t)i * ATA_SECTOR_SIZE;
        size_t remaining = grub_core_size - offset;
        size_t count = remaining < ATA_SECTOR_SIZE
            ? remaining : ATA_SECTOR_SIZE;
        memcpy(sector, core + offset, count);
        if (!ata_write_sector(i + 1, sector)) {
            printf("Installer: Could not write GRUB core sector %u.\n", i + 1);
            return 0;
        }
    }

    fat16_mkdir("/boot");
    uint8_t attributes;
    if (!fat16_stat("/boot", 0, &attributes, 0) || !(attributes & 0x10)) {
        printf("Installer: Could not create /boot.\n");
        return 0;
    }
    fat16_mkdir("/boot/grub");
    if (!fat16_stat("/boot/grub", 0, &attributes, 0) ||
        !(attributes & 0x10)) {
        printf("Installer: Could not create /boot/grub.\n");
        return 0;
    }
    fat16_mkdir("/Applications");
    if (!fat16_stat("/Applications", 0, &attributes, 0) ||
        !(attributes & 0x10)) {
        printf("Installer: Could not create /Applications.\n");
        return 0;
    }

    static const char grub_config[] =
        "set default=0\n"
        "set timeout=3\n"
        "menuentry \"Naroch\" {\n"
        "    multiboot /boot/myos.kernel\n"
        "    module /Applications/desktop.elf naroch-desktop\n"
        "    module /Applications/terminal.elf naroch-terminal\n"
        "    module /Applications/client.elf naroch-client\n"
        "    boot\n"
        "}\n";
    static const char startup_config[] = "desktop\n";
    if (!fat16_write_file("/boot/myos.kernel", kernel, kernel_size) ||
        !fat16_write_file("/boot/grub/grub.cfg", grub_config,
                          sizeof(grub_config) - 1) ||
        !fat16_write_file("/boot/startup.cfg", startup_config,
                          sizeof(startup_config) - 1) ||
        !fat16_write_file("/Applications/desktop.elf",
                          desktop, desktop_size) ||
        !fat16_write_file("/Applications/terminal.elf",
                          terminal, terminal_size) ||
        !fat16_write_file("/Applications/client.elf", client, client_size)) {
        printf("Installer: Could not write the system files.\n");
        return 0;
    }

    if (!ata_read_sector(0, sector)) {
        printf("Installer: Could not read the installed partition table.\n");
        return 0;
    }
    memcpy(sector, grub_boot, 446);
    sector[510] = 0x55;
    sector[511] = 0xAA;
    if (!ata_write_sector(0, sector)) {
        printf("Installer: Could not install GRUB's MBR boot code.\n");
        return 0;
    }
    printf("Installer: Naroch installed. Reboot and select Legacy BIOS boot.\n");
    return 1;
}

static void format_name(const fat16_dir_entry_t* entry, char* out) {
    uint32_t p = 0;
    int name_length = 8;
    int ext_length = 3;
    while (name_length > 0 && entry->name[name_length - 1] == ' ') {
        name_length--;
    }
    while (ext_length > 0 && entry->ext[ext_length - 1] == ' ') {
        ext_length--;
    }

    for (int i = 0; i < name_length; i++) {
        out[p++] = entry->name[i];
    }
    if (ext_length > 0 && !(entry->attrib & 0x10)) {
        out[p++] = '.';
        for (int i = 0; i < ext_length; i++) {
            out[p++] = entry->ext[i];
        }
    }
    out[p] = '\0';
}

/* Enforce the VFAT character and length restrictions before writing entries. */
static int valid_long_filename(const char* filename, size_t* length) {
    size_t size = 0;
    if (!filename || !*filename) {
        return 0;
    }

    while (filename[size]) {
        unsigned char c = (unsigned char)filename[size];
        if (c < 0x20 || c >= 0x7F || c == '"' || c == '*' ||
            c == '/' || c == ':' || c == '<' || c == '>' ||
            c == '?' || c == '\\' || c == '|') {
            return 0;
        }
        if (++size > FAT16_LFN_MAX_LENGTH) {
            return 0;
        }
    }
    if (filename[size - 1] == ' ' || filename[size - 1] == '.' ||
        (size == 1 && filename[0] == '.') ||
        (size == 2 && filename[0] == '.' && filename[1] == '.')) {
        return 0;
    }
    *length = size;
    return 1;
}

static void reset_lfn_state(fat16_lfn_state_t* state) {
    memset(state, 0, sizeof(*state));
}

static void store_lfn_part(fat16_lfn_state_t* state,
                           const fat16_lfn_entry_t* entry) {
    uint8_t order = entry->order & 0x1F;
    if (entry->order & 0x40) {
        reset_lfn_state(state);
        state->valid = order > 0 && order <= FAT16_LFN_MAX_ENTRIES;
        state->expected_order = order;
        state->checksum = entry->checksum;
    }

    if (!state->valid || !order || order != state->expected_order ||
        entry->attrib != FAT16_LFN_ATTRIBUTE || entry->type != 0 ||
        entry->first_cluster_low != 0 ||
        entry->checksum != state->checksum) {
        reset_lfn_state(state);
        return;
    }

    uint16_t* destination = state->characters + (order - 1) * 13;
    memcpy(destination, entry->name1, sizeof(entry->name1));
    memcpy(destination + 5, entry->name2, sizeof(entry->name2));
    memcpy(destination + 11, entry->name3, sizeof(entry->name3));
    state->expected_order--;
}

static int decode_lfn(const fat16_lfn_state_t* state,
                      const fat16_dir_entry_t* short_entry, char* name) {
    uint8_t checksum = 0;
    const uint8_t* short_name = (const uint8_t*)short_entry->name;
    for (size_t i = 0; i < 11; i++) {
        checksum = (uint8_t)(((checksum & 1) ? 0x80 : 0) +
                             (checksum >> 1) + short_name[i]);
    }
    if (!state->valid || state->expected_order ||
        checksum != state->checksum) {
        return 0;
    }

    size_t length = 0;
    size_t capacity = FAT16_LFN_MAX_ENTRIES * 13;
    while (length < capacity && length < FAT16_LFN_MAX_LENGTH) {
        uint16_t c = state->characters[length];
        if (c == 0 || c == 0xFFFF) {
            break;
        }
        if (c > 0x7F) {
            return 0;
        }
        name[length] = (char)c;
        length++;
    }
    if (!length || length > FAT16_LFN_MAX_LENGTH) {
        return 0;
    }
    name[length] = '\0';
    return 1;
}

static void copy_lfn_part(fat16_lfn_entry_t* entry, const char* filename,
                          size_t length, uint8_t order, uint8_t checksum) {
    uint16_t characters[13];
    size_t offset = (size_t)(order - 1) * 13;
    for (size_t i = 0; i < 13; i++) {
        size_t position = offset + i;
        if (position < length) {
            characters[i] = (uint8_t)filename[position];
        } else if (position == length) {
            characters[i] = 0;
        } else {
            characters[i] = 0xFFFF;
        }
    }

    memset(entry, 0, sizeof(*entry));
    entry->order = order;
    entry->attrib = FAT16_LFN_ATTRIBUTE;
    entry->checksum = checksum;
    memcpy(entry->name1, characters, sizeof(entry->name1));
    memcpy(entry->name2, characters + 5, sizeof(entry->name2));
    memcpy(entry->name3, characters + 11, sizeof(entry->name3));
}

static uint8_t short_name_checksum(const fat16_dir_entry_t* entry) {
    uint8_t checksum = 0;
    const uint8_t* name = (const uint8_t*)entry->name;
    for (size_t i = 0; i < 11; i++) {
        checksum = (uint8_t)(((checksum & 1) ? 0x80 : 0) +
                             (checksum >> 1) + name[i]);
    }
    return checksum;
}

static int write_root_entry(uint32_t index, const void* entry,
                            uint8_t* sector_buffer) {
    uint32_t sector = root_start_sector +
        index / FAT16_ROOT_ENTRIES_PER_SECTOR;
    uint32_t offset =
        (index % FAT16_ROOT_ENTRIES_PER_SECTOR) * sizeof(fat16_dir_entry_t);
    if (index >= bpb.root_dir_entries ||
        !volume_read_sector(sector, sector_buffer)) {
        return 0;
    }
    memcpy(sector_buffer + offset, entry, sizeof(fat16_dir_entry_t));
    return volume_write_sector(sector, sector_buffer);
}

static int make_fat_name(const char* src, char* name, char* ext) {
    uint32_t name_length = 0;
    uint32_t ext_length = 0;
    int in_extension = 0;

    memset(name, ' ', 8);
    memset(ext, ' ', 3);
    if (!src || !*src) {
        return 0;
    }

    for (; *src; src++) {
        char c = *src;
        if (c == '.' && !in_extension) {
            if (!name_length) {
                return 0;
            }
            in_extension = 1;
            continue;
        }
        if (c == '.') {
            return 0;
        }
        if (c <= ' ' || c >= 127 || c == '/' || c == '\\' ||
            c == ':' || c == '*' || c == '?' || c == '"' ||
            c == '<' || c == '>' || c == '|') {
            return 0;
        }

        if (in_extension) {
            if (ext_length == 3) {
                return 0;
            }
            if (c >= 'a' && c <= 'z') {
                c -= 'a' - 'A';
            }
            ext[ext_length++] = c;
        } else {
            if (name_length == 8) {
                return 0;
            }
            if (c >= 'a' && c <= 'z') {
                c -= 'a' - 'A';
            }
            name[name_length++] = c;
        }
    }

    return name_length != 0 && (!in_extension || ext_length != 0);
}

static char make_alias_character(char c) {
    if (c >= 'a' && c <= 'z') {
        c -= 'a' - 'A';
    }
    const char* allowed = "$%'-_@~`!(){}^#&";
    int allowed_character = 0;
    for (size_t i = 0; allowed[i]; i++) {
        if (allowed[i] == c) {
            allowed_character = 1;
            break;
        }
    }
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        allowed_character) {
        return c;
    }
    return '_';
}

static int short_alias_exists(uint32_t directory_cluster,
                              const char* name, const char* ext,
                              uint8_t* sector_buffer) {
    for (uint32_t i = 0;; i++) {
        fat16_dir_entry_t entry;
        int read_result =
            directory_entry_at(directory_cluster, i, &entry, sector_buffer);
        if (read_result < 0) {
            printf("FAT16: Could not read the directory.\n");
            return -1;
        }
        if (!read_result || entry.name[0] == 0) {
            return 0;
        }
        if ((uint8_t)entry.name[0] == 0xE5 ||
            entry.attrib == FAT16_LFN_ATTRIBUTE || (entry.attrib & 0x08)) {
            continue;
        }
        if (!memcmp(entry.name, name, 8) &&
            !memcmp(entry.ext, ext, 3)) {
            return 1;
        }
    }
    return 0;
}

static int make_short_alias(uint32_t directory_cluster, const char* filename,
                            size_t length,
                            char* name, char* ext, int* needs_lfn,
                            uint8_t* sector_buffer) {
    if (make_fat_name(filename, name, ext)) {
        *needs_lfn = 0;
        return 1;
    }

    *needs_lfn = 1;
    memset(name, ' ', 8);
    memset(ext, ' ', 3);

    size_t base_end = length;
    size_t extension_start = length;
    for (size_t i = 0; i < length; i++) {
        if (filename[i] == '.') {
            extension_start = i + 1;
        }
    }
    if (extension_start < length) {
        base_end = extension_start - 1;
        size_t ext_length = length - extension_start;
        for (size_t i = 0; i < ext_length && i < 3; i++) {
            ext[i] = make_alias_character(filename[extension_start + i]);
        }
    }

    char base[256];
    size_t base_length = 0;
    for (size_t i = 0; i < base_end; i++) {
        if (filename[i] != '.') {
            base[base_length++] = make_alias_character(filename[i]);
        }
    }
    if (!base_length) {
        base[base_length++] = '_';
    }

    for (uint32_t suffix = 1; suffix <= 999999; suffix++) {
        char digits[7];
        uint32_t value = suffix;
        size_t digit_count = 0;
        do {
            digits[digit_count++] = (char)('0' + value % 10);
            value /= 10;
        } while (value && digit_count < sizeof(digits));

        size_t prefix_length = 8 - digit_count - 1;
        if (prefix_length > base_length) {
            prefix_length = base_length;
        }
        memset(name, ' ', 8);
        memcpy(name, base, prefix_length);
        name[prefix_length] = '~';
        for (size_t i = 0; i < digit_count; i++) {
            name[prefix_length + 1 + i] = digits[digit_count - i - 1];
        }

        int exists = short_alias_exists(directory_cluster, name, ext,
                                        sector_buffer);
        if (exists < 0) {
            return 0;
        }
        if (!exists) {
            return 1;
        }
    }
    return 0;
}

static int read_root_entry(uint32_t index, fat16_dir_entry_t* entry,
                           uint8_t* sector_buffer) {
    uint32_t sector = root_start_sector +
        index / FAT16_ROOT_ENTRIES_PER_SECTOR;
    uint32_t offset =
        (index % FAT16_ROOT_ENTRIES_PER_SECTOR) * sizeof(fat16_dir_entry_t);

    if (!volume_read_sector(sector, sector_buffer)) {
        return 0;
    }
    memcpy(entry, sector_buffer + offset, sizeof(*entry));
    return 1;
}

/* Read one FAT16/FAT32 allocation-table entry for a data cluster. */
static int read_fat_entry(uint32_t cluster, uint32_t* value,
                          uint8_t* sector_buffer) {
    uint32_t entry_size = fat32_volume ? sizeof(uint32_t) : sizeof(uint16_t);
    uint32_t byte_offset = cluster * entry_size;
    uint32_t sector = fat_start_sector + byte_offset / ATA_SECTOR_SIZE;
    uint32_t offset = byte_offset % ATA_SECTOR_SIZE;
    if (sector >= fat_start_sector + fat_sector_count ||
        !volume_read_sector(sector, sector_buffer)) {
        return 0;
    }
    if (fat32_volume) {
        memcpy(value, sector_buffer + offset, sizeof(*value));
        *value &= 0x0FFFFFFF;
    } else {
        uint16_t value16;
        memcpy(&value16, sector_buffer + offset, sizeof(value16));
        *value = value16;
    }
    return 1;
}

/* Update an allocation-table entry, preserving reserved FAT32 flag bits. */
static int write_fat_entry(uint32_t cluster, uint32_t value,
                           uint8_t* sector_buffer) {
    uint32_t entry_size = fat32_volume ? sizeof(uint32_t) : sizeof(uint16_t);
    uint32_t byte_offset = cluster * entry_size;
    uint32_t relative_sector = byte_offset / ATA_SECTOR_SIZE;
    uint32_t offset = byte_offset % ATA_SECTOR_SIZE;
    if (relative_sector >= fat_sector_count) {
        return 0;
    }

    for (uint32_t copy = 0; copy < bpb.num_fats; copy++) {
        uint32_t sector = fat_start_sector +
            copy * fat_sector_count + relative_sector;
        if (!volume_read_sector(sector, sector_buffer)) {
            return 0;
        }
        if (fat32_volume) {
            uint32_t existing;
            memcpy(&existing, sector_buffer + offset, sizeof(existing));
            value = (existing & 0xF0000000U) | (value & 0x0FFFFFFFU);
            memcpy(sector_buffer + offset, &value, sizeof(value));
        } else {
            uint16_t value16 = (uint16_t)value;
            memcpy(sector_buffer + offset, &value16, sizeof(value16));
        }
        if (!volume_write_sector(sector, sector_buffer)) {
            return 0;
        }
    }
    return 1;
}

static int directory_entry_at(uint32_t directory_cluster, uint32_t index,
                              fat16_dir_entry_t* entry,
                              uint8_t* sector_buffer) {
    if (!directory_cluster && !fat32_volume) {
        if (index >= bpb.root_dir_entries) {
            return 0;
        }
        return read_root_entry(index, entry, sector_buffer) ? 1 : -1;
    }

    uint32_t entries_per_cluster =
        (uint32_t)bpb.sectors_per_cluster * ATA_SECTOR_SIZE /
        sizeof(fat16_dir_entry_t);
    uint32_t cluster_index = index / entries_per_cluster;
    uint32_t entry_index = index % entries_per_cluster;
    uint32_t cluster = directory_cluster ? directory_cluster : root_cluster;
    for (uint32_t i = 0; i < cluster_index; i++) {
        uint32_t next;
        if (cluster < 2 || cluster > max_cluster ||
            !read_fat_entry(cluster, &next, sector_buffer)) {
            return -1;
        }
        if (fat_entry_is_end(next)) {
            return 0;
        }
        if (next < 2 || next > max_cluster) {
            return -1;
        }
        cluster = next;
    }
    if (cluster < 2 || cluster > max_cluster) {
        return -1;
    }

    uint32_t sector = data_start_sector +
        ((uint32_t)cluster - 2) * bpb.sectors_per_cluster +
        (entry_index * sizeof(fat16_dir_entry_t)) / ATA_SECTOR_SIZE;
    uint32_t offset =
        (entry_index * sizeof(fat16_dir_entry_t)) % ATA_SECTOR_SIZE;
    if (!volume_read_sector(sector, sector_buffer)) {
        return -1;
    }
    memcpy(entry, sector_buffer + offset, sizeof(*entry));
    return 1;
}

static int write_directory_entry(uint32_t directory_cluster, uint32_t index,
                                 const void* entry,
                                 uint8_t* sector_buffer) {
    if (!directory_cluster && !fat32_volume) {
        return write_root_entry(index, entry, sector_buffer);
    }

    uint32_t entries_per_cluster =
        (uint32_t)bpb.sectors_per_cluster * ATA_SECTOR_SIZE /
        sizeof(fat16_dir_entry_t);
    uint32_t cluster_index = index / entries_per_cluster;
    uint32_t entry_index = index % entries_per_cluster;
    uint32_t cluster = directory_cluster ? directory_cluster : root_cluster;
    for (uint32_t i = 0; i < cluster_index; i++) {
        uint32_t next;
        if (cluster < 2 || cluster > max_cluster ||
            !read_fat_entry(cluster, &next, sector_buffer) ||
            next < 2 || next > max_cluster) {
            return 0;
        }
        cluster = next;
    }
    if (cluster < 2 || cluster > max_cluster) {
        return 0;
    }

    uint32_t sector = data_start_sector +
        ((uint32_t)cluster - 2) * bpb.sectors_per_cluster +
        (entry_index * sizeof(fat16_dir_entry_t)) / ATA_SECTOR_SIZE;
    uint32_t offset =
        (entry_index * sizeof(fat16_dir_entry_t)) % ATA_SECTOR_SIZE;
    if (!volume_read_sector(sector, sector_buffer)) {
        return 0;
    }
    memcpy(sector_buffer + offset, entry, sizeof(fat16_dir_entry_t));
    return volume_write_sector(sector, sector_buffer);
}

/* Find a free cluster, mark it end-of-chain, and zero its contents. */
static int allocate_directory_cluster(uint32_t* allocated,
                                      uint8_t* sector_buffer) {
    for (uint32_t candidate = 2; candidate <= max_cluster; candidate++) {
        uint32_t value;
        if (!read_fat_entry((uint16_t)candidate, &value, sector_buffer)) {
            return 0;
        }
        if (value) {
            continue;
        }
        if (!write_fat_entry(candidate, fat_entry_end_marker(),
                             sector_buffer)) {
            return 0;
        }

        uint32_t first_sector = data_start_sector +
            (candidate - 2) * bpb.sectors_per_cluster;
        for (uint32_t i = 0; i < bpb.sectors_per_cluster; i++) {
            memset(sector_buffer, 0, ATA_SECTOR_SIZE);
            if (!volume_write_sector(first_sector + i, sector_buffer)) {
                (void)write_fat_entry(candidate, 0, sector_buffer);
                return 0;
            }
        }
        *allocated = candidate;
        return 1;
    }
    return 0;
}

/* Link a newly allocated cluster onto a directory whose entries are full. */
static int extend_directory(uint32_t directory_cluster,
                            uint8_t* sector_buffer) {
    uint32_t tail = directory_cluster ? directory_cluster : root_cluster;
    uint32_t traversed = 0;
    while (tail >= 2 && tail <= max_cluster &&
           traversed++ < max_cluster - 1) {
        uint32_t next;
        if (!read_fat_entry(tail, &next, sector_buffer)) {
            return 0;
        }
        if (fat_entry_is_end(next)) {
            uint32_t added;
            if (!allocate_directory_cluster(&added, sector_buffer)) {
                return 0;
            }
            if (!write_fat_entry(tail, added, sector_buffer)) {
                (void)write_fat_entry(added, 0, sector_buffer);
                return 0;
            }
            return 1;
        }
        if (next < 2 || next > max_cluster) {
            return 0;
        }
        tail = next;
    }
    return 0;
}

static int release_clusters(const uint32_t* clusters, uint32_t count,
                            uint8_t* sector_buffer) {
    int success = 1;
    for (uint32_t i = 0; i < count; i++) {
        if (!write_fat_entry(clusters[i], 0, sector_buffer)) {
            success = 0;
        }
    }
    return success;
}

/* Free each cluster in a file/directory chain while preserving the next link. */
static int release_cluster_chain(uint32_t cluster, uint8_t* sector_buffer) {
    uint32_t traversed = 0;
    while (cluster >= 2 && cluster <= max_cluster &&
           traversed++ < max_cluster - 1) {
        uint32_t next;
        if (!read_fat_entry(cluster, &next, sector_buffer)) {
            return 0;
        }
        if (!write_fat_entry(cluster, 0, sector_buffer)) {
            return 0;
        }
        if (fat_entry_is_end(next)) {
            return 1;
        }
        if (next < 2 || next > max_cluster) {
            return 0;
        }
        cluster = next;
    }
    return cluster == 0;
}

static int find_file(uint32_t directory_cluster, const char* filename,
                     fat16_dir_entry_t* found,
                     uint32_t* found_index, uint8_t* sector_buffer) {
    fat16_lfn_state_t lfn_state;
    reset_lfn_state(&lfn_state);
    for (uint32_t i = 0;; i++) {
        fat16_dir_entry_t entry;
        int read_result =
            directory_entry_at(directory_cluster, i, &entry, sector_buffer);
        if (read_result < 0) {
            printf("FAT16: Could not read the directory.\n");
            return -1;
        }
        if (!read_result || entry.name[0] == 0) {
            return 0;
        }
        if ((uint8_t)entry.name[0] == 0xE5) {
            reset_lfn_state(&lfn_state);
            continue;
        }
        if (entry.attrib == FAT16_LFN_ATTRIBUTE) {
            store_lfn_part(&lfn_state, (fat16_lfn_entry_t*)&entry);
            continue;
        }
        if (entry.attrib & 0x08) {
            reset_lfn_state(&lfn_state);
            continue;
        }

        char short_name[16];
        char long_name[FAT16_LFN_MAX_LENGTH + 1];
        format_name(&entry, short_name);
        int has_long_name = decode_lfn(&lfn_state, &entry, long_name);
        reset_lfn_state(&lfn_state);
        if (filename_equal(short_name, filename) ||
            (has_long_name && filename_equal(long_name, filename))) {
            *found = entry;
            if (found_index) {
                *found_index = i;
            }
            return 1;
        }
    }
    return 0;
}

/* Walk path components from root/current directory and return the final entry. */
static int find_path_entry(const char* path, fat16_dir_entry_t* found,
                           uint32_t* parent_cluster, uint32_t* found_index,
                           uint8_t* sector_buffer) {
    if (!path || !*path) {
        return 0;
    }

    uint32_t directory_cluster =
        path[0] == '/' ? 0
                       : directory_cluster_stack[current_directory_depth];
    const char* component = path;
    while (*component == '/') {
        component++;
    }
    if (!*component) {
        return 0;
    }

    for (;;) {
        char name[FAT16_LFN_MAX_LENGTH + 1];
        size_t length = 0;
        while (component[length] && component[length] != '/') {
            if (length == FAT16_LFN_MAX_LENGTH) {
                return 0;
            }
            name[length] = component[length];
            length++;
        }
        name[length] = '\0';
        component += length;
        while (*component == '/') {
            component++;
        }
        int has_next = *component != '\0';

        if (length == 1 && name[0] == '.') {
            if (!has_next) {
                return 0;
            }
            continue;
        }
        if (length == 2 && name[0] == '.' && name[1] == '.') {
            if (directory_cluster) {
                fat16_dir_entry_t parent;
                int result = find_file(directory_cluster, "..", &parent, 0,
                                       sector_buffer);
                if (result <= 0 || !(parent.attrib & 0x10)) {
                    return result < 0 ? -1 : 0;
                }
                directory_cluster = entry_first_cluster(&parent);
            }
            if (!has_next) {
                return 0;
            }
            continue;
        }

        uint32_t index;
        int result = find_file(directory_cluster, name, found, &index,
                               sector_buffer);
        if (result <= 0) {
            return result;
        }
        if (has_next) {
            uint32_t child_cluster = entry_first_cluster(found);
            if (!(found->attrib & 0x10) || child_cluster < 2 ||
                child_cluster > max_cluster) {
                return 0;
            }
            directory_cluster = child_cluster;
            continue;
        }
        if (parent_cluster) {
            *parent_cluster = directory_cluster;
        }
        if (found_index) {
            *found_index = index;
        }
        return 1;
    }
}

/* Resolve all but the final path component for create/delete operations. */
static int resolve_parent_directory(const char* path,
                                    uint32_t* parent_cluster,
                                    const char** leaf,
                                    char* parent_path,
                                    size_t parent_path_capacity,
                                    uint8_t* sector_buffer) {
    if (!path || !*path || !parent_cluster || !leaf || !parent_path ||
        !parent_path_capacity) {
        return 0;
    }

    size_t path_length = strlen(path);
    if (path_length > FAT16_LFN_MAX_LENGTH || path[path_length - 1] == '/') {
        return 0;
    }

    const char* last_separator = 0;
    for (const char* current = path; *current; current++) {
        if (*current == '/') {
            last_separator = current;
        }
    }
    *leaf = last_separator ? last_separator + 1 : path;
    if (!**leaf) {
        return 0;
    }

    if (!last_separator) {
        *parent_cluster =
            directory_cluster_stack[current_directory_depth];
        return 1;
    }

    size_t parent_length = (size_t)(last_separator - path);
    if (!parent_length) {
        *parent_cluster = 0;
        return 1;
    }
    if (parent_length >= parent_path_capacity) {
        return 0;
    }
    memcpy(parent_path, path, parent_length);
    parent_path[parent_length] = '\0';

    fat16_dir_entry_t parent;
    int result = find_path_entry(parent_path, &parent, 0, 0, sector_buffer);
    if (result <= 0 || !(parent.attrib & 0x10) ||
        entry_first_cluster(&parent) < 2 ||
        entry_first_cluster(&parent) > max_cluster) {
        return 0;
    }
    *parent_cluster = entry_first_cluster(&parent);
    return 1;
}

const char* fat16_get_cwd(void) {
    return current_directory_path;
}

/* Change the per-filesystem current directory, handling dot and parent paths. */
void fat16_cd(const char* path) {
    uint8_t sector_buffer[ATA_SECTOR_SIZE];
    uint32_t clusters[FAT16_MAX_DIRECTORY_DEPTH + 1];
    uint16_t lengths[FAT16_MAX_DIRECTORY_DEPTH + 1];
    char new_path[FAT16_LFN_MAX_LENGTH + 1];
    if (!mounted) {
        printf("FAT16 volume is not mounted.\n");
        return;
    }
    if (!path || !*path || strlen(path) > FAT16_LFN_MAX_LENGTH) {
        printf("Usage: cd <directory>\n");
        return;
    }

    uint16_t depth = path[0] == '/' ? 0 : current_directory_depth;
    for (uint16_t i = 0; i <= depth; i++) {
        clusters[i] = path[0] == '/' ? 0 : directory_cluster_stack[i];
        lengths[i] = path[0] == '/' ? 1 : directory_path_lengths[i];
    }
    memcpy(new_path, path[0] == '/' ? "/" : current_directory_path,
           path[0] == '/' ? 2 : strlen(current_directory_path) + 1);

    const char* component = path;
    while (*component == '/') {
        component++;
    }
    while (*component) {
        char name[FAT16_LFN_MAX_LENGTH + 1];
        size_t length = 0;
        while (component[length] && component[length] != '/') {
            if (length == FAT16_LFN_MAX_LENGTH) {
                printf("FAT16: Directory name is too long.\n");
                return;
            }
            name[length] = component[length];
            length++;
        }
        name[length] = '\0';
        component += length;
        while (*component == '/') {
            component++;
        }

        if (length == 1 && name[0] == '.') {
            continue;
        }
        if (length == 2 && name[0] == '.' && name[1] == '.') {
            if (depth) {
                depth--;
                new_path[lengths[depth]] = '\0';
            }
            continue;
        }

        if (depth == FAT16_MAX_DIRECTORY_DEPTH) {
            printf("FAT16: Maximum directory depth reached.\n");
            return;
        }
        fat16_dir_entry_t entry;
        int result = find_file(clusters[depth], name, &entry, 0,
                               sector_buffer);
        if (result < 0) {
            return;
        }
        uint32_t child_cluster = entry_first_cluster(&entry);
        if (!result || !(entry.attrib & 0x10) ||
            child_cluster < 2 || child_cluster > max_cluster) {
            printf("FAT16: Directory not found: %s\n", name);
            return;
        }

        size_t path_length = strlen(new_path);
        size_t separator = path_length > 1 ? 1 : 0;
        if (path_length + separator + length > FAT16_LFN_MAX_LENGTH) {
            printf("FAT16: Current path would be too long.\n");
            return;
        }
        if (separator) {
            new_path[path_length++] = '/';
        }
        memcpy(new_path + path_length, name, length + 1);
        depth++;
        clusters[depth] = child_cluster;
        lengths[depth] = (uint16_t)strlen(new_path);
    }

    current_directory_depth = depth;
    for (uint16_t i = 0; i <= depth; i++) {
        directory_cluster_stack[i] = clusters[i];
        directory_path_lengths[i] = lengths[i];
    }
    memcpy(current_directory_path, new_path, strlen(new_path) + 1);
}

/* Create a directory entry and initialize its dot entries and cluster chain. */
void fat16_mkdir(const char* name) {
    uint8_t sector_buffer[ATA_SECTOR_SIZE];
    fat16_dir_entry_t entry;
    size_t name_length;
    uint32_t free_start;
    int needs_lfn;
    const char* leaf;
    char parent_path[FAT16_LFN_MAX_LENGTH + 1];
    char short_name[8];
    char extension[3];
    if (!mounted) {
        printf("FAT16 volume is not mounted.\n");
        return;
    }
    uint32_t parent_cluster;
    if (!resolve_parent_directory(name, &parent_cluster, &leaf, parent_path,
                                  sizeof(parent_path), sector_buffer) ||
        !valid_long_filename(leaf, &name_length)) {
        printf("Usage: mkdir <directory name>\n");
        return;
    }
    name = leaf;
    int result = find_file(parent_cluster, name, &entry, 0, sector_buffer);
    if (result < 0) {
        return;
    }
    if (result) {
        printf("FAT16: Entry already exists: %s\n", name);
        return;
    }
    if (!make_short_alias(parent_cluster, name, name_length, short_name,
                          extension, &needs_lfn, sector_buffer)) {
        printf("FAT16: Could not create a unique short filename alias.\n");
        return;
    }
    uint32_t lfn_count = needs_lfn
        ? ((uint32_t)name_length + 12) / 13
        : 0;
    result = find_free_entries(parent_cluster, lfn_count + 1, &free_start,
                               sector_buffer);
    if (result <= 0) {
        printf("FAT16: Could not find space for a directory entry.\n");
        return;
    }
    uint32_t new_cluster;
    if (!allocate_directory_cluster(&new_cluster, sector_buffer)) {
        printf("FAT16: No free clusters for the new directory.\n");
        return;
    }

    fat16_dir_entry_t dot;
    memset(&dot, 0, sizeof(dot));
    memcpy(dot.name, ".       ", 8);
    memcpy(dot.ext, "   ", 3);
    dot.attrib = 0x10;
    entry_set_first_cluster(&dot, new_cluster);
    fat16_dir_entry_t dotdot = dot;
    memcpy(dotdot.name, "..      ", 8);
    entry_set_first_cluster(&dotdot, parent_cluster);
    if (!write_directory_entry(new_cluster, 0, &dot, sector_buffer) ||
        !write_directory_entry(new_cluster, 1, &dotdot, sector_buffer)) {
        (void)release_cluster_chain(new_cluster, sector_buffer);
        printf("FAT16: Could not initialize the new directory.\n");
        return;
    }

    memset(&entry, 0, sizeof(entry));
    memcpy(entry.name, short_name, sizeof(short_name));
    memcpy(entry.ext, extension, sizeof(extension));
    entry.attrib = 0x10;
    entry_set_first_cluster(&entry, new_cluster);
    uint32_t short_entry_index = free_start + lfn_count;
    if ((needs_lfn &&
         !write_long_name_entries(parent_cluster, name, name_length,
                                  short_entry_index, &entry, sector_buffer)) ||
        !write_directory_entry(parent_cluster, short_entry_index, &entry,
                               sector_buffer)) {
        (void)release_cluster_chain(new_cluster, sector_buffer);
        printf("FAT16: Could not add the directory entry.\n");
        return;
    }
    printf("Directory created: %s\n", name);
}

static int find_free_entries(uint32_t directory_cluster, uint32_t required,
                             uint32_t* start_index,
                             uint8_t* sector_buffer) {
    for (;;) {
        uint32_t capacity =
            !directory_cluster && !fat32_volume ? bpb.root_dir_entries : 0;
        if (directory_cluster || fat32_volume) {
            uint32_t cluster =
                directory_cluster ? directory_cluster : root_cluster;
            uint32_t entries_per_cluster =
                (uint32_t)bpb.sectors_per_cluster * ATA_SECTOR_SIZE /
                sizeof(fat16_dir_entry_t);
            uint32_t clusters = 0;
            while (cluster >= 2 && cluster <= max_cluster &&
                   clusters++ < max_cluster - 1) {
                uint32_t next;
                if (!read_fat_entry(cluster, &next, sector_buffer)) {
                    return -1;
                }
                capacity += entries_per_cluster;
                if (fat_entry_is_end(next)) {
                    break;
                }
                if (next < 2 || next > max_cluster) {
                    return -1;
                }
                cluster = next;
            }
        }

        uint32_t run_start = 0;
        uint32_t run_length = 0;
        for (uint32_t i = 0; i < capacity; i++) {
            fat16_dir_entry_t entry;
            int read_result = directory_entry_at(
                directory_cluster, i, &entry, sector_buffer);
            if (read_result < 0) {
                return -1;
            }
            if (!read_result || entry.name[0] == 0 ||
                (uint8_t)entry.name[0] == 0xE5) {
                if (!run_length) {
                    run_start = i;
                }
                run_length++;
                if (run_length >= required) {
                    *start_index = run_start;
                    return 1;
                }
            } else {
                run_length = 0;
            }
        }

        if ((!directory_cluster && !fat32_volume) ||
            !extend_directory(directory_cluster, sector_buffer)) {
            return 0;
        }
    }
}

static int write_long_name_entries(uint32_t directory_cluster,
                                   const char* filename, size_t length,
                                   uint32_t short_entry_index,
                                   const fat16_dir_entry_t* short_entry,
                                   uint8_t* sector_buffer) {
    uint32_t count = (length + 12) / 13;
    if (!count) {
        return 1;
    }

    uint8_t checksum = short_name_checksum(short_entry);
    for (uint32_t i = 0; i < count; i++) {
        uint8_t order = (uint8_t)(count - i);
        fat16_lfn_entry_t entry;
        copy_lfn_part(&entry, filename, length, order, checksum);
        if (i == 0) {
            entry.order |= 0x40;
        }
        if (!write_directory_entry(directory_cluster,
                                   short_entry_index - count + i, &entry,
                                   sector_buffer)) {
            return 0;
        }
    }
    return 1;
}

void fat16_touch(const char* filename) {
    uint8_t sector_buffer[ATA_SECTOR_SIZE];
    fat16_dir_entry_t entry;
    uint32_t filename_length;
    uint32_t existing_index;
    uint32_t free_start;
    int needs_lfn;
    int result;
    const char* leaf;
    char parent_path[FAT16_LFN_MAX_LENGTH + 1];
    char name[8];
    char ext[3];

    if (!mounted) {
        printf("FAT16 volume is not mounted.\n");
        return;
    }
    uint32_t directory_cluster;
    if (!resolve_parent_directory(filename, &directory_cluster, &leaf,
                                  parent_path, sizeof(parent_path),
                                  sector_buffer) ||
        !valid_long_filename(leaf, &filename_length)) {
        printf("Usage: touch <filename> (ASCII, up to 255 characters)\n");
        return;
    }

    filename = leaf;
    result = find_file(directory_cluster, filename, &entry, &existing_index,
                       sector_buffer);
    if (result < 0) {
        return;
    }
    if (result) {
        printf("FAT16: File %s already exists.\n", filename);
        return;
    }

    if (!make_short_alias(directory_cluster, filename, filename_length,
                          name, ext, &needs_lfn, sector_buffer)) {
        printf("FAT16: Could not create a unique short filename alias.\n");
        return;
    }

    uint32_t lfn_count = needs_lfn ? (filename_length + 12) / 13 : 0;
    result = find_free_entries(directory_cluster, lfn_count + 1, &free_start,
                               sector_buffer);
    if (result < 0) {
        printf("FAT16: Could not inspect the current directory.\n");
        return;
    }
    if (!result) {
        printf("FAT16: Not enough consecutive directory entries.\n");
        return;
    }

    memset(&entry, 0, sizeof(entry));
    memcpy(entry.name, name, sizeof(name));
    memcpy(entry.ext, ext, sizeof(ext));
    entry.attrib = 0x20;
    uint32_t short_entry_index = free_start + lfn_count;
    if ((needs_lfn &&
         !write_long_name_entries(directory_cluster, filename,
                                  filename_length, short_entry_index, &entry,
                                  sector_buffer)) ||
        !write_directory_entry(directory_cluster, short_entry_index, &entry,
                               sector_buffer)) {
        printf("FAT16: Could not write the new directory entry.\n");
        return;
    }

    printf("File %s created successfully.\n", filename);
}

/* Replace or create a file by allocating clusters and writing its data chain. */
int fat16_write_file(const char* filename, const void* contents, size_t size) {
    uint8_t sector_buffer[ATA_SECTOR_SIZE];
    fat16_dir_entry_t entry;
    uint32_t filename_length;
    uint32_t entry_index = 0;
    uint32_t free_start;
    uint32_t lfn_count = 0;
    int replacing;
    int needs_lfn = 0;
    int result;
    const char* leaf;
    char parent_path[FAT16_LFN_MAX_LENGTH + 1];
    char name[8];
    char ext[3];

    if (!mounted) {
        return 0;
    }
    if ((!contents && size) || size > UINT32_MAX || !filename || !*filename) {
        return 0;
    }

    uint32_t directory_cluster =
        directory_cluster_stack[current_directory_depth];
    result = find_path_entry(filename, &entry, &directory_cluster,
                             &entry_index, sector_buffer);
    if (result < 0) {
        return 0;
    }
    replacing = result;
    if (replacing) {
        if (entry.attrib & 0x10) {
            return 0;
        }
    } else {
        if (!resolve_parent_directory(filename, &directory_cluster, &leaf,
                                      parent_path, sizeof(parent_path),
                                      sector_buffer) ||
            !valid_long_filename(leaf, &filename_length)) {
            return 0;
        }
        filename = leaf;
        result = find_file(directory_cluster, filename, &entry, &entry_index,
                           sector_buffer);
        if (result < 0 || result) {
            return 0;
        }
        if (!make_short_alias(directory_cluster, filename, filename_length,
                              name, ext,
                              &needs_lfn, sector_buffer)) {
            return 0;
        }
        lfn_count = needs_lfn ? (filename_length + 12) / 13 : 0;
        result = find_free_entries(directory_cluster, lfn_count + 1,
                                   &free_start, sector_buffer);
        if (result <= 0) {
            return 0;
        }
        entry_index = free_start + lfn_count;
        memset(&entry, 0, sizeof(entry));
        memcpy(entry.name, name, sizeof(name));
        memcpy(entry.ext, ext, sizeof(ext));
        entry.attrib = 0x20;
    }

    uint32_t data_length = (uint32_t)size;
    uint32_t cluster_size =
        (uint32_t)bpb.sectors_per_cluster * ATA_SECTOR_SIZE;
    uint32_t cluster_count =
        (data_length + (uint64_t)cluster_size - 1) / cluster_size;
    if ((uint64_t)cluster_count > max_cluster - 1) {
        return 0;
    }

    uint32_t old_first_cluster = entry_first_cluster(&entry);
    uint32_t* new_clusters = 0;
    if (cluster_count) {
        new_clusters = (uint32_t*)kmalloc(cluster_count * sizeof(uint32_t));
        if (!new_clusters) {
            return 0;
        }

        uint32_t found_clusters = 0;
        for (uint32_t cluster = 2;
             cluster <= max_cluster && found_clusters < cluster_count;
             cluster++) {
            uint32_t value;
            if (!read_fat_entry(cluster, &value, sector_buffer)) {
                kfree(new_clusters);
                return 0;
            }
            if (value == 0) {
                new_clusters[found_clusters++] = cluster;
            }
        }
        if (found_clusters != cluster_count) {
            kfree(new_clusters);
            return 0;
        }
    }

    uint32_t written_clusters = 0;
    for (; written_clusters < cluster_count; written_clusters++) {
        uint32_t next = written_clusters + 1 < cluster_count
            ? new_clusters[written_clusters + 1]
            : fat_entry_end_marker();
        if (!write_fat_entry(new_clusters[written_clusters], next,
                             sector_buffer)) {
            (void)release_clusters(new_clusters, written_clusters + 1,
                                   sector_buffer);
            kfree(new_clusters);
            return 0;
        }
    }

    uint32_t remaining = data_length;
    uint32_t data_offset = 0;
    for (uint32_t i = 0; i < cluster_count; i++) {
        uint32_t first_sector = data_start_sector +
            ((uint32_t)new_clusters[i] - 2) * bpb.sectors_per_cluster;
        for (uint32_t s = 0; s < bpb.sectors_per_cluster; s++) {
            memset(sector_buffer, 0, sizeof(sector_buffer));
            uint32_t sector_bytes = remaining > ATA_SECTOR_SIZE
                ? ATA_SECTOR_SIZE
                : remaining;
            if (sector_bytes) {
                memcpy(sector_buffer,
                       (const uint8_t*)contents + data_offset, sector_bytes);
            }
            if (!volume_write_sector(first_sector + s, sector_buffer)) {
                (void)release_clusters(new_clusters, cluster_count,
                                       sector_buffer);
                kfree(new_clusters);
                return 0;
            }
            data_offset += sector_bytes;
            remaining -= sector_bytes;
        }
    }

    entry_set_first_cluster(&entry, cluster_count ? new_clusters[0] : 0);
    entry.file_size = data_length;
    if ((!replacing && needs_lfn &&
         !write_long_name_entries(directory_cluster, filename, filename_length,
                                  entry_index, &entry, sector_buffer)) ||
        !write_directory_entry(directory_cluster, entry_index, &entry,
                               sector_buffer)) {
        if (!release_clusters(new_clusters, cluster_count, sector_buffer)) {
            kfree(new_clusters);
            return 0;
        }
        kfree(new_clusters);
        return 0;
    }

    kfree(new_clusters);
    if (replacing && old_first_cluster >= 2 &&
        !release_cluster_chain(old_first_cluster, sector_buffer)) {
        printf("FAT16: File was written, but old clusters could not be freed.\n");
        return 0;
    }
    return 1;
}

static int delete_directory_entries(uint32_t parent_cluster,
                                    uint32_t short_entry_index,
                                    uint8_t* sector_buffer) {
    uint32_t index = short_entry_index;
    for (uint32_t count = 0;
         index && count < FAT16_LFN_MAX_ENTRIES;
         count++) {
        fat16_dir_entry_t entry;
        int result = directory_entry_at(parent_cluster, index - 1, &entry,
                                        sector_buffer);
        if (result <= 0) {
            return 0;
        }
        if (entry.attrib != FAT16_LFN_ATTRIBUTE) {
            break;
        }
        entry.name[0] = (char)0xE5;
        if (!write_directory_entry(parent_cluster, index - 1, &entry,
                                   sector_buffer)) {
            return 0;
        }
        index--;
    }

    fat16_dir_entry_t entry;
    int result = directory_entry_at(parent_cluster, short_entry_index, &entry,
                                    sector_buffer);
    if (result != 1) {
        return 0;
    }
    entry.name[0] = (char)0xE5;
    return write_directory_entry(parent_cluster, short_entry_index, &entry,
                                 sector_buffer);
}

/* Remove a file's directory entries and release all clusters it owns. */
int fat16_unlink(const char* path) {
    uint8_t sector_buffer[ATA_SECTOR_SIZE];
    fat16_dir_entry_t entry;
    uint32_t parent_cluster;
    uint32_t entry_index;

    if (!mounted || !path || !*path) {
        return 0;
    }
    int result = find_path_entry(path, &entry, &parent_cluster, &entry_index,
                                sector_buffer);
    if (result != 1 || (entry.attrib & (0x01 | 0x08 | 0x10))) {
        return 0;
    }
    uint32_t first_cluster = entry_first_cluster(&entry);
    if (first_cluster == 1 || first_cluster > max_cluster) {
        return 0;
    }
    if (!delete_directory_entries(parent_cluster, entry_index,
                                  sector_buffer)) {
        return 0;
    }
    return first_cluster < 2 ||
        release_cluster_chain(first_cluster, sector_buffer);
}

/* Remove an empty directory, refusing root/current or non-empty directories. */
int fat16_rmdir(const char* path) {
    uint8_t sector_buffer[ATA_SECTOR_SIZE];
    fat16_dir_entry_t entry;
    uint32_t parent_cluster;
    uint32_t entry_index;

    if (!mounted || !path || !*path) {
        return 0;
    }
    int result = find_path_entry(path, &entry, &parent_cluster, &entry_index,
                                sector_buffer);
    uint32_t first_cluster = entry_first_cluster(&entry);
    if (result != 1 || !(entry.attrib & 0x10) ||
        first_cluster < 2 || first_cluster > max_cluster) {
        return 0;
    }
    for (uint16_t depth = 0; depth <= current_directory_depth; depth++) {
        if (directory_cluster_stack[depth] == first_cluster) {
            return 0;
        }
    }

    int empty = 0;
    uint32_t cluster = first_cluster;
    for (uint32_t traversed = 0; traversed < max_cluster - 1; traversed++) {
        uint32_t first_sector = data_start_sector +
            ((uint32_t)cluster - 2) * bpb.sectors_per_cluster;
        for (uint32_t sector = 0; sector < bpb.sectors_per_cluster; sector++) {
            if (!volume_read_sector(first_sector + sector, sector_buffer)) {
                return 0;
            }
            fat16_dir_entry_t* entries =
                (fat16_dir_entry_t*)sector_buffer;
            for (uint32_t i = 0;
                 i < ATA_SECTOR_SIZE / sizeof(fat16_dir_entry_t);
                 i++) {
                fat16_dir_entry_t* child = &entries[i];
                if (child->name[0] == 0) {
                    empty = 1;
                    break;
                }
                if ((uint8_t)child->name[0] == 0xE5 ||
                    child->attrib == FAT16_LFN_ATTRIBUTE ||
                    (child->attrib & 0x08) ||
                    (child->name[0] == '.' &&
                     (child->name[1] == ' ' || child->name[1] == '.'))) {
                    continue;
                }
                return 0;
            }
            if (empty) {
                break;
            }
        }
        if (empty) {
            break;
        }

        uint32_t next;
        if (!read_fat_entry(cluster, &next, sector_buffer)) {
            return 0;
        }
        if (fat_entry_is_end(next)) {
            empty = 1;
            break;
        }
        if (next < 2 || next > max_cluster) {
            return 0;
        }
        cluster = next;
    }
    if (!empty ||
        !delete_directory_entries(parent_cluster, entry_index,
                                  sector_buffer)) {
        return 0;
    }
    return release_cluster_chain(first_cluster, sector_buffer);
}

int fat16_is_mounted(void) {
    return mounted;
}

int fat16_is_fat32(void) {
    return mounted && fat32_volume;
}

void fat16_write(const char* filename, const char* data) {
    if (!data || !fat16_write_file(filename, data, strlen(data))) {
        printf("FAT16: Could not write file %s.\n", filename ? filename : "");
        return;
    }
    char size[16];
    inttostr(strlen(data), size);
    printf("Wrote %s (%s bytes).\n", filename, size);
}

void fat16_ls(void) {
    uint8_t sector_buffer[ATA_SECTOR_SIZE];
    fat16_lfn_state_t lfn_state;
    uint32_t directory_cluster =
        directory_cluster_stack[current_directory_depth];
    reset_lfn_state(&lfn_state);
    if (!mounted) {
        printf("FAT16 volume is not mounted.\n");
        return;
    }

    printf("Directory listing of %s:\n", current_directory_path);
    for (uint32_t i = 0;; i++) {
        fat16_dir_entry_t entry;
        int read_result =
            directory_entry_at(directory_cluster, i, &entry, sector_buffer);
        if (read_result < 0) {
            printf("FAT16: Could not read the directory.\n");
            return;
        }
        if (!read_result || entry.name[0] == 0) {
            break;
        }
        if ((uint8_t)entry.name[0] == 0xE5) {
            reset_lfn_state(&lfn_state);
            continue;
        }
        if (entry.attrib == FAT16_LFN_ATTRIBUTE) {
            store_lfn_part(&lfn_state, (fat16_lfn_entry_t*)&entry);
            continue;
        }
        if (entry.attrib & 0x08) {
            reset_lfn_state(&lfn_state);
            continue;
        }
        if (entry.name[0] == '.' &&
            (entry.name[1] == ' ' || entry.name[1] == '.')) {
            reset_lfn_state(&lfn_state);
            continue;
        }

        char name[FAT16_LFN_MAX_LENGTH + 1];
        if (!decode_lfn(&lfn_state, &entry, name)) {
            format_name(&entry, name);
        }
        reset_lfn_state(&lfn_state);
        if (entry.attrib & 0x10) {
            printf("  [DIR]  %s\n", name);
        } else {
            char size[16];
            inttostr(entry.file_size, size);
            printf("  [FILE] %s (%s bytes)\n", name, size);
        }
    }
}

static int read_file_contents(const fat16_dir_entry_t* entry,
                              uint8_t* destination, int print_contents,
                              uint8_t* sector_buffer) {
    uint32_t cluster = entry_first_cluster(entry);
    uint32_t bytes_left = entry->file_size;
    uint32_t destination_offset = 0;
    uint32_t cluster_limit = 0;
    while (bytes_left) {
        if (cluster < 2 || cluster > max_cluster ||
            ++cluster_limit > max_cluster - 1) {
            return 0;
        }

        uint32_t cluster_sector = data_start_sector +
            ((uint32_t)cluster - 2) * bpb.sectors_per_cluster;
        for (uint32_t i = 0;
             i < bpb.sectors_per_cluster && bytes_left;
             i++) {
            if (!volume_read_sector(cluster_sector + i, sector_buffer)) {
                return 0;
            }
            uint32_t chunk = bytes_left > ATA_SECTOR_SIZE
                ? ATA_SECTOR_SIZE
                : bytes_left;
            if (print_contents) {
                for (uint32_t j = 0; j < chunk; j++) {
                    terminal_putchar((char)sector_buffer[j]);
                }
            } else {
                memcpy(destination + destination_offset, sector_buffer,
                       chunk);
            }
            destination_offset += chunk;
            bytes_left -= chunk;
        }

        if (bytes_left) {
            uint32_t next_cluster;
            if (!read_fat_entry(cluster, &next_cluster, sector_buffer) ||
                fat_entry_is_end(next_cluster) || next_cluster < 2 ||
                next_cluster > max_cluster) {
                return 0;
            }
            cluster = next_cluster;
        }
    }
    return 1;
}

int fat16_stat(const char* path, uint32_t* size, uint8_t* attributes,
               uint32_t* inode) {
    uint8_t sector_buffer[ATA_SECTOR_SIZE];
    fat16_dir_entry_t entry;
    if (!mounted || !path || !*path) {
        return 0;
    }

    const char* component = path;
    while (*component == '/') {
        component++;
    }
    if (!*component) {
        if (size) {
            *size = 0;
        }
        if (attributes) {
            *attributes = 0x10;
        }
        if (inode) {
            *inode = 1;
        }
        return 1;
    }

    uint32_t entry_index;
    int result = find_path_entry(path, &entry, 0, &entry_index,
                                 sector_buffer);
    if (result <= 0) {
        return 0;
    }
    if (size) {
        *size = entry.attrib & 0x10 ? 0 : entry.file_size;
    }
    if (attributes) {
        *attributes = entry.attrib;
    }
    if (inode) {
        *inode = entry_index + 2;
    }
    return 1;
}

/* Allocate a contiguous result buffer and read the complete file into it. */
int fat16_load_file(const char* path, void** contents, size_t* size) {
    uint8_t sector_buffer[ATA_SECTOR_SIZE];
    fat16_dir_entry_t entry;
    if (contents) {
        *contents = 0;
    }
    if (size) {
        *size = 0;
    }
    if (!mounted) {
        return 0;
    }
    if (!path || !*path || !contents || !size) {
        return 0;
    }

    int result = find_path_entry(path, &entry, 0, 0, sector_buffer);
    if (result < 0) {
        return 0;
    }
    if (!result || (entry.attrib & 0x10)) {
        return 0;
    }

    uint8_t* data = (uint8_t*)kmalloc(entry.file_size ? entry.file_size : 1);
    if (!data) {
        return 0;
    }
    if (!read_file_contents(&entry, data, 0, sector_buffer)) {
        kfree(data);
        return 0;
    }
    *contents = data;
    *size = entry.file_size;
    return 1;
}

void fat16_cat(const char* filename) {
    uint8_t sector_buffer[ATA_SECTOR_SIZE];
    fat16_dir_entry_t entry;
    if (!mounted) {
        printf("FAT16 volume is not mounted.\n");
        return;
    }
    if (!filename || !*filename) {
        printf("Usage: cat <filename>\n");
        return;
    }

    int result = find_path_entry(filename, &entry, 0, 0, sector_buffer);
    if (result < 0) {
        return;
    }
    if (!result || (entry.attrib & 0x10)) {
        printf("File not found: %s\n", filename);
        return;
    }
    if (!read_file_contents(&entry, 0, 1, sector_buffer)) {
        printf("\nFAT16: Could not read file data or cluster chain.\n");
        return;
    }
    printf("\n");
}
