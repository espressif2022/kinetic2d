#!/usr/bin/env python3
"""Shared SVG path, PNG RGB565A8, and validation utilities for motion compilers."""
import math
import re
import struct
import zlib

SCENE_IMAGE_LIMIT = 480


def require(condition, message):
    if not condition:
        raise ValueError(message)


def number(value):
    value = float(value)
    require(math.isfinite(value) and abs(value) <= 4000, f"Invalid number: {value}")
    return value


def f32(value):
    return struct.unpack('<f', struct.pack('<f', value))[0]


def cf(value):
    s = format(f32(value), '.9g')
    return s + ('' if '.' in s or 'e' in s else '.0') + 'f'


def vector(value):
    require(isinstance(value, list) and len(value) == 2, 'Expected two coordinates')
    return [number(v) for v in value]


def ellipse_points(cx, cy, rx, ry):
    k = f32(0.5522847498)
    xk, yk = f32(rx * k), f32(ry * k)
    return [(f32(cx + x), f32(cy + y)) for x, y in [
        (rx, 0), (rx, yk), (xk, ry), (0, ry), (-xk, ry), (-rx, yk),
        (-rx, 0), (-rx, -yk), (-xk, -ry), (0, -ry), (xk, -ry), (rx, -yk), (rx, 0)]]


def parse_path(data):
    pattern = r'[A-Za-z]|[-+]?(?:\d*\.\d+|\d+\.?\d*)(?:[eE][-+]?\d+)?'
    require(not re.sub(pattern, '', data).strip(' ,\t\r\n'), 'Invalid SVG path tokens')
    tokens = re.findall(pattern, data)
    points, command, index, closed = [], None, 0, False
    while index < len(tokens):
        if tokens[index].isalpha():
            command = tokens[index]
            index += 1
        require(command and command.upper() in ('M', 'L', 'C', 'Z'),
                f'Unsupported SVG path command: {command}; supported M/L/C/Z')
        op = command.upper()
        if op == 'Z':
            require(points and not closed, 'Unexpected close path')
            if points[-1] != points[0]:
                a, b = points[-1], points[0]
                points += [tuple(a[j] + (b[j] - a[j]) * t for j in range(2)) for t in (1 / 3, 2 / 3, 1)]
            closed = True
            require(index == len(tokens), 'Multiple contours are not supported')
            break
        require(not closed, 'Data after closed path')
        count = 6 if op == 'C' else 2
        require(index + count <= len(tokens), 'Incomplete SVG path command')
        values = [number(v) for v in tokens[index:index + count]]
        index += count
        origin = points[-1] if points else (0, 0)
        pairs = [tuple(values[j + k] + (origin[k] if command.islower() else 0)
                       for k in range(2)) for j in range(0, count, 2)]
        if op == 'M':
            require(not points, 'Multiple contours are not supported')
            points += pairs
            command = 'l' if command.islower() else 'L'
        elif op == 'L':
            require(points, 'Path must begin with M')
            points += [tuple(origin[j] + (pairs[0][j] - origin[j]) * t for j in range(2))
                       for t in (1 / 3, 2 / 3, 1)]
        else:
            require(points, 'Path must begin with M')
            points += pairs
    require(4 <= len(points) <= 61 and (len(points) - 1) % 3 == 0,
            'Path must contain 3k+1 controls, between 4 and 61')
    return points, closed or points[0] == points[-1]


def png_pixels(path, *, max_dimension=256):
    data = path.read_bytes()
    require(data[:8] == b'\x89PNG\r\n\x1a\n', 'Invalid PNG signature')
    pos, compressed, header, ended = 8, bytearray(), None, False
    while pos < len(data):
        require(pos + 12 <= len(data), 'Truncated PNG chunk')
        length, = struct.unpack_from('>I', data, pos)
        kind, payload = data[pos + 4:pos + 8], data[pos + 8:pos + 8 + length]
        require(pos + 12 + length <= len(data), 'Truncated PNG payload')
        crc, = struct.unpack_from('>I', data, pos + 8 + length)
        require(zlib.crc32(kind + payload) & 0xffffffff == crc, 'PNG CRC mismatch')
        pos += length + 12
        if kind == b'IHDR':
            require(header is None and length == 13, 'Invalid PNG IHDR')
            header = struct.unpack('>IIBBBBB', payload)
        elif kind == b'IDAT':
            compressed.extend(payload)
        elif kind == b'IEND':
            ended = True
            break
        elif kind in (b'tRNS', b'PLTE'):
            raise ValueError('Use an 8-bit RGB/RGBA PNG without palette/tRNS')
        elif not (kind[0] & 32):
            raise ValueError(f'Unsupported PNG critical chunk {kind!r}')
    require(header and ended, 'Incomplete PNG')
    w, h, bits, color, comp, filt, interlace = header
    require(0 < w <= max_dimension and 0 < h <= max_dimension and bits == 8 and color in (2, 6)
            and comp == filt == interlace == 0,
            f'PNG must be <={max_dimension}x{max_dimension}, RGB/RGBA8, non-interlaced')
    channels, rows = (4 if color == 6 else 3), []
    stride = w * channels
    decoder = zlib.decompressobj()
    raw = decoder.decompress(bytes(compressed), h * (stride + 1) + 1)
    require(len(raw) == h * (stride + 1) and decoder.eof and not decoder.unused_data,
            'Unexpected PNG decoded size')
    previous = bytearray(stride)
    for y in range(h):
        mode, row = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        require(mode <= 4, 'Unsupported PNG filter')
        for x in range(stride):
            a, b = (row[x - channels] if x >= channels else 0), previous[x]
            c = previous[x - channels] if x >= channels else 0
            if mode == 1:
                row[x] = (row[x] + a) & 255
            elif mode == 2:
                row[x] = (row[x] + b) & 255
            elif mode == 3:
                row[x] = (row[x] + (a + b) // 2) & 255
            elif mode == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                row[x] = (row[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(row)
        previous = row
    pixels, alpha = bytearray(), bytearray()
    for row in rows:
        for i in range(0, stride, channels):
            a_val = row[i + 3] if channels == 4 else 255
            if a_val == 0:
                pixels += b'\x00\x00'
            else:
                r, g, b = row[i:i + 3]
                pixels += struct.pack('<H', ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3))
            alpha.append(a_val)
    return w, h, bytes(pixels + alpha)
