#!/bin/sh
# Emulator check of ../diag/ldr.bin: draws in both scan directions, refuses an unknown framebuffer.
set -eu
cd "$(dirname "$0")"; out=${1:-/tmp}
make -s -C ../diag
arm-none-eabi-gcc -marm -march=armv7-a -O1 -ffreestanding -nostdlib -Wall -Wextra -Wl,-Ttext=0x400000 harness.c -lgcc -o harness.elf
for k in portrait landscape badfb; do
  timeout 20 qemu-arm ./harness.elf ../diag/ldr.bin "$out/fb_$k.raw" $k && r=0 || r=$?
  echo "$k: exit $r"; [ $r = 0 ]
done
python3 - "$out" <<'P'
import sys, struct, zlib
out = sys.argv[1]
def load(k): return struct.unpack('<76800H', open(f'{out}/fb_{k}.raw', 'rb').read())
p, l, b = load('portrait'), load('landscape'), load('badfb')
logical = [p[x * 240 + y] for y in range(240) for x in range(320)]
# rows 2 (inherited lr, sp), 4-5 (LCD size) and 10 (running counter) print run-dependent values
same = lambda y: not (32 <= y < 48 or 64 <= y < 96 or 160 <= y < 176)
assert all(logical[y * 320:(y + 1) * 320] == list(l[y * 320:(y + 1) * 320]) for y in range(240) if same(y)), 'scan directions differ'
assert logical[0] == 0xf800 and logical[319] == logical[-1] == 0xffff, 'corner marks wrong'
assert not any(b), 'drew into an unknown framebuffer'
rows = b''.join(b'\0' + b''.join(bytes(((v >> 11) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31))
       for v in logical[y * 320:(y + 1) * 320]) for y in range(240))
ch = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
open(f'{out}/fb.png', 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', 320, 240, 8, 2, 0, 0, 0))
       + ch(b'IDAT', zlib.compress(rows)) + ch(b'IEND', b''))
print('all checks passed;', f'{out}/fb.png')
P
