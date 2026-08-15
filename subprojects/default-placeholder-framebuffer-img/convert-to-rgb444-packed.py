from PIL import Image
import struct, sys

# 4x4 Bayer matrix (0-15)
BAYER_4x4 = [
    [0,  8,  2, 10],
    [12, 4, 14,  6],
    [3, 11,  1,  9],
    [15, 7, 13,  5]
]

def dither_channel(c, x, y):
    # Scale Bayer value to range centered around 0
    # Range becomes roughly [-8, +7] scaled to 8-bit space
    threshold = BAYER_4x4[y % 4][x % 4]
    
    # Scale factor: ~16 works well for 8?4 bit conversion
    dither = (threshold - 7.5) * 1
    
    c = int(c + dither)
    return max(0, min(255, c))  # clamp

img = Image.open(sys.argv[1]).convert("RGB").resize((160, 160))
out = []
pixels = list(img.getdata())

for row in range(160):
    for col in range(0, 160, 2):
        # Pixel 0
        r0, g0, b0 = pixels[row*160 + col]
        r0 = dither_channel(r0, col, row)
        g0 = dither_channel(g0, col, row)
        b0 = dither_channel(b0, col, row)
        r0, g0, b0 = [c >> 4 for c in (r0, g0, b0)]

        # Pixel 1
        r1, g1, b1 = pixels[row*160 + col + 1]
        r1 = dither_channel(r1, col+1, row)
        g1 = dither_channel(g1, col+1, row)
        b1 = dither_channel(b1, col+1, row)
        r1, g1, b1 = [c >> 4 for c in (r1, g1, b1)]

        # Pack RGB444 in LS2 epilepsy warning framebuffer order
        out.append((g0 << 4) | b0)        # byte 0: BBBBGGGG
        out.append((r0 << 4) | r1)        # byte 1: RRRRRRRR
        out.append((g1 << 4) | b1)        # byte 2: GGGGBBBB

with open("test_frame.h", "w") as f:
    f.write("#pragma once\n")
    f.write("#include <cstdint>\n")
    f.write("static const uint8_t TEST_FRAME_RGB444[%d] = {\n" % len(out))
    for i, b in enumerate(out):
        if i % 16 == 0: f.write("    ")
        f.write("0x%02X," % b)
        if i % 16 == 15: f.write("\n")
    f.write("\n};\n")

print("Written %d bytes" % len(out))