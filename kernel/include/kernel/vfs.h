#ifndef _KERNEL_VFS_H
#define _KERNEL_VFS_H

#include <stddef.h>

/* Kernel virtual filesystem API and FAT-backed mount/format operations. */
#define VFS_PATH_MAX 255

void vfs_init(void);
int vfs_is_mounted(void);
int vfs_format_fat16(void);
int vfs_format_fat32(void);
int vfs_install_fat32(const void* kernel, size_t kernel_size,
                      const void* grub_boot, size_t grub_boot_size,
                      const void* grub_core, size_t grub_core_size,
                      const void* desktop, size_t desktop_size,
                      const void* terminal, size_t terminal_size,
                      const void* client, size_t client_size);
int vfs_resolve_path(const char* path, char* resolved, size_t capacity);
const char* vfs_getcwd(void);
void vfs_list(void);
void vfs_chdir(const char* path);
void vfs_mkdir(const char* path);
void vfs_touch(const char* path);
void vfs_cat(const char* path);
void vfs_write_text(const char* path, const char* data);
/* Read a mounted file and allocate caller-owned contents; caller frees contents. */
int vfs_read_file(const char* path, void** contents, size_t* size);
int vfs_stat(const char* path, uint32_t* size, uint8_t* attributes,
             uint32_t* inode);
int vfs_write_file(const char* path, const void* contents, size_t size);
int vfs_unlink(const char* path);
int vfs_rmdir(const char* path);
int vfs_track_open(const char* path);
void vfs_track_close(const char* path);

#endif
