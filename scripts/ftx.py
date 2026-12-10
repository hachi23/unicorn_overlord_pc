#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Switch FTEX textures (.ftx with an NVT '.texI' image) as PS4 ones (a GNF image), so a Switch
mod's fonts or pictures can be used (#84).

An FTEX file: a 0xC0-byte header (FTEX, FTX0) and one image. The PS4 image is a 0x100-byte GNF
header with a T# (texture descriptor) and the blocks in tile mode 13 (8x8 blocks Morton-ordered
per micro tile). The Switch image is a '.texI' header (width, height at +0x0C, data at +0x100,
size at +0x20; '.texM' for the pictures) and the blocks in Tegra block-linear order. Both use the same block formats (BC4
for fonts, BC7 for the tutorial pictures), so converting moves blocks without decoding them.
The Switch textures are half the PS4 size. The fonts must have the PS4 size (the game places the
glyphs in pixels of it): a BC4 font is doubled block by block (each pixel's index repeated 2x2,
the same endpoints; the game draws these 4K fonts smaller anyway). A picture keeps its size.

    ftx.py <switch.ftx> <ps4 template.ftx> <out.ftx>
"""
from pathlib import Path
import struct
import sys

FTEX_HEADER = 0xC0
GNF_HEADER = 0x100
# GNF data formats: bytes per 4x4 block.
BLOCK_BYTES = {35: 8, 36: 16, 37: 16, 38: 8, 39: 16, 40: 16, 41: 16}
FORMAT_NAMES = {35: 'BC1', 36: 'BC2', 37: 'BC3', 38: 'BC4', 39: 'BC5', 40: 'BC6H', 41: 'BC7'}
# GNF data format -> DXGI_FORMAT for DDS DX10 header (UNORM / UF16).
GNF_TO_DXGI = {35: 71, 36: 74, 37: 77, 38: 80, 39: 83, 40: 95, 41: 98}
DXGI_TO_GNF = {
    71: 35, 72: 35,  # BC1_UNORM / BC1_UNORM_SRGB
    74: 36, 75: 36,  # BC2_UNORM / BC2_UNORM_SRGB
    77: 37, 78: 37,  # BC3_UNORM / BC3_UNORM_SRGB
    80: 38, 81: 38,  # BC4_UNORM / BC4_SNORM
    83: 39, 84: 39,  # BC5_UNORM / BC5_SNORM
    95: 40, 96: 40,  # BC6H_UF16 / BC6H_SF16
    98: 41, 99: 41,  # BC7_UNORM / BC7_UNORM_SRGB
}
FOURCC_TO_GNF = {b'DXT1': 35, b'DXT3': 36, b'DXT5': 37, b'ATI1': 38, b'BC4U': 38, b'ATI2': 39, b'BC5U': 39}


def is_switch(data):
    return data[:4] == b'FTEX' and data[FTEX_HEADER:FTEX_HEADER + 4] == b'.tex'  # .texI, .texM


def is_ps4(data):
    return data[:4] == b'FTEX' and data[FTEX_HEADER:FTEX_HEADER + 4] == b'GNF '


def info(data):
    """Inspect an uncompressed FTEX texture header. Returns a dict with platform, dimensions,
    format, and byte size."""
    if data[:4] != b'FTEX' or len(data) < FTEX_HEADER + 0x24:
        return {'platform': 'unknown'}
    if is_switch(data):
        tag = data[FTEX_HEADER:FTEX_HEADER + 5].decode('ascii', 'replace')
        width, height = struct.unpack_from('<II', data, FTEX_HEADER + 0x0C)
        offset, size = struct.unpack_from('<II', data, FTEX_HEADER + 0x1C)
        return {'platform': 'switch', 'tag': tag, 'width': width, 'height': height,
                'offset': offset, 'size': size}
    if is_ps4(data) and len(data) >= FTEX_HEADER + GNF_HEADER:
        words = struct.unpack_from('<8I', data, FTEX_HEADER + 0x10)
        fmt = (words[1] >> 20) & 0x3F
        width = (words[2] & 0x3FFF) + 1
        height = ((words[2] >> 14) & 0x3FFF) + 1
        tile_mode = (words[3] >> 20) & 0x1F
        size = words[7]
        return {'platform': 'ps4', 'width': width, 'height': height, 'data_format': fmt,
                'format_name': FORMAT_NAMES.get(fmt, f'fmt_{fmt}'), 'tile_mode': tile_mode,
                'size': size}
    return {'platform': 'unknown'}


def _morton(x, y):
    return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3)


def _tegra_offset(x, y, bpe, gobs_per_row, block_height):
    """Byte offset of block (x, y) in Tegra block-linear order (GOB 64 bytes x 8 rows)."""
    xb = x * bpe
    rows = 8 * block_height
    return ((y // rows) * gobs_per_row * block_height * 512 + (xb // 64) * block_height * 512
            + ((y % rows) // 8) * 512 + ((xb % 64) // 32) * 256 + ((y % 8) // 2) * 64
            + ((xb % 32) // 16) * 32 + (y % 2) * 16 + (xb % 16))


# BC4 doubling: a 12-bit row of four 3-bit indices -> the 12-bit row of its left (0) or right (1)
# two pixels, each repeated.
_DOUBLE = [[sum(((row >> (3 * (half * 2 + i // 2))) & 7) << (3 * i) for i in range(4))
            for row in range(4096)] for half in (0, 1)]


def _double_bc4(block):
    """The four BC4 blocks (top left, top right, bottom left, bottom right) of `block` doubled."""
    bits = int.from_bytes(block[2:8], 'little')
    rows = [(bits >> (12 * r)) & 0xFFF for r in range(4)]
    out = []
    for top in (0, 2):
        for half in (0, 1):
            a, b = _DOUBLE[half][rows[top]], _DOUBLE[half][rows[top + 1]]
            out.append(bytes(block[:2]) + (a | a << 12 | b << 24 | b << 36).to_bytes(6, 'little'))
    return out


def _block_height(rows_of_blocks):
    """The Tegra block height (in GOBs) the Switch tools pick for this many block rows."""
    height = 1
    while height < 16 and height * 8 < rows_of_blocks:
        height *= 2
    return height


def convert(switch, template):
    """The PS4 FTEX for the Switch FTEX `switch`, with the headers of the game's PS4 file
    `template` of the same name (same block format)."""
    if not is_switch(switch):
        raise ValueError('not a Switch FTEX')
    gnf = template.find(b'GNF ')
    if template[:4] != b'FTEX' or gnf != FTEX_HEADER:
        raise ValueError('template is not a PS4 FTEX')
    tex = FTEX_HEADER
    width, height = struct.unpack_from('<II', switch, tex + 0x0C)
    offset, size = struct.unpack_from('<II', switch, tex + 0x1C)
    words = list(struct.unpack_from('<8I', template, gnf + 0x10))
    data_format = (words[1] >> 20) & 0x3F
    bpe = BLOCK_BYTES.get(data_format)
    if not bpe:
        raise ValueError(f'GNF data format {data_format} is not a block format')
    if (words[3] >> 20) & 0x1F != 13:
        raise ValueError('template is not in tile mode 13')
    bw, bh = (width + 3) // 4, (height + 3) // 4
    if bw % 8 or bh % 8 or size != bw * bh * bpe or tex + offset + size > len(switch):
        raise ValueError(f'unexpected Switch image {width}x{height}, {size} bytes')
    source = memoryview(switch)[tex + offset:tex + offset + size]
    gobs_per_row = (bw * bpe + 63) // 64
    block_height = _block_height(bh)
    ps4_width, ps4_height = (words[2] & 0x3FFF) + 1, ((words[2] >> 14) & 0x3FFF) + 1
    double = data_format == 38 and (ps4_width, ps4_height) == (2 * width, 2 * height)
    if double:
        width, height, size = ps4_width, ps4_height, size * 4
    out = bytearray(size)
    micro_row = (width // 4) >> 3
    for y in range(bh):
        for x in range(bw):
            s = _tegra_offset(x, y, bpe, gobs_per_row, block_height)
            if double:
                for i, block in enumerate(_double_bc4(source[s:s + 8])):
                    X, Y = 2 * x + (i & 1), 2 * y + (i >> 1)
                    d = (((Y >> 3) * micro_row + (X >> 3)) * 64 + _morton(X & 7, Y & 7)) * 8
                    out[d:d + 8] = block
            else:
                d = (((y >> 3) * micro_row + (x >> 3)) * 64 + _morton(x & 7, y & 7)) * bpe
                out[d:d + bpe] = source[s:s + bpe]
    old = words[7]
    words[2] = (words[2] & ~0xFFFFFFF) | (width - 1) | ((height - 1) << 14)
    words[4] = (words[4] & ~(0x3FFF << 13)) | ((width - 1) << 13)  # pitch
    words[7] = size
    header = bytearray(template[:gnf + GNF_HEADER])
    struct.pack_into('<8I', header, gnf + 0x10, *words)
    # The sizes the FTEX/FTX0/GNF headers hold, each the image size plus a constant.
    for at in (0x04, 0x44, 0x84, gnf + 0x0C):
        value = struct.unpack_from('<I', header, at)[0]
        if value >= old:
            struct.pack_into('<I', header, at, value - old + size)
    return bytes(header) + bytes(out) + template[gnf + GNF_HEADER + old:]


def ps4_to_dds(ps4_data):
    """Detile a PS4 GNF FTEX texture (tile mode 13, BC1-BC7) into a standard DX10 DDS file
    for lossless editing in GIMP, Paint.NET, Photoshop, or Krita."""
    if not is_ps4(ps4_data) or len(ps4_data) < FTEX_HEADER + GNF_HEADER:
        raise ValueError('not a PS4 FTEX')
    gnf = FTEX_HEADER
    words = struct.unpack_from('<8I', ps4_data, gnf + 0x10)
    data_format = (words[1] >> 20) & 0x3F
    bpe = BLOCK_BYTES.get(data_format)
    dxgi = GNF_TO_DXGI.get(data_format)
    if not bpe or not dxgi:
        raise ValueError(f'GNF data format {data_format} is not a supported BCn block format')
    tile_mode = (words[3] >> 20) & 0x1F
    if tile_mode != 13:
        raise ValueError(f'unsupported GNF tile mode {tile_mode} (expected 13)')
    width = (words[2] & 0x3FFF) + 1
    height = ((words[2] >> 14) & 0x3FFF) + 1
    bw, bh = (width + 3) // 4, (height + 3) // 4
    padded_bw = (bw + 7) & ~7
    padded_bh = (bh + 7) & ~7
    tiled_size = padded_bw * padded_bh * bpe
    src_off = gnf + GNF_HEADER
    if src_off + tiled_size > len(ps4_data):
        raise ValueError(f'PS4 FTEX payload too small for {width}x{height} ({tiled_size} bytes)')
    src = memoryview(ps4_data)[src_off:src_off + tiled_size]

    linear = bytearray(bw * bh * bpe)
    micro_row = padded_bw >> 3
    for y in range(bh):
        row_dst = y * bw * bpe
        for x in range(bw):
            s = (((y >> 3) * micro_row + (x >> 3)) * 64 + _morton(x & 7, y & 7)) * bpe
            d = row_dst + x * bpe
            linear[d:d + bpe] = src[s:s + bpe]

    # Build 128-byte DDS header + 20-byte DX10 extended header.
    dds_hdr = bytearray(128)
    dds_hdr[0:4] = b'DDS '
    struct.pack_into('<IIIIIII', dds_hdr, 4,
                     124,           # dwSize
                     0x00081007,    # DDSD_CAPS|HEIGHT|WIDTH|PIXELFORMAT|LINEARSIZE
                     height,
                     width,
                     len(linear),   # dwPitchOrLinearSize
                     0,             # dwDepth
                     1)             # dwMipMapCount
    # DDS_PIXELFORMAT at offset 76 (32 bytes): DX10 fourCC
    struct.pack_into('<II4s', dds_hdr, 76, 32, 0x4, b'DX10')
    struct.pack_into('<I', dds_hdr, 108, 0x1000)  # DDSCAPS_TEXTURE
    dx10_hdr = struct.pack('<IIIII', dxgi, 3, 0, 1, 0)  # D3D10_RESOURCE_DIMENSION_TEXTURE2D
    return bytes(dds_hdr) + dx10_hdr + bytes(linear)


def dds_to_ps4(dds_data, template):
    """Retile a linear BC1-BC7 DDS file (DX10 or legacy FourCC) into a PS4 GNF FTEX texture
    (tile mode 13) using `template` (the vanilla PS4 `.ftx`) for FTEX/GNF metadata."""
    if dds_data[:4] != b'DDS ' or len(dds_data) < 128:
        raise ValueError('not a DDS file')
    if not is_ps4(template) or len(template) < FTEX_HEADER + GNF_HEADER:
        raise ValueError('template is not a PS4 FTEX')
    height, width = struct.unpack_from('<II', dds_data, 12)
    if width == 0 or height == 0 or width > 16384 or height > 16384:
        raise ValueError(f'invalid DDS dimensions {width}x{height}')
    fourcc = dds_data[84:88]
    if fourcc == b'DX10':
        if len(dds_data) < 148:
            raise ValueError('truncated DDS DX10 header')
        dxgi = struct.unpack_from('<I', dds_data, 128)[0]
        data_format = DXGI_TO_GNF.get(dxgi)
        if not data_format:
            raise ValueError(f'unsupported DXGI format {dxgi}')
        pixel_off = 148
    else:
        data_format = FOURCC_TO_GNF.get(fourcc)
        if not data_format:
            raise ValueError(f'unsupported DDS FourCC {fourcc!r}')
        pixel_off = 128

    bpe = BLOCK_BYTES[data_format]
    bw, bh = (width + 3) // 4, (height + 3) // 4
    linear_size = bw * bh * bpe
    if pixel_off + linear_size > len(dds_data):
        raise ValueError(f'DDS payload too small for {width}x{height} ({linear_size} bytes)')
    src = memoryview(dds_data)[pixel_off:pixel_off + linear_size]

    gnf = FTEX_HEADER
    words = list(struct.unpack_from('<8I', template, gnf + 0x10))
    if (words[3] >> 20) & 0x1F != 13:
        raise ValueError('template is not in tile mode 13')

    padded_bw = (bw + 7) & ~7
    padded_bh = (bh + 7) & ~7
    tiled_size = padded_bw * padded_bh * bpe
    out = bytearray(tiled_size)
    micro_row = padded_bw >> 3
    for y in range(bh):
        row_src = y * bw * bpe
        for x in range(bw):
            s = row_src + x * bpe
            d = (((y >> 3) * micro_row + (x >> 3)) * 64 + _morton(x & 7, y & 7)) * bpe
            out[d:d + bpe] = src[s:s + bpe]

    old = words[7]
    words[1] = (words[1] & ~(0x3F << 20)) | (data_format << 20)
    words[2] = (words[2] & ~0xFFFFFFF) | (width - 1) | ((height - 1) << 14)
    words[4] = (words[4] & ~(0x3FFF << 13)) | ((padded_bw * 4 - 1) << 13)  # pitch
    words[7] = tiled_size
    header = bytearray(template[:gnf + GNF_HEADER])
    struct.pack_into('<8I', header, gnf + 0x10, *words)
    for at in (0x04, 0x44, 0x84, gnf + 0x0C):
        value = struct.unpack_from('<I', header, at)[0]
        if value >= old:
            struct.pack_into('<I', header, at, value - old + tiled_size)
    return bytes(header) + bytes(out) + template[gnf + GNF_HEADER + old:]


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    Path(sys.argv[3]).write_bytes(convert(Path(sys.argv[1]).read_bytes(), Path(sys.argv[2]).read_bytes()))


if __name__ == '__main__':
    main()
