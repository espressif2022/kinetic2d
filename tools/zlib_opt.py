#!/usr/bin/env python3
"""Lossless RFC 1950 zlib/zopfli compression and container recompression helpers."""

from __future__ import annotations

from concurrent.futures import ProcessPoolExecutor
import struct
import zlib


def compress_zlib(raw: bytes, *, optimize: bool = False, iterations: int = 12) -> bytes:
    """Compress raw bytes into a standard zlib stream, strictly no larger than zlib level 9."""
    best = zlib.compress(raw, 9)
    if optimize:
        import zopfli.zlib

        cand = zopfli.zlib.compress(raw, numiterations=iterations)
        if len(cand) < len(best):
            best = cand
    return best


def recompress_zlib(comp: bytes, *, iterations: int = 12) -> bytes:
    """Losslessly recompress an existing zlib stream with zopfli; never expands."""
    import zopfli.zlib

    raw = zlib.decompress(comp)
    cand = zopfli.zlib.compress(raw, numiterations=iterations)
    if len(cand) < len(comp):
        assert zlib.decompress(cand) == raw
        return cand
    return comp


def optimize_ath1(data: bytes, *, iterations: int = 12) -> bytes:
    if data[:4] != b"ATH1":
        raise ValueError("Expected ATH1 asset")
    w, h, views, top, max_raw = struct.unpack_from("<4HI", data, 4)
    offs = struct.unpack_from(f"<{views + 1}I", data, 16)
    chunks = [
        data[offs[i] : offs[i] + 8] + recompress_zlib(data[offs[i] + 8 : offs[i + 1]], iterations=iterations)
        for i in range(views)
    ]
    new_offs = [16 + 4 * (views + 1)]
    for c in chunks:
        new_offs.append(new_offs[-1] + len(c))
    return struct.pack("<4s4HI", b"ATH1", w, h, views, top, max_raw) + struct.pack(f"<{views + 1}I", *new_offs) + b"".join(chunks)


def optimize_atd1(data: bytes, *, head_crc: int | None = None, iterations: int = 12) -> bytes:
    if data[:4] != b"ATD1":
        raise ValueError("Expected ATD1 asset")
    w, h, views, top, total_raw, hcrc = struct.unpack_from("<4HII", data, 4)
    if head_crc is not None:
        hcrc = head_crc & 0xFFFFFFFF
    offs = struct.unpack_from(f"<{views + 1}I", data, 20)
    chunks = [recompress_zlib(data[offs[i] : offs[i + 1]], iterations=iterations) for i in range(views)]
    new_offs = [20 + 4 * (views + 1)]
    for c in chunks:
        new_offs.append(new_offs[-1] + len(c))
    return (
        struct.pack("<4s4HII", b"ATD1", w, h, views, top, total_raw, hcrc)
        + struct.pack(f"<{views + 1}I", *new_offs)
        + b"".join(chunks)
    )


def rebind_atd1_head_crc(data: bytes, head_crc: int) -> bytes:
    if data[:4] != b"ATD1" or len(data) < 20:
        raise ValueError("Expected ATD1 asset")
    return data[:16] + struct.pack("<I", head_crc & 0xFFFFFFFF) + data[20:]


def rebind_emo2_head_crc(data: bytes, head_crc: int) -> bytes:
    hdr = list(struct.unpack_from("<4sHHIIIHH4BHHII", data, 0))
    if hdr[0] != b"EMO2":
        raise ValueError("Expected EMO2 asset")
    hsz, turn_sz = hdr[2], hdr[15]
    if turn_sz == 0:
        return data
    turn_start = len(data) - turn_sz
    turn = data[turn_start:]
    if turn[:4] != b"ATD1":
        return data
    new_turn = rebind_atd1_head_crc(turn, head_crc)
    new_body = data[hsz:turn_start] + new_turn
    hdr[5] = zlib.crc32(new_body) & 0xFFFFFFFF
    return struct.pack("<4sHHIIIHH4BHHII", *hdr) + new_body


def optimize_emo2(data: bytes, *, head_crc: int | None = None, iterations: int = 12) -> bytes:
    hdr = list(struct.unpack_from("<4sHHIIIHH4BHHII", data, 0))
    magic, ver, hsz, flags, tot, crc, nslots, nhid, pol, held, nmir, nclp, tw, th, tcomp, turn_sz = hdr
    if magic != b"EMO2":
        raise ValueError("Expected EMO2 asset")
    body = bytearray(data[hsz:])
    pos = 0
    str_sz = struct.unpack_from("<I", body, pos)[0]
    pos += 4 + str_sz + nhid * 4 + nmir * 4 + nclp * 12
    slot_table_pos = pos
    slot_sz = 36
    orig_recs = [list(struct.unpack_from("<IHH4f3I", body, slot_table_pos + i * slot_sz)) for i in range(nslots)]
    payloads = [
        recompress_zlib(data[rec[7] : rec[7] + rec[8]], iterations=iterations)
        for rec in orig_recs
    ]
    new_body = bytearray(body[:slot_table_pos]) + b"\x00" * (nslots * slot_sz)
    new_recs = [list(r) for r in orig_recs]
    for i, rec in enumerate(new_recs):
        doff = hsz + len(new_body)
        rec[7] = doff
        rec[8] = len(payloads[i])
        struct.pack_into("<IHH4f3I", new_body, slot_table_pos + i * slot_sz, *rec)
        new_body.extend(payloads[i])
    while (hsz + len(new_body)) & 3:
        new_body.append(0)

    new_tcomp = tcomp
    if tcomp:
        orig_end = max((r[7] + r[8] for r in orig_recs), default=hsz + slot_table_pos)
        t_start = (orig_end + 3) & ~3
        t_bytes = recompress_zlib(data[t_start : t_start + tcomp], iterations=iterations)
        new_tcomp = len(t_bytes)
        new_body.extend(t_bytes)
        while (hsz + len(new_body)) & 3:
            new_body.append(0)

    new_turn = b""
    if turn_sz:
        turn_orig = data[len(data) - turn_sz :]
        if turn_orig[:4] == b"ATD1":
            new_turn = optimize_atd1(turn_orig, head_crc=head_crc, iterations=iterations)
        elif turn_orig[:4] == b"ATR2":
            new_turn = optimize_atr2(turn_orig, iterations=iterations)
        else:
            new_turn = turn_orig
        new_body.extend(new_turn)

    hdr[4] = hsz + len(new_body)
    hdr[5] = zlib.crc32(new_body) & 0xFFFFFFFF
    hdr[14] = new_tcomp
    hdr[15] = len(new_turn)
    return struct.pack("<4sHHIIIHH4BHHII", *hdr) + bytes(new_body)


def optimize_swk1(data: bytes, *, iterations: int = 12) -> bytes:
    if data[:4] != b"SWK1":
        raise ValueError("Expected SWK1 asset")
    _, v0, v1, cw, ch = struct.unpack_from("<4sHHHH", data, 0)
    pos = 12
    entries = []
    for _ in range(v0 + v1):
        view_idx, slot_id, x_q4, y_q4, w, h, px_q4, py_q4, psz = struct.unpack_from("<BBhhHHhhI", data, pos)
        pos += 18
        payload = data[pos : pos + psz]
        pos += psz
        if payload[:4] in (b"ATHX", b"ATHM"):
            payload = payload[:12] + recompress_zlib(payload[12:], iterations=iterations)
        elif payload[:4] != b"ATHR":
            payload = recompress_zlib(payload, iterations=iterations)
        entries.append((view_idx, slot_id, x_q4, y_q4, w, h, px_q4, py_q4, payload))
    trailer = data[pos:]
    out = bytearray(struct.pack("<4sHHHH", b"SWK1", v0, v1, cw, ch))
    for view_idx, slot_id, x_q4, y_q4, w, h, px_q4, py_q4, payload in entries:
        out.extend(struct.pack("<BBhhHHhhI", view_idx, slot_id, x_q4, y_q4, w, h, px_q4, py_q4, len(payload)))
        out.extend(payload)
    out.extend(trailer)
    return bytes(out)


def optimize_swkp(data: bytes, *, iterations: int = 12) -> bytes:
    if data[:4] != b"SWKP":
        raise ValueError("Expected SWKP asset")
    _, cnt, res = struct.unpack_from("<4sHH", data, 0)
    hdr_sz = 8 + cnt * 12
    items = []
    for i in range(cnt):
        oid, off, sz = struct.unpack_from("<4sII", data, 8 + i * 12)
        items.append((oid, optimize_swk1(data[off : off + sz], iterations=iterations)))
    toc = bytearray(struct.pack("<4sHH", b"SWKP", cnt, res))
    body = bytearray()
    off = hdr_sz
    for oid, blob in items:
        toc.extend(struct.pack("<4sII", oid, off, len(blob)))
        body.extend(blob)
        off += len(blob)
    return bytes(toc) + bytes(body)


def optimize_zem1(data: bytes, *, iterations: int = 12) -> bytes:
    if data[:4] != b"ZEM1":
        raise ValueError("Expected ZEM1 asset")
    raw_sz = struct.unpack_from("<I", data, 4)[0]
    return struct.pack("<4sI", b"ZEM1", raw_sz) + recompress_zlib(data[8:], iterations=iterations)


def optimize_atr2(data: bytes, *, iterations: int = 12) -> bytes:
    if data[:4] != b"ATR2":
        raise ValueError("Expected ATR2 asset")
    w, h, views, top, total_raw = struct.unpack_from("<4HI", data, 4)
    offs = struct.unpack_from(f"<{views + 1}I", data, 16)
    chunks = [recompress_zlib(data[offs[i] : offs[i + 1]], iterations=iterations) for i in range(views)]
    new_offs = [16 + 4 * (views + 1)]
    for c in chunks:
        new_offs.append(new_offs[-1] + len(c))
    return (
        struct.pack("<4s4HI", b"ATR2", w, h, views, top, total_raw)
        + struct.pack(f"<{views + 1}I", *new_offs)
        + b"".join(chunks)
    )


def optimize_prp1(data: bytes, *, iterations: int = 12) -> bytes:
    if data[:4] != b"PRP1":
        raise ValueError("Expected PRP1 asset")
    return data[:20] + recompress_zlib(data[20:], iterations=iterations)


def optimize_pse1(data: bytes, *, iterations: int = 12) -> bytes:
    if data[:4] != b"PSE1":
        raise ValueError("Expected PSE1 asset")
    return data[:48] + recompress_zlib(data[48:], iterations=iterations)


def optimize_prg1(data: bytes, *, iterations: int = 12) -> bytes:
    if data[:4] != b"PRG1":
        raise ValueError("Expected PRG1 asset")
    return data[:16] + recompress_zlib(data[16:], iterations=iterations)


def optimize_blob(data: bytes, *, iterations: int = 12) -> bytes:
    magic = data[:4]
    if magic == b"ATH1":
        return optimize_ath1(data, iterations=iterations)
    if magic == b"ATD1":
        return optimize_atd1(data, iterations=iterations)
    if magic == b"ATR2":
        return optimize_atr2(data, iterations=iterations)
    if magic == b"EMO2":
        return optimize_emo2(data, iterations=iterations)
    if magic == b"SWK1":
        return optimize_swk1(data, iterations=iterations)
    if magic == b"SWKP":
        return optimize_swkp(data, iterations=iterations)
    if magic == b"ZEM1":
        return optimize_zem1(data, iterations=iterations)
    if magic == b"PRP1":
        return optimize_prp1(data, iterations=iterations)
    if magic == b"PSE1":
        return optimize_pse1(data, iterations=iterations)
    if magic == b"PRG1":
        return optimize_prg1(data, iterations=iterations)
    return data
