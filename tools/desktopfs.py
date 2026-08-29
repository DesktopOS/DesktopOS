#!/usr/bin/env python3
"""The desktopfs on-disk format, shared by the image writer and the checker.

One module rather than two copies, because a format written by one program and read by another is
exactly the thing that drifts. See services/storage.md for what the structures mean and why they
are shaped this way; this file is the encoding and nothing else.

Everything is little-endian, and every offset here is in filesystem blocks of BLOCK_SIZE bytes.
"""

from __future__ import annotations

import hashlib
import struct

MAGIC = b"DTOPFS\0\0"
VERSION = 1

BLOCK_SIZE = 4096

# A pointer is the block it names and the hash of what is there, which is what makes the tree a
# Merkle tree. A block of nothing but pointers holds exactly this many, and holds no header: a
# header would make the fanout 255 and turn every index in a walk from a shift into a division.
POINTER_SIZE = 16
FANOUT = BLOCK_SIZE // POINTER_SIZE
POINTER = struct.Struct("<QQ")

# Block 0 is the superblock and is written once. The checkpoint slots follow it, one block each so
# that writing one cannot damage the one it replaces.
SUPERBLOCK_BLOCK = 0
CHECKPOINT_FIRST = 1
CHECKPOINT_COUNT = 4
FIRST_FREE_BLOCK = CHECKPOINT_FIRST + CHECKPOINT_COUNT

# Object 0 is never allocated: DirectoryEntry.inode has to be nonzero, and zero inodes are what made
# zsh believe it was in $HOME wherever it was.
OBJECT_NONE = 0
OBJECT_FREE_MAP = 1
OBJECT_ROOT = 2
FIRST_OBJECT = 3

TYPE_NONE = 0
TYPE_FILE = 1
TYPE_DIRECTORY = 2
TYPE_SYMLINK = 3

FLAG_EXECUTABLE = 1 << 0
FLAG_READ_ONLY = 1 << 1

# Whether the object's bytes are stored compressed. Its tree then covers the compressed stream
# rather than the file, which is why the header carries both lengths.
FLAG_COMPRESSED = 1 << 2

# How much of a file one compressed chunk covers.
CHUNK_SIZE = 16 * BLOCK_SIZE

# The table at the front of a compressed object's stream: how many chunks, then each one's stored
# length. Padded to eight so the first chunk starts aligned.
CHUNK_COUNT = struct.Struct("<I")
CHUNK_LENGTH = struct.Struct("<I")

# type, flags, levels, size, modified, created, root block, root checksum, stored, reserved
OBJECT_HEADER = struct.Struct("<HHIQQQQQQ8s")
OBJECT_HEADER_SIZE = 64
assert OBJECT_HEADER.size == OBJECT_HEADER_SIZE
OBJECTS_PER_BLOCK = BLOCK_SIZE // OBJECT_HEADER_SIZE

# magic, version, blockSize, blockCount, uuid, label, checkpointFirst, checkpointCount, checksum,
# and the digest of the volume as it was built -- all zeroes for one that was not sealed.
SUPERBLOCK = struct.Struct("<8sIIQ16s64sIIQ32s")
SUPERBLOCK_CHECKSUM_OFFSET = 112
DIGEST_SIZE = 32
SUPERBLOCK_DIGEST_OFFSET = 120
assert SUPERBLOCK.size == SUPERBLOCK_DIGEST_OFFSET + DIGEST_SIZE

# generation, checksum, nextObject, blocksUsed, then the object table's own 64-byte header, then the
# snapshot table's object number and the time it was written.
CHECKPOINT = struct.Struct("<QQQQ")
CHECKPOINT_CHECKSUM_OFFSET = 8
CHECKPOINT_TABLE_OFFSET = CHECKPOINT.size
CHECKPOINT_TAIL = struct.Struct("<QQ")

# object, recordLength, nameLength, type, flags. A recordLength of zero ends the block, and an
# object of zero is a record that was removed and may be reused.
DIRECTORY_RECORD = struct.Struct("<QIHBB")
DIRECTORY_RECORD_SIZE = 16
assert DIRECTORY_RECORD.size == DIRECTORY_RECORD_SIZE

LABEL_SIZE = 64

# One snapshot: a root that was kept, and a name for it. generation, time, then the object table's
# own 64-byte header, then the name's length and the name.
SNAPSHOT_RECORD_SIZE = 256
MAXIMUM_SNAPSHOT_NAME = 168
SNAPSHOT_HEAD = struct.Struct("<QQ")
SNAPSHOT_TABLE_OFFSET = 16
SNAPSHOT_NAME_LENGTH_OFFSET = 80
SNAPSHOT_NAME_OFFSET = 88
assert SNAPSHOT_NAME_OFFSET + MAXIMUM_SNAPSHOT_NAME <= SNAPSHOT_RECORD_SIZE

MASK = (1 << 64) - 1

_P1 = 0x9E3779B185EBCA87
_P2 = 0xC2B2AE3D27D4EB4F
_P3 = 0x165667B19E3779F9
_P4 = 0x85EBCA77C2B2AE63
_P5 = 0x27D4EB2F165667C5


def _rotl(value: int, count: int) -> int:
    return ((value << count) | (value >> (64 - count))) & MASK


def _round(accumulator: int, lane: int) -> int:
    accumulator = (accumulator + lane * _P2) & MASK
    return (_rotl(accumulator, 31) * _P1) & MASK


def _merge(accumulator: int, lane: int) -> int:
    accumulator ^= _round(0, lane)
    return ((accumulator * _P1) + _P4) & MASK


def checksum(data: bytes, seed: int = 0) -> int:
    """xxHash64.

    Chosen for being fast and easy to be sure of rather than for being cryptographic: it catches a
    bad sector and a misdirected write, which is what a pointer's checksum is for. Signing an
    install is a different hash over a different thing -- see services/storage.md.
    """
    length = len(data)
    index = 0

    if length >= 32:
        v1 = (seed + _P1 + _P2) & MASK
        v2 = (seed + _P2) & MASK
        v3 = seed
        v4 = (seed - _P1) & MASK

        while index + 32 <= length:
            lanes = struct.unpack_from("<QQQQ", data, index)
            v1 = _round(v1, lanes[0])
            v2 = _round(v2, lanes[1])
            v3 = _round(v3, lanes[2])
            v4 = _round(v4, lanes[3])
            index += 32

        result = (_rotl(v1, 1) + _rotl(v2, 7) + _rotl(v3, 12) + _rotl(v4, 18)) & MASK
        result = _merge(result, v1)
        result = _merge(result, v2)
        result = _merge(result, v3)
        result = _merge(result, v4)
    else:
        result = (seed + _P5) & MASK

    result = (result + length) & MASK

    while index + 8 <= length:
        (lane,) = struct.unpack_from("<Q", data, index)
        result ^= _round(0, lane)
        result = ((_rotl(result, 27) * _P1) + _P4) & MASK
        index += 8

    if index + 4 <= length:
        (lane,) = struct.unpack_from("<I", data, index)
        result ^= (lane * _P1) & MASK
        result = ((_rotl(result, 23) * _P2) + _P3) & MASK
        index += 4

    while index < length:
        result ^= (data[index] * _P5) & MASK
        result = (_rotl(result, 11) * _P1) & MASK
        index += 1

    result ^= result >> 33
    result = (result * _P2) & MASK
    result ^= result >> 29
    result = (result * _P3) & MASK
    result ^= result >> 32
    return result


def seal(image: bytes, blocks: int, used) -> bytes:
    """SHA-256 over the blocks a volume is using, in order.

    The one thing xxHash64 cannot do. A pointer's checksum catches a bad sector and a misdirected
    write; it is not collision resistant and was never meant to be. This answers a different
    question -- is this the volume that was built? -- and it can afford to be expensive because it
    is asked once, of a volume that is written once.

    Block zero is taken with its own checksum and digest read as zeroes, so that what is covered
    does not depend on either of the two fields that are written after it is computed.
    """
    digest = hashlib.sha256()
    for block in range(blocks):
        if not used(block):
            continue

        at = block * BLOCK_SIZE
        data = image[at : at + BLOCK_SIZE]
        if block == 0:
            bare = bytearray(data)
            bare[SUPERBLOCK_CHECKSUM_OFFSET : SUPERBLOCK_CHECKSUM_OFFSET + 8] = bytes(8)
            bare[SUPERBLOCK_DIGEST_OFFSET : SUPERBLOCK_DIGEST_OFFSET + DIGEST_SIZE] = bytes(DIGEST_SIZE)
            data = bytes(bare)

        digest.update(data)

    return digest.digest()


def levels_for(blocks: int) -> int:
    """How many pointer-node levels an object of that many data blocks needs.

    Zero is the root pointer naming the one data block directly; one is a node of FANOUT pointers to
    data blocks, and so on.
    """
    if blocks <= 1:
        return 0

    levels = 1
    capacity = FANOUT
    while capacity < blocks:
        capacity *= FANOUT
        levels += 1

    return levels


def record_length(name: bytes) -> int:
    """A directory record is eight-byte aligned so that a scan of one is cheap."""
    return (DIRECTORY_RECORD_SIZE + len(name) + 7) & ~7
