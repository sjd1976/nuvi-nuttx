#pragma once
#include <nuttx/config.h>
#include <nuttx/mtd/mtd.h>
struct file { off_t f_pos; };
struct file_operations
{
  ssize_t (*read)(struct file *, char *, size_t);
  ssize_t (*write)(struct file *, const char *, size_t);
  int (*ioctl)(struct file *, int, unsigned long);
};
int register_driver(const char *path, const struct file_operations *fops, int mode, void *priv);
int register_mtddriver(const char *path, struct mtd_dev_s *mtd, int mode, void *priv);
