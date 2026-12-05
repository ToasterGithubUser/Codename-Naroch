#ifndef _KERNEL_INSTALLER_H
#define _KERNEL_INSTALLER_H

#include <stdint.h>

/* Built-in installer state, embedded applications, and desktop startup. */
int kernel_installer_available(void);
int kernel_installer_install(void);
/* Look up an embedded application and expose its image size by reference. */
int kernel_builtin_app(const char* path, const void** data, uint32_t* size);
int kernel_desktop_autostart(void);

#endif
