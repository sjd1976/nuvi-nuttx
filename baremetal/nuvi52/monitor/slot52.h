/* Where the unmodified copy of the original firmware lives on the 52, and the RAM it is staged in.  512-byte eMMC
 * sectors; region 0x0e starts at 0x3600 (13824).
 *
 *   0x3600   our image (monitor + NuttX); the update buffer (9 MB) keeps it far below the slot
 *   0xb5ff   slot header, 0xb600.. original image (19,523 sectors for 4.00): 16 MB into the region
 *   0x17700  /dev/fwupdate test area (96000) */
#ifndef SLOT52_H
#define SLOT52_H
#define REGION_FIRST 0x3600u
#define REGION_END   0x1c600u
#define SLOT_FIRST   0xb5ffu
#define SLOT_END     0x10298u
#define SLOT_IMG_MAX ((SLOT_END - SLOT_FIRST - 1) * 512u)
_Static_assert(REGION_FIRST < SLOT_FIRST && SLOT_FIRST < SLOT_END && SLOT_END < REGION_END, "slot inside region 0x0e");

/* RAM: the area NuttX is started in, above the monitor and its payload */
#define STAGE_HDR    0x10802000u
#define STAGE_IMG    (STAGE_HDR + DB_HDR_SIZE)
#define TRAMP_ADDR   0x11700000u
#define STOCK_LOAD   0x10032000u
_Static_assert(STAGE_IMG + SLOT_IMG_MAX <= 0x11300000u, "staging area must end below the RAM-linked monitor");
static const struct db_dev db_dev52 = { 1613, STOCK_LOAD, SLOT_IMG_MAX };

/* 4.00 keeps its fonts and pictures behind the program and reads them from flash through a region alias; the word at
 * GIR_PATCH is that alias's offset in region 0x0e.  In the RAM copy it is set to where the slot really is. */
#define STOCK_CRC    0x40eb204cu                   /* 4.00, HWID 1613: the only image accepted */
#define GIR_PATCH    0x46110u
#define GIR_OLD      0x592348u
#define GIR_NEW      ((SLOT_FIRST + 1 - REGION_FIRST) * 512u + GIR_OLD)
_Static_assert(GIR_NEW == 0x1592348u, "resource offset");

/* Garmin's preboot loader (boot block image B), read only: the X-Loader copies these sectors to 0x10000200.  Only the
 * 3.80 one of this unit is accepted (crc32 up to and including its 0xA55A marker). */
#define LOADER_FIRST 0x100u
#define LOADER_SECT  349u
#define LOADER_LOAD  0x10000200u
#define LOADER_CLEN  0x2b950u
#define LOADER_CRC   0x21e955b3u
_Static_assert(LOADER_LOAD + LOADER_SECT * 512u <= STOCK_LOAD && LOADER_SECT * 512u % 32 == 0, "loader's place");

/* The preboot loader's own checks (+4 marker, +0x10 length with "LEND" there, +8 HWID), and the image is the known one */
static inline int db_check_image_52(const volatile uint32_t *img, const struct db_dev *d, const struct db_slot *s)
{
  const volatile uint16_t *hw = (const volatile uint16_t *)img;
  uint32_t end = img[1] - d->load, id = img[2] - d->load, len = img[4];
  if (s->crc != STOCK_CRC || len != s->copy_len || (len & 3) || len > s->len - 4 || (end & 1) || end > s->len - 2 ||
      (id & 1) || id > len - 2)
    return DB_BAD_IMAGE;
  return hw[end / 2] == 0xa55a && hw[id / 2] == d->hwid && img[len / 4] == 0x444e454cu && img[GIR_PATCH / 4] == GIR_OLD ?
         DB_OK : DB_BAD_IMAGE;
}
#endif
