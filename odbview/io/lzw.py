"""Pure-Python decoder for Unix ``compress`` (.Z, LZW) data.

ODB++ jobs written by older Valor/Frontline tools often store ``features`` files
as ``features.Z``. The algorithm mirrors ncompress' ``decompress()`` including
its quirk of reading codes in groups of ``n_bits`` bytes (a group is discarded
when the code width changes or a CLEAR code is read).
"""

from __future__ import annotations

MAGIC = b"\x1f\x9d"


def is_lzw(data: bytes) -> bool:
    return data[:2] == MAGIC


def decompress(data: bytes) -> bytes:
    if len(data) < 3 or data[:2] != MAGIC:
        raise ValueError("not Unix-compress (.Z) data")
    flags = data[2]
    maxbits = flags & 0x1F
    block_mode = bool(flags & 0x80)
    if not 9 <= maxbits <= 16:
        raise ValueError("unsupported .Z max code width")
    maxmaxcode = 1 << maxbits

    n_bits = 9
    maxcode = (1 << n_bits) - 1
    free_ent = 257 if block_mode else 256
    clear_flg = False

    table: list[bytes] = [bytes((i,)) for i in range(256)]
    table.extend([b""] * (maxmaxcode - 256 + 1))

    pos = 3
    end = len(data)
    buf = 0
    offset = 0
    size = 0
    out = bytearray()
    oldcode = -1
    first = True

    while True:
        # ---- getcode() ----
        if clear_flg or offset >= size or free_ent > maxcode:
            if free_ent > maxcode:
                n_bits += 1
                maxcode = maxmaxcode if n_bits == maxbits else (1 << n_bits) - 1
            if clear_flg:
                n_bits = 9
                maxcode = (1 << n_bits) - 1
                clear_flg = False
            if pos >= end:
                break
            chunk = data[pos:pos + n_bits]
            pos += len(chunk)
            buf = int.from_bytes(chunk, "little")
            offset = 0
            size = len(chunk) * 8 - (n_bits - 1)
            if size <= 0:
                break
        code = (buf >> offset) & ((1 << n_bits) - 1)
        offset += n_bits

        # ---- decode ----
        if first:
            if code > 255:
                raise ValueError("corrupt .Z data (bad first code)")
            out.append(code)
            oldcode = code
            first = False
            continue
        if code == 256 and block_mode:
            clear_flg = True
            free_ent = 256
            continue
        incode = code
        if code >= free_ent:
            if code > free_ent or oldcode < 0:
                raise ValueError("corrupt .Z data")
            prev = table[oldcode]
            entry = prev + prev[:1]
        else:
            entry = table[code]
        out += entry
        if free_ent < maxmaxcode:
            table[free_ent] = table[oldcode] + entry[:1]
            free_ent += 1
        oldcode = incode
    return bytes(out)


def compress(data: bytes, maxbits: int = 16) -> bytes:
    """Unix-compress encoder (no CLEAR codes). Used to build test fixtures."""
    out = bytearray(MAGIC + bytes((maxbits | 0x80,)))
    if not data:
        return bytes(out)
    maxmaxcode = 1 << maxbits
    n_bits = 9
    maxcode = (1 << n_bits) - 1
    free_ent = 257
    buf = 0
    offset = 0
    codes: dict[tuple[int, int], int] = {}

    def output(code: int) -> None:
        nonlocal buf, offset, n_bits, maxcode
        buf |= code << offset
        offset += n_bits
        if offset == n_bits * 8:
            out.extend(buf.to_bytes(n_bits, "little"))
            buf = 0
            offset = 0
        if free_ent > maxcode:
            if offset > 0:
                out.extend(buf.to_bytes(n_bits, "little"))
                buf = 0
                offset = 0
            n_bits += 1
            maxcode = maxmaxcode if n_bits == maxbits else (1 << n_bits) - 1

    ent = data[0]
    for c in data[1:]:
        key = (ent, c)
        nxt = codes.get(key)
        if nxt is not None:
            ent = nxt
            continue
        output(ent)
        ent = c
        if free_ent < maxmaxcode:
            codes[key] = free_ent
            free_ent += 1
    output(ent)
    if offset > 0:
        out.extend(buf.to_bytes((offset + 7) // 8, "little"))
    return bytes(out)
