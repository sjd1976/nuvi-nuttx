/****************************************************************************
 * sdk/nuvi1390/examples/usbrecv/usbrecv.c
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Framed binary file receiver over USB console (fd 0 / fd 1) for nuvi 1390.
 * Frame format: [0xA5, 0x5A, len_lo, len_hi] [len bytes] [crc32_le (4 B)]
 *   - len in 1..180: write block if crc32 matches; reply 'A' (ack) or 'N'.
 *   - len == 0:      EOF sentinel; close file and print OK + size + crc32.
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#define MAX_BLOCK 180

static uint32_t crc32_update(uint32_t crc, const uint8_t *buf, size_t len)
{
  for (size_t i = 0; i < len; i++)
    {
      crc ^= buf[i];
      for (int b = 0; b < 8; b++)
        {
          crc = (crc >> 1) ^ (0xedb88320u & (uint32_t)-(int32_t)(crc & 1u));
        }
    }

  return crc;
}

static int read_exact(uint8_t *dst, size_t n)
{
  size_t got = 0;

  while (got < n)
    {
      ssize_t r = read(0, dst + got, n - got);
      if (r < 0)
        {
          if (errno == EINTR)
            {
              continue;
            }

          return -1;
        }

      if (r == 0)
        {
          return -1;
        }

      got += (size_t)r;
    }

  return 0;
}

static uint32_t rd32_le(const uint8_t *p)
{
  return (uint32_t)p[0] |
         ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

int main(int argc, char *argv[])
{
  uint8_t buf[MAX_BLOCK];
  uint8_t hdr[4];
  uint8_t crcb[4];
  uint32_t total_crc = 0xffffffffu;
  size_t total = 0;
  int fd;

  if (argc != 2)
    {
      printf("usage: usbrecv <dst_path>\n");
      return 1;
    }

  fd = open(argv[1], O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0)
    {
      printf("USBRECV ERR open %s (%d)\n", argv[1], errno);
      fflush(stdout);
      return 1;
    }

  printf("USBRECV READY\n");
  fflush(stdout);

  for (; ; )
    {
      uint8_t b = 0;

      /* Sync on 0xA5 0x5A magic */
      do
        {
          if (read_exact(&b, 1) < 0)
            {
              close(fd);
              return 1;
            }
        }
      while (b != 0xa5);

      if (read_exact(&hdr[1], 3) < 0)
        {
          close(fd);
          return 1;
        }

      if (hdr[1] != 0x5a)
        {
          continue;
        }

      uint16_t len = (uint16_t)hdr[2] | ((uint16_t)hdr[3] << 8);
      if (len > MAX_BLOCK)
        {
          (void)write(1, "N", 1);
          continue;
        }

      if (len > 0 && read_exact(buf, len) < 0)
        {
          close(fd);
          return 1;
        }

      if (read_exact(crcb, 4) < 0)
        {
          close(fd);
          return 1;
        }

      uint32_t want_crc = rd32_le(crcb);
      uint32_t got_crc = crc32_update(0xffffffffu, buf, len) ^ 0xffffffffu;
      if (got_crc != want_crc)
        {
          (void)write(1, "N", 1);
          continue;
        }

      if (len == 0)
        {
          break;
        }

      size_t off = 0;
      while (off < len)
        {
          ssize_t w = write(fd, buf + off, len - off);
          if (w <= 0)
            {
              close(fd);
              printf("USBRECV ERR write\n");
              fflush(stdout);
              return 1;
            }

          off += (size_t)w;
        }

      total_crc = crc32_update(total_crc, buf, len);
      total += len;
      (void)write(1, "A", 1);
    }

  close(fd);
  printf("USBRECV OK %u crc32=%08lx\n",
         (unsigned)total, (unsigned long)(total_crc ^ 0xffffffffu));
  fflush(stdout);
  return 0;
}
