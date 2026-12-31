/* struct lfs_config as littlefs_bind() sets it for nuvi200:home; the block functions are cut out of lfs_vfs.c. */
#include <nuttx/fs/fs.h>
#include <errno.h>
#include <stdbool.h>
#include "lfs.h"
struct inode { struct { struct mtd_dev_s *i_mtd; const struct bops { ssize_t (*read)(struct inode *, void *, off_t, unsigned); ssize_t (*write)(struct inode *, const void *, off_t, unsigned); int (*ioctl)(struct inode *, int, unsigned long); } *i_bops; } u; };
#define INODE_IS_MTD(i) ((i)->u.i_mtd != NULL)
struct littlefs_mountpt_s { struct inode *drv; struct mtd_geometry_s geo; struct lfs_config cfg; bool readonly; };
#include "lfs_vfs_part.c"
struct lfs_config *vfs_config(struct mtd_dev_s *mtd)
{
  static struct inode in; static struct littlefs_mountpt_s m; struct littlefs_mountpt_s *fs = &m;
  memset(&m, 0, sizeof m); in.u.i_mtd = mtd; fs->drv = &in; if (MTD_IOCTL(mtd, MTDIOC_GEOMETRY, (unsigned long)&fs->geo)) return NULL;
  fs->cfg.context = fs; fs->cfg.read = littlefs_read_block; fs->cfg.prog = littlefs_write_block; fs->cfg.erase = littlefs_erase_block; fs->cfg.sync = littlefs_sync_block;
  fs->cfg.read_size = fs->cfg.prog_size = fs->cfg.cache_size = fs->geo.blocksize; fs->cfg.block_size = fs->geo.erasesize; fs->cfg.block_count = fs->geo.neraseblocks;
  fs->cfg.block_cycles = 200; fs->cfg.lookahead_size = 8; return &fs->cfg;
}
