/* Start NuttX from the SD card: IMG_NAME (main.c) in the root folder of the first FAT32 partition.
 * File: one 512-byte header (struct imghdr), then the program for 0x10100000.  Read only.
 * Card host: OMAP MMC/SD at 0xfffb7800 (TI SPRU765), polled; same sequence as omap16xx_sdcard.c. */
#include <stdint.h>

#define IMG_MAGIC1 0x474d4930u                     /* "0IMG" */
struct imghdr { uint32_t magic0, magic1, len, crc, addr; char version[44]; };

static int sd_read(uint32_t sector, uint8_t *buf, unsigned n);     /* absolute sectors, n <= 128, 0 = ok */

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }

struct vol { uint32_t fat, data, clusters, spc; };
struct file { uint32_t cluster, size, skip; };                     /* skip = sectors used in this cluster */
static struct vol vol;
static uint8_t secbuf[512], fatbuf[512];
static uint32_t fat_sector;

static int cluster_ok(uint32_t c) { return c >= 2 && c - 2 < vol.clusters; }
static uint32_t cluster_sector(uint32_t c) { return vol.data + (c - 2) * vol.spc; }
static uint32_t next_cluster(uint32_t c)                           /* 0 = read error */
{
  uint32_t s = vol.fat + c / 128;
  if (s != fat_sector) {
    fat_sector = 0;
    if (sd_read(s, fatbuf, 1)) return 0;
    fat_sector = s;
  }
  return le32(fatbuf + 4 * (c % 128)) & 0x0fffffff;
}

/* 0 = found; 2 no FAT32, 3 no such file, 4 read error */
static int find_file(const char *name83, struct file *f)
{
  uint32_t first = 0, c, n;
  fat_sector = 0;
  if (sd_read(0, secbuf, 1)) return 4;
  if (secbuf[510] != 0x55 || secbuf[511] != 0xaa) return 2;
  if (secbuf[0] != 0xeb && secbuf[0] != 0xe9) {
    first = le32(secbuf + 446 + 8);
    if (!secbuf[446 + 4] || !first) return 2;
    if (sd_read(first, secbuf, 1)) return 4;
    if (secbuf[510] != 0x55 || secbuf[511] != 0xaa) return 2;
  }
  vol.spc = secbuf[13];
  if (le16(secbuf + 11) != 512 || !vol.spc || (vol.spc & (vol.spc - 1)) || !secbuf[16] || le16(secbuf + 22)) return 2;
  uint32_t meta = le16(secbuf + 14) + secbuf[16] * le32(secbuf + 36), total = le32(secbuf + 32);
  if (total <= meta) return 2;
  vol.fat = first + le16(secbuf + 14);
  vol.data = first + meta;
  vol.clusters = (total - meta) / vol.spc;
  c = le32(secbuf + 44);
  for (n = 0; cluster_ok(c) && n < 256; n++) {
    for (uint32_t s = 0; s < vol.spc; s++) {
      if (sd_read(cluster_sector(c) + s, secbuf, 1)) return 4;
      for (const uint8_t *e = secbuf; e < secbuf + 512; e += 32) {
        int i = 0;
        if (e[0] == 0) return 3;
        if (e[0] == 0xe5 || (e[11] & 0x18)) continue;              /* deleted, folder, label, long name */
        while (i < 11 && e[i] == (uint8_t)name83[i]) i++;
        if (i < 11) continue;
        f->cluster = le16(e + 20) << 16 | le16(e + 26);
        f->size = le32(e + 28);
        f->skip = 0;
        return 0;
      }
    }
    if (!(c = next_cluster(c))) return 4;
  }
  return 3;
}

/* The next sectors in one go: as many as lie together, at most n (<= 128).  Returns the count, 0 = error. */
static unsigned read_next(struct file *f, uint8_t *buf, unsigned n)
{
  if (!cluster_ok(f->cluster)) return 0;
  uint32_t start = cluster_sector(f->cluster) + f->skip;
  unsigned got = 0;
  while (got < n) {
    unsigned k = vol.spc - f->skip;
    if (k > n - got) k = n - got;
    got += k; f->skip += k;
    if (f->skip == vol.spc) {
      uint32_t c = next_cluster(f->cluster), old = f->cluster;
      if (!c) return 0;
      f->cluster = c; f->skip = 0;
      if (c != old + 1) break;                                     /* end of file or a gap */
    }
  }
  return sd_read(start, buf, got) ? 0 : got;
}
