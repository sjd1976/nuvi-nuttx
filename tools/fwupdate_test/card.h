/* Simulated card for test.c: sectors in a sparse window, a log of every
 * access, injected faults. */
#pragma once
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>
#include <nuttx/config.h>
#include <nuttx/fs/fs.h>
#include <nuttx/fs/ioctl.h>
int card_read(uint32_t sector, uint32_t *buf);
int card_write(uint32_t sector, const uint32_t *buf);
int lock_card(void);
void unlock_card(void);
void hold(bool on);
extern bool g_fwu_window;
void unit_init(void);
