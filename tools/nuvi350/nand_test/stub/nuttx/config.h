/* Just enough of NuttX to compile omap16xx_nand.c, lfs_vfs.c's block functions and littlefs on a PC. */
#pragma once
#include <stdint.h>
#include <string.h>
#include <sys/types.h>
#define FAR
#define CODE
#define OK 0
#define UNUSED(a) ((void)(a))
#define aligned_data(n) __attribute__((aligned(n)))
#define CONFIG_OMAP16XX_FWUPDATE 1
#define CONFIG_RAM_START 0x10100000
#define CONFIG_RAM_SIZE  0x01b00000
