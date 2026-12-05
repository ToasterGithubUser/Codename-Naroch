#!/usr/bin/env python3

import os
import struct
import sys

SECTOR_SIZE = 512
PARTITION_START = 2048
IMAGE_MIB = 128


def fail(message):
    raise SystemExit("create_fat32.py: " + message)


def create(path):
    """Write a small, boot-sector-valid FAT32 fixture with partition 2048."""
    total_sectors = IMAGE_MIB * 1024 * 1024 // SECTOR_SIZE
    partition_sectors = total_sectors - PARTITION_START
    reserved_sectors = 32
    fat_count = 2
    sectors_per_cluster = 1
    fat_sectors = 1
    while True:
        cluster_count = (
            partition_sectors - reserved_sectors - fat_count * fat_sectors
        ) // sectors_per_cluster
        required = (cluster_count + 2) * 4
        required_sectors = (required + SECTOR_SIZE - 1) // SECTOR_SIZE
        if required_sectors == fat_sectors:
            break
        fat_sectors = required_sectors
    if cluster_count < 65525:
        fail("fixture is too small to be FAT32")

    with open(path, "wb") as image:
        image.truncate(total_sectors * SECTOR_SIZE)
        mbr = bytearray(SECTOR_SIZE)
        partition = struct.pack(
            "<B3sB3sII", 0, b"\xfe\xff\xff", 0x0C, b"\xfe\xff\xff",
            PARTITION_START, partition_sectors
        )
        mbr[446:462] = partition
        struct.pack_into("<H", mbr, 510, 0xAA55)
        image.seek(0)
        image.write(mbr)

        boot = bytearray(SECTOR_SIZE)
        boot[:3] = b"\xeb\x58\x90"
        boot[3:11] = b"NAROCH  "
        struct.pack_into("<H", boot, 11, SECTOR_SIZE)
        boot[13] = sectors_per_cluster
        struct.pack_into("<H", boot, 14, reserved_sectors)
        boot[16] = fat_count
        struct.pack_into("<H", boot, 17, 0)
        struct.pack_into("<H", boot, 19, 0)
        boot[21] = 0xF8
        struct.pack_into("<H", boot, 22, 0)
        struct.pack_into("<HH", boot, 24, 63, 255)
        struct.pack_into("<I", boot, 28, PARTITION_START)
        struct.pack_into("<I", boot, 32, partition_sectors)
        struct.pack_into("<I", boot, 36, fat_sectors)
        struct.pack_into("<I", boot, 44, 2)
        struct.pack_into("<HH", boot, 48, 1, 6)
        boot[64] = 0x80
        boot[66] = 0x29
        struct.pack_into("<I", boot, 67, 0x4E41524F)
        boot[71:82] = b"NAROCH     "
        boot[82:90] = b"FAT32   "
        struct.pack_into("<H", boot, 510, 0xAA55)

        start = PARTITION_START * SECTOR_SIZE
        image.seek(start)
        image.write(boot)
        image.seek(start + 6 * SECTOR_SIZE)
        image.write(boot)

        fsinfo = bytearray(SECTOR_SIZE)
        struct.pack_into("<I", fsinfo, 0, 0x41615252)
        struct.pack_into("<I", fsinfo, 484, 0x61417272)
        struct.pack_into("<I", fsinfo, 488, cluster_count - 1)
        struct.pack_into("<I", fsinfo, 492, 3)
        struct.pack_into("<I", fsinfo, 508, 0xAA550000)
        image.seek(start + SECTOR_SIZE)
        image.write(fsinfo)
        image.seek(start + 7 * SECTOR_SIZE)
        image.write(fsinfo)

        first_fat = start + reserved_sectors * SECTOR_SIZE
        fat_start = struct.pack("<III", 0x0FFFFFF8, 0xFFFFFFFF, 0x0FFFFFFF)
        for copy in range(fat_count):
            image.seek(first_fat + copy * fat_sectors * SECTOR_SIZE)
            image.write(fat_start)


if len(sys.argv) != 2:
    fail("usage: create_fat32.py OUTPUT_IMAGE")
if os.path.exists(sys.argv[1]):
    fail("output already exists: " + sys.argv[1])
create(sys.argv[1])
