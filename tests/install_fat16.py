#!/usr/bin/env python3

import os
import struct
import sys


def fail(message):
    raise SystemExit("install_fat16.py: " + message)


def install(image_path, source_path, destination_name):
    """Install or replace one 8.3 root entry and its cluster chain."""
    if os.path.basename(destination_name) != destination_name:
        fail("destination must be a root-level 8.3 filename")
    name, separator, extension = destination_name.upper().partition(".")
    if (not name or len(name) > 8 or not separator or
            not extension or len(extension) > 3 or
            not name.isalnum() and any(c not in "$%'-_@~`!(){}^#&" for c in name) or
            not extension.isalnum() and any(c not in "$%'-_@~`!(){}^#&" for c in extension)):
        fail("unsupported destination filename: " + destination_name)

    payload = open(source_path, "rb").read()
    with open(image_path, "r+b") as image:
        boot = image.read(512)
        bytes_per_sector = struct.unpack_from("<H", boot, 11)[0]
        sectors_per_cluster = boot[13]
        reserved_sectors = struct.unpack_from("<H", boot, 14)[0]
        fat_count = boot[16]
        root_entry_count = struct.unpack_from("<H", boot, 17)[0]
        sectors_per_fat = struct.unpack_from("<H", boot, 22)[0]
        if (bytes_per_sector != 512 or not sectors_per_cluster or
                not fat_count or not root_entry_count or not sectors_per_fat):
            fail("image does not contain a supported FAT16 volume")

        root_sector = reserved_sectors + fat_count * sectors_per_fat
        root_sectors = (root_entry_count * 32 + bytes_per_sector - 1) // bytes_per_sector
        data_sector = root_sector + root_sectors
        image.seek(reserved_sectors * bytes_per_sector)
        fat = bytearray(image.read(sectors_per_fat * bytes_per_sector))
        cluster_bytes = bytes_per_sector * sectors_per_cluster
        clusters_needed = (len(payload) + cluster_bytes - 1) // cluster_bytes

        image.seek(root_sector * bytes_per_sector)
        root = bytearray(image.read(root_sectors * bytes_per_sector))
        short_name = name.ljust(8).encode("ascii") + extension.ljust(3).encode("ascii")
        existing = None
        free_slot = None
        for offset in range(0, len(root), 32):
            first = root[offset]
            if first in (0, 0xE5):
                if free_slot is None:
                    free_slot = offset
                if first == 0:
                    break
                continue
            if root[offset:offset + 11] == short_name:
                existing = offset
                break
        slot = existing if existing is not None else free_slot
        if slot is None:
            fail("FAT16 root directory is full")

        clusters = []
        if clusters_needed:
            for cluster in range(2, len(fat) // 2):
                if struct.unpack_from("<H", fat, cluster * 2)[0] == 0:
                    clusters.append(cluster)
                    if len(clusters) == clusters_needed:
                        break
            if len(clusters) != clusters_needed:
                fail("not enough free FAT16 clusters")

        for offset in range(0, len(root), 32):
            if root[offset:offset + 11] == short_name:
                old_cluster = struct.unpack_from("<H", root, offset + 26)[0]
                seen = set()
                while 2 <= old_cluster < len(fat) // 2 and old_cluster not in seen:
                    seen.add(old_cluster)
                    following = struct.unpack_from("<H", fat, old_cluster * 2)[0]
                    struct.pack_into("<H", fat, old_cluster * 2, 0)
                    if following >= 0xFFF8:
                        break
                    old_cluster = following

        for index, cluster in enumerate(clusters):
            following = clusters[index + 1] if index + 1 < len(clusters) else 0xFFFF
            struct.pack_into("<H", fat, cluster * 2, following)
        for copy in range(fat_count):
            image.seek((reserved_sectors + copy * sectors_per_fat) * bytes_per_sector)
            image.write(fat)

        entry = bytearray(32)
        entry[:11] = short_name
        entry[11] = 0x20
        if clusters:
            struct.pack_into("<H", entry, 26, clusters[0])
        struct.pack_into("<I", entry, 28, len(payload))
        root[slot:slot + 32] = entry
        image.seek(root_sector * bytes_per_sector)
        image.write(root)

        padded = payload + bytes(clusters_needed * cluster_bytes - len(payload))
        for index, cluster in enumerate(clusters):
            sector = data_sector + (cluster - 2) * sectors_per_cluster
            image.seek(sector * bytes_per_sector)
            start = index * cluster_bytes
            image.write(padded[start:start + cluster_bytes])


if len(sys.argv) < 3:
    fail("usage: install_fat16.py IMAGE DESTINATION=SOURCE [DESTINATION=SOURCE ...]")

image_path = sys.argv[1]
for argument in sys.argv[2:]:
    if "=" not in argument:
        fail("expected DESTINATION=SOURCE, got " + argument)
    destination, source = argument.split("=", 1)
    install(image_path, source, destination)
