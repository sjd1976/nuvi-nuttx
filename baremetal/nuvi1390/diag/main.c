/* Offline bring-up candidate. No storage, USB, clock, or watchdog writes.
 * Uses the LCD configuration left by the stock loader. NOT live tested.
 */
#include <stdint.h>
#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
void main(void)
{
  uint32_t addr = REG32(0x10120010);
  uint32_t ctrl = REG32(0x1012001c);
  /* Two framebuffer addresses found in the matching 6.30 loader.
   * Refuse other addresses/layouts rather than guess where to draw.
   */
  if ((addr != 0x03f80800 && addr != 0x03fc0400) ||
      !(ctrl & 1) || ((ctrl >> 1) & 7) != 4)
    for (;;) { __asm__ volatile ("nop"); }
  volatile uint16_t *fb = (volatile uint16_t *)(uintptr_t)addr;
  static const uint16_t bars[8] = {0xffff,0xffe0,0x07ff,0x07e0,
                           0xf81f,0xf800,0x001f,0x0000};
  for (unsigned y = 0; y < 272; y++)
    for (unsigned x = 0; x < 480; x++)
      fb[y * 480 + x] = bars[x / 60];
  for (;;) { __asm__ volatile ("nop"); }
}
