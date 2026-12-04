#ifndef _KERNEL_INSTALLER_H
#define _KERNEL_INSTALLER_H

#include <stdint.h>

int kernel_installer_available(void);
int kernel_installer_install(void);
int kernel_builtin_app(const char* path, const void** data, uint32_t* size);
int kernel_desktop_autostart(void);

#endif
