/* Minimal raw LZ4 block decompressor (pure C, bounds-checked, zero heap).
 * Compatible with lz4.block.compress(data, store_size=False).
 * Returns decompressed byte count >= 0 on success, or negative on error. */
#ifndef NUVI_LZ4_H
#define NUVI_LZ4_H

#include <stdint.h>

static int lz4_decompress(const uint8_t *src, uint32_t slen,
                          uint8_t *dst, uint32_t dcap)
{
  const uint8_t *ip = src;
  const uint8_t *iend = src + slen;
  uint8_t *op = dst;
  uint8_t *oend = dst + dcap;

  while (ip < iend)
    {
      uint32_t token = *ip++;
      uint32_t litlen = token >> 4;
      uint32_t mlen;
      uint32_t off;
      uint8_t *match;

      if (litlen == 15)
        {
          uint8_t b;

          do
            {
              if (ip >= iend)
                {
                  return -1;
                }

              b = *ip++;
              if (litlen > UINT32_MAX - b)
                {
                  return -2;
                }

              litlen += b;
            }
          while (b == 255);
        }

      if (litlen > (uint32_t)(iend - ip) || litlen > (uint32_t)(oend - op))
        {
          return -3;
        }

      while (litlen--)
        {
          *op++ = *ip++;
        }

      if (ip >= iend)
        {
          break;
        }

      if ((uint32_t)(iend - ip) < 2)
        {
          return -4;
        }

      off = (uint32_t)ip[0] | ((uint32_t)ip[1] << 8);
      ip += 2;
      if (off == 0 || off > (uint32_t)(op - dst))
        {
          return -5;
        }

      mlen = (token & 15) + 4;
      if ((token & 15) == 15)
        {
          uint8_t b;

          do
            {
              if (ip >= iend)
                {
                  return -6;
                }

              b = *ip++;
              if (mlen > UINT32_MAX - b)
                {
                  return -7;
                }

              mlen += b;
            }
          while (b == 255);
        }

      if (mlen > (uint32_t)(oend - op))
        {
          return -8;
        }

      match = op - off;
      while (mlen--)
        {
          *op++ = *match++;
        }
    }

  return (int)(op - dst);
}

#endif
