#pragma once
#include <sys/types.h>
struct file { off_t f_pos; };
struct file_operations
{
  ssize_t (*read)(struct file *, char *, size_t);
  ssize_t (*write)(struct file *, const char *, size_t);
  int (*ioctl)(struct file *, int, unsigned long);
};
int register_driver(const char *path, const struct file_operations *fops, int mode, void *priv);
