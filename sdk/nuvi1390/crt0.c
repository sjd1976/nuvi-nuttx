/****************************************************************************
 * sdk/nuvi1390/crt0.c
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Minimal ARM flat-build entry point for standalone NuttX ELF apps.
 ****************************************************************************/

#include <nuttx/config.h>
#include <stdlib.h>

#if !defined(CONFIG_ARCH_BOARD_NUVI1390) || !defined(CONFIG_NUVI1390_SYMTAB)
#  error "NUTTX_DIR must be configured for nuvi1390:home (ABI structs like pthread_mutex_t depend on config.h)"
#endif

extern int main(int argc, char *argv[]);

void _start(int argc, char *argv[])
{
  exit(main(argc, argv));
}
