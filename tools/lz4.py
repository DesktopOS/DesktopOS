#!/usr/bin/env python3
"""LZ4 block compressor for volume images; framing and checksums belong to desktopfs.
common/lz4.cpp reads the same format in the kernel and user space.

Sequences contain a token, literals, then an optional two-byte little-endian
match offset. Token nibbles encode literal length and match length minus four;
a nibble of 15 adds extension bytes, continued while the byte equals 255.
Matches may overlap. The final sequence contains only literals: the last five
input bytes are literals and the final match starts at least twelve bytes
before the end."""

from __future__ import annotations

MINIMUM_MATCH = 4
LAST_LITERALS = 5
MATCH_LIMIT = 12
MAXIMUM_OFFSET = 65535


def _extend(out: bytearray, value: int) -> None:
    """The "and more" bytes a nibble of fifteen introduces."""
    while value >= 255:
        out.append(255)
        value -= 255

    out.append(value)


def compress(data: bytes) -> bytes:
    """A compressed block. Never larger than the input plus its own worst-case framing."""
    out = bytearray()
    table: dict[bytes, int] = {}

    length = len(data)
    anchor = 0
    at = 0

    # Nothing may match within MATCH_LIMIT of the end, so a short input is literals and nothing else.
    while at < length - MATCH_LIMIT:
        piece = data[at : at + MINIMUM_MATCH]
        found = table.get(piece)
        table[piece] = at

        if found is None or (at - found) > MAXIMUM_OFFSET:
            at += 1
            continue

        # How far the match runs, stopping short of the literals the end has to keep.
        match = MINIMUM_MATCH
        limit = length - LAST_LITERALS - at
        while match < limit and data[found + match] == data[at + match]:
            match += 1

        literals = at - anchor
        token = (min(literals, 15) << 4) | min(match - MINIMUM_MATCH, 15)
        out.append(token)

        if literals >= 15:
            _extend(out, literals - 15)

        out += data[anchor:at]
        offset = at - found
        out.append(offset & 0xFF)
        out.append((offset >> 8) & 0xFF)

        if match - MINIMUM_MATCH >= 15:
            _extend(out, match - MINIMUM_MATCH - 15)

        at += match
        anchor = at

    # Whatever is left, as literals. A sequence with no match is how a block ends.
    literals = length - anchor
    out.append(min(literals, 15) << 4)
    if literals >= 15:
        _extend(out, literals - 15)

    out += data[anchor:]
    return bytes(out)


def decompress(data: bytes, length: int) -> bytes:
    """The other direction, for the round trip. The running system's is the one that matters."""
    out = bytearray()
    at = 0

    while at < len(data):
        token = data[at]
        at += 1

        literals = token >> 4
        if literals == 15:
            while True:
                more = data[at]
                at += 1
                literals += more
                if more != 255:
                    break

        out += data[at : at + literals]
        at += literals

        if at >= len(data):
            break

        offset = data[at] | (data[at + 1] << 8)
        at += 2

        match = (token & 15) + MINIMUM_MATCH
        if (token & 15) == 15:
            while True:
                more = data[at]
                at += 1
                match += more
                if more != 255:
                    break

        start = len(out) - offset
        if start < 0:
            raise ValueError("a match reaches back past the start of the block")

        for index in range(match):
            out.append(out[start + index])

    if len(out) != length:
        raise ValueError(f"decompressed to {len(out)} bytes and {length} were expected")

    return bytes(out)
