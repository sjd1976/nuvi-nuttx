/* The start menu's real NAND reader (nand_ro.h of the new or old version), used like boot_nuttx() / boot_garmin() do.
 * The complete real menu runs in menuemu.c. */
#include <stdint.h>
#include <string.h>
#include "nand_ro_sim.h"
struct slot_hdr { char magic[8]; uint32_t version, flags, load_addr, raw_len, raw_crc32, comp_len, comp_crc32; char label[28]; };
static uint32_t crc(const uint8_t *p, uint32_t n)
{
  static uint32_t t[256]; uint32_t c = ~0u;
  if (!t[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t x = i; for (int k = 0; k < 8; k++) x = (x >> 1) ^ (0xedb88320u & (0u - (x & 1))); t[i] = x; }
  while (n--) c = (c >> 8) ^ t[(c ^ *p++) & 255];
  return ~c;
}
int MENU(uint32_t blk, const char *magic, uint8_t *out, uint32_t *len)
{
  struct nand_geom g; struct slot_hdr h;
  if (nand_ro_init(&g) || g.page_sz != 2048 || g.oob_sz != 64 || g.ppb != 64) return -1;
  if (nand_ro_read(&g, blk, 0, (uint8_t *)&h, sizeof h, 0) || memcmp(h.magic, magic, 8)) return -1;
  if (h.flags != 1 || !h.comp_len || h.comp_len > 0x3d0000) return -2;
  if (nand_ro_read(&g, blk, sizeof h, out, h.comp_len, 0)) return -3;
  *len = h.comp_len;
  return crc(out, h.comp_len) == h.comp_crc32 ? 0 : -4;
}
