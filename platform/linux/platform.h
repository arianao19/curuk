#ifndef CURUK_PLATFORM_LINUX_H
#define CURUK_PLATFORM_LINUX_H

#include <stdbool.h>

void platform_init_x11(int argc, char **argv);
bool platform_init_wayland(int argc, char **argv);

#endif /* CURUK_PLATFORM_LINUX_H */
