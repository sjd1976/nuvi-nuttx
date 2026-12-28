/****************************************************************************
 * sdk/nuvi1390/crt0.c
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Minimal ARM flat-build entry point for standalone NuttX ELF apps.
 ****************************************************************************/

#include <nuttx/config.h>
#include <stdlib.h>

#ifndef CONFIG_NUVI_SYMTAB
#  error "NUTTX_DIR must be configured for the unit: nuvi1390:home or nuvi52:usbdrive (ABI structs like pthread_mutex_t depend on config.h)"
#endif

extern int main(int argc, char *argv[]);

void _start(int argc, char *argv[])
{
  exit(main(argc, argv));
}
