#!/usr/bin/env python3

import os
import struct
import sys

SECTOR_SIZE = 512
EOC = 0x0FFFFFFF


def fail(message):
    raise SystemExit("install_fat32.py: " + message)


def install(image_path, source_path, destination_name):
    """Install or replace a 8.3 root entry, supporting MBR-backed FAT32."""
    name, separator, extension = destination_name.upper().partition(".")
    if (not name or len(name) > 8 or not separator or
            not extension or len(extension) > 3 or
            not name.isalnum() or not extension.isalnum()):
        fail("destination must be a root-level 8.3 filename")

    payload = open(source_path, "rb").read()
    with open(image_path, "r+b") as image:
        mbr = image.read(SECTOR_SIZE)
        partitions = []
        for offset in range(446, 510, 16):
            entry = mbr[offset:offset + 16]
            if entry[4] in (0x0B, 0x0C):
                start, count = struct.unpack_from("<II", entry, 8)
                partitions.append((start, count))
        if partitions:
            volume_start, partition_count = partitions[0]
        else:
            volume_start, partition_count = 0, len(mbr) // SECTOR_SIZE
            image.seek(0, os.SEEK_END)
            partition_count = image.tell() // SECTOR_SIZE

        image.seek(volume_start * SECTOR_SIZE)
        boot = image.read(SECTOR_SIZE)
        bytes_per_sector = struct.unpack_from("<H", boot, 11)[0]
        sectors_per_cluster = boot[13]
        reserved_sectors = struct.unpack_from("<H", boot, 14)[0]
        fat_count = boot[16]
        root_entries = struct.unpack_from("<H", boot, 17)[0]
        fat16_sectors = struct.unpack_from("<H", boot, 22)[0]
        fat32_sectors = struct.unpack_from("<I", boot, 36)[0]
        root_cluster = struct.unpack_from("<I", boot, 44)[0] & 0x0FFFFFFF
        total_sectors = (struct.unpack_from("<H", boot, 19)[0] or
                         struct.unpack_from("<I", boot, 32)[0])
        if (bytes_per_sector != SECTOR_SIZE or not sectors_per_cluster or
                not fat_count or root_entries or fat16_sectors or
                not fat32_sectors or root_cluster < 2):
            fail("image does not contain a supported FAT32 volume")
        if total_sectors > partition_count:
            fail("volume extends beyond its partition")

        fat_bytes = fat32_sectors * SECTOR_SIZE
        cluster_bytes = SECTOR_SIZE * sectors_per_cluster
        data_sector = reserved_sectors + fat_count * fat32_sectors
        max_clusters = (total_sectors - data_sector) // sectors_per_cluster + 2

        def read_cluster(cluster):
            """Read one cluster relative to the FAT32 partition start."""
            sector = data_sector + (cluster - 2) * sectors_per_cluster
            image.seek((volume_start + sector) * SECTOR_SIZE)
            return image.read(cluster_bytes)

        def write_cluster(cluster, data):
            sector = data_sector + (cluster - 2) * sectors_per_cluster
            image.seek((volume_start + sector) * SECTOR_SIZE)
            image.write(data)

        fat_start = volume_start + reserved_sectors
        image.seek(fat_start * SECTOR_SIZE)
        fat = bytearray(image.read(fat_bytes))
        if len(fat) != fat_bytes:
            fail("truncated FAT")

        def fat_get(cluster):
            """Mask reserved FAT32 high nibble values from a cluster entry."""
            return struct.unpack_from("<I", fat, cluster * 4)[0] & 0x0FFFFFFF

        def fat_set(cluster, value):
            prior = struct.unpack_from("<I", fat, cluster * 4)[0]
            struct.pack_into("<I", fat, cluster * 4,
                             (prior & 0xF0000000) | (value & 0x0FFFFFFF))

        def release_chain(cluster):
            """Release an existing file chain before replacing its directory entry."""
            visited = set()
            while 2 <= cluster < max_clusters and cluster not in visited:
                visited.add(cluster)
                following = fat_get(cluster)
                fat_set(cluster, 0)
                if following >= 0x0FFFFFF8:
                    return
                cluster = following

        root = bytearray(read_cluster(root_cluster))
        short_name = name.ljust(8).encode("ascii") + extension.ljust(3).encode("ascii")
        slot = None
        old_cluster = 0
        for offset in range(0, len(root), 32):
            if root[offset:offset + 11] == short_name:
                slot = offset
                old_cluster = (
                    struct.unpack_from("<H", root, offset + 20)[0] << 16
                ) | struct.unpack_from("<H", root, offset + 26)[0]
                release_chain(old_cluster)
                break
            if slot is None and root[offset] in (0, 0xE5):
                slot = offset
        if slot is None:
            fail("FAT32 root directory cluster is full")

        clusters_needed = (len(payload) + cluster_bytes - 1) // cluster_bytes
        clusters = []
        for cluster in range(2, max_clusters):
            if fat_get(cluster) == 0:
                clusters.append(cluster)
                if len(clusters) == clusters_needed:
                    break
        if len(clusters) != clusters_needed:
            fail("not enough free FAT32 clusters")

        for index, cluster in enumerate(clusters):
            fat_set(cluster, clusters[index + 1] if index + 1 < len(clusters) else EOC)
        for copy in range(fat_count):
            image.seek((fat_start + copy * fat32_sectors) * SECTOR_SIZE)
            image.write(fat)

        padded = payload + bytes(clusters_needed * cluster_bytes - len(payload))
        for index, cluster in enumerate(clusters):
            start = index * cluster_bytes
            write_cluster(cluster, padded[start:start + cluster_bytes])

        entry = bytearray(32)
        entry[:11] = short_name
        entry[11] = 0x20
        if clusters:
            struct.pack_into("<H", entry, 20, clusters[0] >> 16)
            struct.pack_into("<H", entry, 26, clusters[0] & 0xFFFF)
        struct.pack_into("<I", entry, 28, len(payload))
        root[slot:slot + 32] = entry
        write_cluster(root_cluster, root)


if len(sys.argv) < 3:
    fail("usage: install_fat32.py IMAGE DESTINATION=SOURCE [...]")
for argument in sys.argv[2:]:
    if "=" not in argument:
        fail("expected DESTINATION=SOURCE, got " + argument)
    destination, source = argument.split("=", 1)
    install(sys.argv[1], source, destination)
