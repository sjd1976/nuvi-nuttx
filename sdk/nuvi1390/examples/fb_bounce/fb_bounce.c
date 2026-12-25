#include <fcntl.h>
#include <nuttx/input/touchscreen.h>
#include <nuttx/video/fb.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define EXIT_X 396
#define EXIT_Y 8
#define EXIT_W 76
#define EXIT_H 36

static void fill_rect(uint16_t *fb, int stride_px, int w, int h,
                      int rx, int ry, int rw, int rh, uint16_t color)
{
  if (rx < 0)
    {
      rw += rx;
      rx = 0;
    }

  if (ry < 0)
    {
      rh += ry;
      ry = 0;
    }

  if (rx + rw > w)
    {
      rw = w - rx;
    }

  if (ry + rh > h)
    {
      rh = h - ry;
    }

  for (int y = ry; y < ry + rh; y++)
    {
      uint16_t *row = fb + y * stride_px + rx;
      for (int x = 0; x < rw; x++)
        {
          row[x] = color;
        }
    }
}

/* "EXIT", 5x7 pixels per letter, drawn twice as large */

static void draw_exit(uint16_t *fb, int stride_px, int w, int h)
{
  static const uint8_t glyph[4][7] =
  {
    { 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f },
    { 0x11, 0x11, 0x0a, 0x04, 0x0a, 0x11, 0x11 },
    { 0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e },
    { 0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 }
  };

  fill_rect(fb, stride_px, w, h, EXIT_X, EXIT_Y, EXIT_W, EXIT_H, 0xd800);
  for (int c = 0; c < 4; c++)
    {
      for (int r = 0; r < 7; r++)
        {
          for (int b = 0; b < 5; b++)
            {
              if (glyph[c][r] & (0x10 >> b))
                {
                  fill_rect(fb, stride_px, w, h,
                            EXIT_X + 15 + c * 12 + b * 2,
                            EXIT_Y + 11 + r * 2, 2, 2, 0xffff);
                }
            }
        }
    }
}

int main(int argc, char *argv[])
{
  int max_frames = 0;
  int fbfd;
  int tfd;
  struct fb_videoinfo_s vinfo;
  struct fb_planeinfo_s pinfo;
  uint16_t *fb;
  int stride_px;
  int x = 40;
  int y = 80;
  int vx = 5;
  int vy = 4;
  int box = 36;
  int frames = 0;

  for (int i = 1; i + 1 < argc; i++)
    {
      if (strcmp(argv[i], "--frames") == 0)
        {
          max_frames = atoi(argv[i + 1]);
        }
    }

  fbfd = open("/dev/fb0", O_RDWR);
  if (fbfd < 0)
    {
      printf("fb_bounce: open /dev/fb0 failed\n");
      return 1;
    }

  if (ioctl(fbfd, FBIOGET_VIDEOINFO, (unsigned long)&vinfo) < 0 ||
      ioctl(fbfd, FBIOGET_PLANEINFO, (unsigned long)&pinfo) < 0)
    {
      printf("fb_bounce: fb ioctl failed\n");
      close(fbfd);
      return 1;
    }

  fb = mmap(NULL, pinfo.fblen, PROT_READ | PROT_WRITE,
            MAP_SHARED | MAP_FILE, fbfd, 0);
  if (fb == MAP_FAILED)
    {
      printf("fb_bounce: mmap failed\n");
      close(fbfd);
      return 1;
    }

  stride_px = pinfo.stride / 2;
  tfd = open("/dev/input0", O_RDONLY | O_NONBLOCK);

  printf("fb_bounce: %ux%u stride=%u bpp=%u frames=%d\n",
         vinfo.xres, vinfo.yres, pinfo.stride, pinfo.bpp, max_frames);

  fill_rect(fb, stride_px, vinfo.xres, vinfo.yres,
            0, 0, vinfo.xres, vinfo.yres, 0x0842);

  for (; ; )
    {
      /* Erase previous box */
      fill_rect(fb, stride_px, vinfo.xres, vinfo.yres, x, y, box, box, 0x0842);

      x += vx;
      y += vy;
      if (x <= 0 || x + box >= (int)vinfo.xres)
        {
          vx = -vx;
          x += vx;
        }

      if (y <= 0 || y + box >= (int)vinfo.yres)
        {
          vy = -vy;
          y += vy;
        }

      /* Draw bouncing box and EXIT button */
      fill_rect(fb, stride_px, vinfo.xres, vinfo.yres, x, y, box, box, 0xffe0);
      draw_exit(fb, stride_px, vinfo.xres, vinfo.yres);

      if (tfd >= 0)
        {
          struct touch_sample_s sample;
          ssize_t n = read(tfd, &sample, sizeof(sample));
          if (n >= (ssize_t)sizeof(sample) && sample.npoints > 0 &&
              (sample.point[0].flags & TOUCH_DOWN) != 0)
            {
              int tx = sample.point[0].x;
              int ty = sample.point[0].y;
              if (tx >= EXIT_X && tx < EXIT_X + EXIT_W &&
                  ty >= EXIT_Y && ty < EXIT_Y + EXIT_H)
                {
                  printf("fb_bounce: exit tapped\n");
                  break;
                }
            }
        }

      frames++;
      if (max_frames > 0 && frames >= max_frames)
        {
          break;
        }

      usleep(33000);
    }

  printf("fb_bounce: done (%d frames)\n", frames);
  if (tfd >= 0)
    {
      close(tfd);
    }

  munmap(fb, pinfo.fblen);
  close(fbfd);
  return 0;
}
