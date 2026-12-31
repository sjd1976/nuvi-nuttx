/* Simulated raw NAND (0x70 blocks of 64 pages of 2048+64 bytes) behind the three bus addresses the code uses.
 * It lives in shared memory, so a child process can be "switched off" in the middle of a write. */
#pragma once
#include <nuttx/config.h>
#include <nuttx/fs/fs.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#define NBLK 0x70
#ifdef UNIT350                    /* first block of region 0x0e, LCD timing, magic of the slots */
#define RGN 0x1b
#define LCD_OWN 239
#define LCD_OTHER 319
#define PRE "NV35"
#else
#define RGN 0x17
#define LCD_OWN 319
#define LCD_OTHER 239
#define PRE "NV20"
#endif
#define SLOTA (RGN + 1)
#define CFG (RGN + 16)
#define SLOTB (RGN + 24)
#define PG 2112
struct sim
{
  uint8_t cell[NBLK][64][PG];
  uint8_t progs[NBLK][64];        /* since the last erase */
  uint8_t flipped[NBLK][64];      /* test flipped bits here since the last erase */
  uint8_t failblk[NBLK];          /* 1 = program and erase report failure, 2 = one bit stays 0 without a report */
  uint32_t nread, nprog, nerase;
  uint32_t broken;                /* rules broken */
  uint32_t cut;                   /* power goes at this program or erase from now (0 = never) */
  uint32_t ncorr, nuncorr;        /* driver log lines */
  uint32_t progress;              /* for the tests */
};
extern struct sim *S;
extern bool sim_quiet;
extern uint32_t sim_lcd;
extern uint8_t sim_id[5];
void sim_init(void);
void sim_reboot(void);
void sim_erase_all(void);
void sim_save(const char *path);
void rule(const char *what, uint32_t v);
uint32_t rnd(void);
void rnd_seed(uint32_t s);
/* Write like Garmin's preboot loader: page number in spare bytes 0..2, junk 0 = rest ff, 1 = rest random. */
void loader_write(uint32_t blk, const uint8_t *d, uint32_t len, int junk);
void flip(uint32_t blk, uint32_t page, uint32_t bit);
struct drv { struct mtd_dev_s *mtd; const struct file_operations *fwu; int ret; };
struct drv drv_new(void);
struct drv drv_old(void);
/* What the menu does with a slot up to the CRC: 0 = accepted, data in out */
int menu_new(uint32_t blk, const char *magic, uint8_t *out, uint32_t *len);
int menu_old(uint32_t blk, const char *magic, uint8_t *out, uint32_t *len);
extern int have_old;
