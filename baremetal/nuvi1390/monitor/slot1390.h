/* Where the second system (an unmodified copy of the original firmware) lives on the 1390, and the RAM it is
 * staged in.  Sectors are 512 B on the internal moviNAND.  Region 0x0e = 0x2600..0xa5ff (region table of the
 * preboot loader; tools/nuvi1390/mkslot1390.py --check-layout recomputes it from the locally extracted loader).
 *
 *   0x2600  our image (monitor + NuttX), at most 3 MB (fits the 0x8e00 test area)
 *   0x4600  slot header, 0x4601.. original image (18,243 sectors for 6.30)
 *   0x8e00  /dev/fwupdate test area, 3 MB */
#ifndef SLOT1390_H
#define SLOT1390_H
#define REGION_FIRST 0x2600u
#define REGION_END   0xa600u
#define SLOT_FIRST   0x4600u
#define SLOT_END     0x8e00u
#define SLOT_IMG_MAX ((SLOT_END - SLOT_FIRST - 1) * 512u)
_Static_assert(REGION_FIRST < SLOT_FIRST && SLOT_FIRST < SLOT_END && SLOT_END < REGION_END, "slot inside region 0x0e");

/* RAM: clear of the monitor, the NuttX payload, the RAM-linked monitor (0x02000000) and of the loader's
 * own variables (below 0x01800000), which stay as they are on a normal start. */
#define STAGE_HDR    0x02100000u
#define STAGE_IMG    (STAGE_HDR + DB_HDR_SIZE)
#define TRAMP_ADDR   0x02f00000u
_Static_assert(STAGE_IMG + SLOT_IMG_MAX <= TRAMP_ADDR, "staging area must end below the trampoline");

/* Garmin's preboot loader (region 0x05), read only: the first stage copies these 512 sectors to 0x20000.  Only the
 * 6.30 loader we analysed is accepted (crc32 up to and including its 0xA55A marker). */
#define LOADER_FIRST 0x100u
#define LOADER_SECT  512u
#define LOADER_LOAD  0x00020000u
#define LOADER_CLEN  0x2c468u
#define LOADER_CRC   0x01204b4au

#define STOCK_LOAD   0x00060000u
_Static_assert(STOCK_LOAD + SLOT_IMG_MAX < STAGE_HDR, "load area and staging area must not overlap");
static const struct db_dev db_dev1390 = { 972, STOCK_LOAD, SLOT_IMG_MAX };
#endif
