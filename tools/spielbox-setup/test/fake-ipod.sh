#!/bin/sh
# A pretend iPod Video for rehearsing Install on a Mac: a disk image laid out
# like a real one formatted for Windows (Apple's firmware partition, then
# FAT32 with iPod_Control), attached as a disk so setup and ipodpatcher treat
# it as the real thing. Setup writes the bootloader into it without asking
# for a password, since the image's disk belongs to whoever attached it.
#
#   test/fake-ipod.sh <image>     make the image (if missing) and attach it
#   test/fake-ipod.sh check <image>   whether the bootloader went on
#   hdiutil detach <disk>         when done
set -e

if [ "$1" = check ]; then
    python3 - "$2" <<'EOF'
import struct, sys
img = open(sys.argv[1], 'rb').read()
fw = struct.unpack_from('<I', img, 0x1be + 8)[0] * 512
d = fw + struct.unpack_from('<I', img, fw + 0x104)[0] + 0x200
dev, length, _, entry = struct.unpack_from('<IIII', img, d + 12)
osos = img[fw + 512 + dev: fw + 512 + dev + length]
print('bootloader installed' if entry and osos[entry:entry + 4] != b'\0' * 4
      else 'no bootloader', '(osos %d bytes, entry 0x%x)' % (length, entry))
EOF
    exit
fi

img=$1
if [ ! -f "$img" ]; then
    python3 - "$img" <<'EOF'
import random, struct, sys
SECT, SIZE = 512, 128 << 20
FW_START, FW_SECTS = 63, 65536                  # a 32 MB firmware partition
img = bytearray(SIZE)
for i, (t, start, n) in enumerate([(0x00, FW_START, FW_SECTS),
        (0x0b, FW_START + FW_SECTS, SIZE // SECT - FW_START - FW_SECTS)]):
    struct.pack_into('<B3xBxxxII', img, 0x1be + 16 * i, 0, t, start, n)
img[510:512] = b'\x55\xaa'

fw = FW_START * SECT
stop = (b"{{~~  /-----\\   {{~~ /       \\  {{~~|         | {{~~| S T O P | "
        b"{{~~|         | {{~~ \\       /  {{~~  \\-----/   Copyright(C) 200"
        b"1 Apple Computer, Inc.----------" + b"-" * 95 + b"\0")
assert len(stop) == 256
img[fw:fw + len(stop)] = stop
img[fw + 0x100:fw + 0x104] = b']ih['
struct.pack_into('<I', img, fw + 0x104, 0x4000)  # directory at 0x4200
struct.pack_into('<H', img, fw + 0x10a, 3)

# Apple's software: random bytes standing in for a 4 MB osos image.
random.seed(5)
osos = bytes(random.getrandbits(8) for _ in range(4 << 20))
dev = 0x8000
img[fw + SECT + dev:fw + SECT + dev + len(osos)] = osos
struct.pack_into('<4s4sIIIIIIII', img, fw + 0x4200, b'!ATA', b'soso', 0,
                 dev, len(osos), 0x10000000, 0, sum(osos) & 0xffffffff,
                 0xb010, 0x10000000)   # 0xb0: a 5th generation iPod
open(sys.argv[1], 'wb').write(img)
EOF
    disk=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount \
           "$img" | awk 'NR==1 {print $1}')
    newfs_msdos -F 32 -v FAKEVIDEO "${disk}s2" >/dev/null
    diskutil mount "${disk}s2" >/dev/null
    mkdir -p /Volumes/FAKEVIDEO/iPod_Control/Music
    echo "$disk"
    exit
fi
hdiutil attach -imagekey diskimage-class=CRawDiskImage "$img" |
    awk 'NR==1 {print $1}'
