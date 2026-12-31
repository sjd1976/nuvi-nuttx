/****************************************************************************
 * tools/folders_test/app/folderstest_main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Runs in the NuttX simulator: the units' nuvi_folders.c with a FAT RAM
 * disk as the drive, used the way the launcher uses it, and with the volume
 * missing, unmounted (USB drive mode) and mounted late.
 ****************************************************************************/

#include <nuttx/config.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/boardctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>

#include <nuttx/drivers/ramdisk.h>

#include "fsutils/mkfatfs.h"
#include "nuvi_folders.h"

static int g_checks;
static int g_bad;

#define CHECK(c) check((c), #c, __LINE__)
#define FAILS(c, e) (errno = 0, check((c) < 0 && errno == (e), \
                                      #c " fails with " #e, __LINE__))

static void check(bool ok, const char *what, int line)
{
  int e = errno;

  g_checks++;
  if (!ok)
    {
      g_bad++;
      printf("FAILED line %d: %s (errno %d)\n", line, what, e);
    }
}

static bool put(const char *path, const char *text)
{
  FILE *f = fopen(path, "w");

  if (f == NULL)
    {
      return false;
    }

  fputs(text, f);
  return fclose(f) == 0;
}

static bool has(const char *path, const char *text)
{
  char buf[64] = { 0 };
  int fd = open(path, O_RDONLY);
  int n;

  if (fd < 0)
    {
      return false;
    }

  n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  return n == (int)strlen(text) && strcmp(buf, text) == 0;
}

/* Names in a folder, or -1 */

static int count(const char *path, const char *want, bool *seen, int *type)
{
  DIR *d = opendir(path);
  struct dirent *e;
  int n = 0;

  *seen = false;
  if (d == NULL)
    {
      return -1;
    }

  while ((e = readdir(d)) != NULL)
    {
      n++;
      if (strcmp(e->d_name, want) == 0)
        {
          *seen = true;
          *type = e->d_type;
        }
    }

  closedir(d);
  return n;
}

static void disk(int minor, const char *dev)
{
  struct fat_format_s fmt = FAT_FORMAT_INITIALIZER;
  struct boardioc_mkrd_s rd =
  {
    .minor = minor, .nsectors = 4096, .sectsize = 512,
    .rdflags = RDFLAG_WRENABLED | RDFLAG_FUNLINK
  };

  CHECK(boardctl(BOARDIOC_MKRD, (uintptr_t)&rd) == 0);
  CHECK(mkfatfs(dev, &fmt) == 0);
}

/* Everything the apps do with a file, for one folder name.  'real' is the
 * mount point behind it.
 */

static void use(const char *link, const char *real)
{
  char a[64];
  char b[64];
  char r[64];
  char big[600];
  struct statfs sf;
  struct statfs sr;
  struct stat st;
  bool seen;
  int type = 0;
  int fd;

  snprintf(a, sizeof(a), "%s/x y.new", link);
  snprintf(b, sizeof(b), "%s/x y.cfg", link);
  snprintf(r, sizeof(r), "%s/x y.cfg", real);

  /* save as .new, unlink, rename (settings, Paint) */

  CHECK(put(a, "one"));
  CHECK(rename(a, b) == 0);
  CHECK(has(b, "one"));
  CHECK(has(r, "one"));                          /* same file */
  CHECK(put(a, "two"));
  CHECK(unlink(b) == 0);
  FAILS(open(r, O_RDONLY), ENOENT);
  CHECK(rename(a, b) == 0);
  CHECK(has(r, "two"));
  FAILS(open(a, O_RDONLY), ENOENT);

  /* one name through the link, the other through the mount point */

  CHECK(rename(b, a) == 0);
  CHECK(rename(a, r) == 0);
  CHECK(has(b, "two"));

  /* append, stat, access */

  fd = open(b, O_WRONLY | O_APPEND);
  CHECK(fd >= 0 && write(fd, "+", 1) == 1);
  close(fd);
  CHECK(has(r, "two+"));
  CHECK(stat(b, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 4);
  CHECK(access(b, R_OK) == 0);
  FAILS(access(a, R_OK), ENOENT);

  /* folders */

  CHECK(stat(link, &st) == 0 && S_ISDIR(st.st_mode));
  snprintf(a, sizeof(a), "%s/apps", link);
  CHECK(mkdir(a, 0777) == 0);
  snprintf(a, sizeof(a), "%s/apps/deep", link);
  CHECK(mkdir(a, 0777) == 0);
  snprintf(a, sizeof(a), "%s/apps/deep/f.so", link);
  CHECK(put(a, "f"));
  CHECK(count(link, "apps", &seen, &type) >= 2 && seen &&
        type == DTYPE_DIRECTORY);
  snprintf(a, sizeof(a), "%s/apps/deep", link);
  CHECK(count(a, "f.so", &seen, &type) >= 1 && seen && type == DTYPE_FILE);
  snprintf(a, sizeof(a), "%s/apps/../x y.cfg", link);
  CHECK(has(a, "two+"));
  snprintf(a, sizeof(a), "%s//apps/./deep/f.so", link);
  CHECK(has(a, "f"));

  /* relative to the folder (shell: cd) */

  CHECK(chdir(link) == 0);
  CHECK(has("apps/deep/f.so", "f"));
  CHECK(chdir("/") == 0);

  /* free space: the volume's, not the pseudo file system's */

  CHECK(statfs(link, &sf) == 0 && statfs(real, &sr) == 0);
  CHECK(sf.f_type == sr.f_type && sf.f_blocks == sr.f_blocks &&
        sf.f_blocks > 1000);

  /* too long: an error, not a crash */

  memset(big, 'n', sizeof(big));
  memcpy(big, link, strlen(link));
  big[strlen(link)] = '/';
  for (int i = 60; i < 590; i += 60)
    {
      big[i] = '/';
    }

  big[sizeof(big) - 1] = '\0';
  CHECK(open(big, O_RDONLY) < 0);
  big[508] = '\0';
  CHECK(open(big, O_RDONLY) < 0);

  /* clean up */

  snprintf(a, sizeof(a), "%s/apps/deep/f.so", link);
  CHECK(unlink(a) == 0);
  snprintf(a, sizeof(a), "%s/apps/deep", link);
  CHECK(rmdir(a) == 0);
  snprintf(a, sizeof(a), "%s/apps", link);
  CHECK(rmdir(a) == 0);
  CHECK(unlink(b) == 0);
}

/* The volume behind the name is not there */

static void missing(const char *link)
{
  struct stat st;
  struct statfs sf;
  bool seen;
  int type;
  char a[64];
  char b[64];
  int before;

  snprintf(a, sizeof(a), "%s/a", link);
  snprintf(b, sizeof(b), "%s/b", link);
  before = count("/mnt", "a", &seen, &type);
  CHECK(before > 0 && !seen);
  FAILS(open(a, O_RDONLY), ENOENT);
  FAILS(open(a, O_WRONLY | O_CREAT | O_TRUNC, 0666), ENOENT);
  CHECK(fopen(a, "w") == NULL);
  FAILS(unlink(a), ENOENT);
  FAILS(rename(a, b), ENOENT);
  FAILS(stat(a, &st), ENOENT);
  FAILS(stat(link, &st), ENOENT);
  FAILS(statfs(link, &sf), ENOENT);
  CHECK(opendir(link) == NULL);
  FAILS(mkdir(a, 0777), ENOENT);
  CHECK(count("/mnt", "a", &seen, &type) == before && !seen);
}

int main(int argc, FAR char *argv[])
{
  static char probe[4];
  bool seen;
  int type = 0;
  char to[16] = { 0 };
  int grown[2];
  struct mallinfo m0;
  struct mallinfo m1;
  int fd;

  disk(1, "/dev/ram1");
  disk(2, "/dev/ram2");

  /* nuvi 52, 1390, 350: both names on one volume.  Links first, volume
   * later (a card that comes late).
   */

  nuvi_folders("/mnt/garmin", "/mnt/garmin");
  CHECK(readlink("/mnt/cfg", to, sizeof(to) - 1) == 11 &&
        strcmp(to, "/mnt/garmin") == 0);
  CHECK(count("/mnt", "cfg", &seen, &type) == 2 && seen &&
        type == DTYPE_LINK);                     /* Files hides these */
  missing("/mnt/cfg");
  missing("/mnt/media");
  CHECK(mount("/dev/ram1", "/mnt/garmin", "vfat", 0, NULL) == 0);
  use("/mnt/cfg", "/mnt/garmin");
  use("/mnt/media", "/mnt/garmin");

  /* a file saved by the old software is found, and the other way round */

  CHECK(put("/mnt/garmin/nuvi52.cfg", "old"));
  CHECK(has("/mnt/cfg/nuvi52.cfg", "old"));
  CHECK(put("/mnt/cfg/nuvi52.cfg", "new"));
  CHECK(has("/mnt/garmin/nuvi52.cfg", "new"));

  /* USB drive mode: an open file keeps the volume, the link does not */

  fd = open("/mnt/media/nuvi52.cfg", O_RDONLY);
  CHECK(fd >= 0);
  FAILS(umount2("/mnt/garmin", 0), EBUSY);
  CHECK(read(fd, probe, 3) == 3 && memcmp(probe, "new", 3) == 0);
  close(fd);
  for (int i = 0; i < 3; i++)
    {
      CHECK(umount2("/mnt/garmin", 0) == 0);
      missing("/mnt/cfg");
      missing("/mnt/media");
      CHECK(mount("/dev/ram1", "/mnt/garmin", "vfat", 0, NULL) == 0);
      CHECK(has("/mnt/cfg/nuvi52.cfg", "new"));
      use("/mnt/media", "/mnt/garmin");
    }

  /* read-only volume (52 without EMMC_WRITE): the save fails, so that the
   * launcher takes the card
   */

  CHECK(umount2("/mnt/garmin", 0) == 0);
  CHECK(mount("/dev/ram1", "/mnt/garmin", "vfat", MS_RDONLY, NULL) == 0);
  {
    bool direct = put("/mnt/garmin/ro.new", "x");

    printf("read-only: open for writing %s\n", direct ? "WORKS" : "fails");
    CHECK(put("/mnt/cfg/ro2.new", "x") == direct);
  }

  CHECK(has("/mnt/cfg/nuvi52.cfg", "new"));
  CHECK(umount2("/mnt/garmin", 0) == 0);
  CHECK(mount("/dev/ram1", "/mnt/garmin", "vfat", 0, NULL) == 0);

  /* no more heap used than through the mount point itself */

  for (int k = 0; k < 2; k++)
    {
      const char *name = k == 0 ? "/mnt/garmin" : "/mnt/cfg";

      use(name, "/mnt/garmin");
      m0 = mallinfo();
      for (int i = 0; i < 50; i++)
        {
          use(name, "/mnt/garmin");
        }

      m1 = mallinfo();
      grown[k] = (int)m1.uordblks - (int)m0.uordblks;
      printf("heap: %d bytes more after 50 rounds in %s\n", grown[k], name);
    }

  CHECK(grown[1] <= grown[0]);

  /* nuvi 200: /mnt/cfg is a mount, only the media folder is a link */

  CHECK(unlink("/mnt/cfg") == 0);
  CHECK(unlink("/mnt/media") == 0);
  CHECK(has("/mnt/garmin/nuvi52.cfg", "new"));   /* only the names went */
  CHECK(mount("/dev/ram2", "/mnt/cfg", "vfat", 0, NULL) == 0);
  nuvi_folders(NULL, "/mnt/sd");
  FAILS(readlink("/mnt/cfg", to, sizeof(to)), ENOSYS);
  CHECK(put("/mnt/cfg/nuvi200.cfg", "own"));
  CHECK(has("/mnt/cfg/nuvi200.cfg", "own"));
  missing("/mnt/media");                         /* no card */
  CHECK(umount2("/mnt/garmin", 0) == 0);
  CHECK(mount("/dev/ram1", "/mnt/sd", "vfat", 0, NULL) == 0);
  use("/mnt/media", "/mnt/sd");
  FAILS(rename("/mnt/cfg/nuvi200.cfg", "/mnt/media/nuvi200.cfg"), EXDEV);

  /* nuvi 200 whose settings store does not mount: the card takes over */

  CHECK(umount2("/mnt/cfg", 0) == 0);
  CHECK(mount("/dev/ram9", "/mnt/cfg", "vfat", 0, NULL) < 0);
  nuvi_folders("/mnt/sd", NULL);
  use("/mnt/cfg", "/mnt/sd");

  printf("folders: %d checks, %d failed\n", g_checks, g_bad);
  fflush(stdout);
  boardctl(BOARDIOC_POWEROFF, g_bad ? 1 : 0);
  return 0;
}
