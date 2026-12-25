"""Lossless page storage for the S31's LVGL 9, 32-bit, large-descriptor CBIN."""
import hashlib
import struct
import zlib

PAGE = 8192
# Pin the CBIN ABI and known source. Reject new font layouts instead of guessing offsets.
SOURCE = "82f0d5e97e8423bd6d6ecd4d53e0aed742704565b1dcc21124f90658d7d4c40e"

def pack(data):
    if hashlib.sha256(data).hexdigest() != SOURCE:
        raise ValueError("unsupported paged CBIN layout")
    dsc = struct.unpack_from('<I', data, 24)[0]
    start, end, kern = struct.unpack_from('<3I', data, dsc)
    pixels = data[dsc + start:dsc + end]
    metadata = bytearray(data[:dsc + start] + data[dsc + end:])
    # CBIN offsets are relative to the descriptor. Leave bitmap_index unchanged.
    struct.pack_into('<3I', metadata, dsc, 0, start, kern-len(pixels))
    blob = bytearray()
    offsets = [0]
    for pos in range(0, len(pixels), PAGE):
        blob.extend(zlib.compress(pixels[pos:pos + PAGE], 9))
        offsets.append(len(blob))
    return (b'FCZ1' + struct.pack('<II', len(metadata), len(pixels)) + metadata
            + struct.pack(f'<{len(offsets)}I', *offsets) + blob)
