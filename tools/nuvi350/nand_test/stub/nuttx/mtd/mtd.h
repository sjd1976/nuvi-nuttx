#pragma once
#include <nuttx/config.h>
#include <nuttx/fs/ioctl.h>
struct mtd_geometry_s { uint32_t blocksize, erasesize, neraseblocks; };
struct mtd_dev_s
{
  int (*erase)(struct mtd_dev_s *, off_t, size_t);
  ssize_t (*bread)(struct mtd_dev_s *, off_t, size_t, uint8_t *);
  ssize_t (*bwrite)(struct mtd_dev_s *, off_t, size_t, const uint8_t *);
  ssize_t (*read)(struct mtd_dev_s *, off_t, size_t, uint8_t *);
  int (*ioctl)(struct mtd_dev_s *, int, unsigned long);
  const char *name;
};
#define MTD_ERASE(d, s, n)     ((d)->erase(d, s, n))
#define MTD_BREAD(d, s, n, b)  ((d)->bread(d, s, n, b))
#define MTD_BWRITE(d, s, n, b) ((d)->bwrite(d, s, n, b))
#define MTD_IOCTL(d, c, a)     ((d)->ioctl(d, c, a))
