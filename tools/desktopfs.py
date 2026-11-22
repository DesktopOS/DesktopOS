#!/usr/bin/env python3
"""Shared desktopfs encoding for the image writer and checker.
Values are little-endian; block addresses use BLOCK_SIZE bytes.
See services/storage.md for the format."""

from __future__ import annotations

import hashlib
import struct

MAGIC = b"DTOPFS\0\0"
VERSION = 2

BLOCK_SIZE = 4096

# A pointer is a block number, the hash of its contents, which makes the tree a Merkle tree, and its birth: the
# generation the next commit had when the block was taken, which no older checkpoint can name. Eight bytes written as
# zero keep the fanout a power of two. A node block holds exactly this many pointers with no header: a header would make
# the fanout 127, turning each tree-walk index step from a shift into a division.
POINTER_SIZE = 32
FANOUT = BLOCK_SIZE // POINTER_SIZE
POINTER = struct.Struct("<QQQ8s")
assert POINTER.size == POINTER_SIZE

# Block 0 is the superblock, written once. The checkpoint slots follow, one block each, so writing one cannot damage the
# one it replaces.
SUPERBLOCK_BLOCK = 0
CHECKPOINT_FIRST = 1
CHECKPOINT_COUNT = 4
FIRST_FREE_BLOCK = CHECKPOINT_FIRST + CHECKPOINT_COUNT

# Object 0 is never allocated: DirectoryEntry.inode must be nonzero, since zero inodes make programs such as zsh
# misidentify directories (zsh concluded it was in $HOME everywhere). Nor is object 1, so the root has the number 2
# that Unix gives a root directory.
OBJECT_NONE = 0
OBJECT_ROOT = 2
FIRST_OBJECT = 3

TYPE_NONE = 0
TYPE_FILE = 1
TYPE_DIRECTORY = 2
TYPE_SYMLINK = 3

# What an object written before modes were stored records instead of one. Neither is written any more.
FLAG_EXECUTABLE = 1 << 0
FLAG_READ_ONLY = 1 << 1

# Whether the object's bytes are stored compressed. Its tree then covers the compressed stream rather than the file,
# which is why the header carries both lengths.
FLAG_COMPRESSED = 1 << 2

# Whether the flags' top twelve bits hold the object's permission bits (0o7777), as st_mode has them below its type.
# An object without it was written before modes were stored and has LEGACY_MODE, less the owner's write bit if it is
# marked read-only. See services/storage.md#metadata-and-images.
FLAG_MODE = 1 << 3
MODE_SHIFT = 4
MODE_MASK = 0o7777
LEGACY_MODE = 0o700


def mode_flags(mode: int) -> int:
    """The header flags recording `mode`."""
    return FLAG_MODE | ((mode & MODE_MASK) << MODE_SHIFT)


def mode_of(flags: int) -> int:
    """The mode header flags record."""
    if flags & FLAG_MODE:
        return (flags >> MODE_SHIFT) & MODE_MASK
    return LEGACY_MODE & ~0o200 if flags & FLAG_READ_ONLY else LEGACY_MODE


# How much of a file one compressed chunk covers.
CHUNK_SIZE = 16 * BLOCK_SIZE

# The table at the start of a compressed object's stream: the chunk count, then each chunk's stored length. Padded to
# eight bytes so the first chunk is aligned.
CHUNK_COUNT = struct.Struct("<I")
CHUNK_LENGTH = struct.Struct("<I")

# type, flags, levels, size, modified, created, stored, and the root pointer without its reserved bytes: block,
# checksum and birth
OBJECT_HEADER = struct.Struct("<HHIQQQQQQQ")
OBJECT_HEADER_SIZE = 64
assert OBJECT_HEADER.size == OBJECT_HEADER_SIZE
OBJECTS_PER_BLOCK = BLOCK_SIZE // OBJECT_HEADER_SIZE

# magic, version, blockSize, blockCount, uuid, label, checkpointFirst, checkpointCount, checksum, and the volume's
# digest as built (all zeros if unsealed).
SUPERBLOCK = struct.Struct("<8sIIQ16s64sIIQ32s")
SUPERBLOCK_UUID_OFFSET = 24
SUPERBLOCK_CHECKSUM_OFFSET = 112
DIGEST_SIZE = 32
SUPERBLOCK_DIGEST_OFFSET = 120
assert SUPERBLOCK.size == SUPERBLOCK_DIGEST_OFFSET + DIGEST_SIZE

# generation, checksum, nextObject, blocksUsed and time, then the headers of the volume's own structures: the object
# table, the free map, the snapshot table and the live volume's dead list. A structure the volume does not have yet has
# a header of zeros.
CHECKPOINT = struct.Struct("<QQQQQ")
CHECKPOINT_CHECKSUM_OFFSET = 8
CHECKPOINT_TABLE_OFFSET = 64
CHECKPOINT_MAP_OFFSET = 128
CHECKPOINT_SNAPSHOTS_OFFSET = 192
CHECKPOINT_DEAD_OFFSET = 256

# The first block of the checkpoint's intent log, or zero for none: what fsync made durable since the checkpoint, which
# a mount replays. Zero in every checkpoint this writes. See services/storage.md, The intent log.
CHECKPOINT_LOG = struct.Struct("<Q")
CHECKPOINT_LOG_OFFSET = 40

# The checkpoint's flags. Bit 0 says every block free before the commit that wrote it had been discarded, so a mount
# need not discard them all. Zero in every checkpoint this writes. See services/storage.md, Discarding free blocks.
CHECKPOINT_FLAGS_OFFSET = 48

# One block of an intent log: magic, the generation of the checkpoint it extends, its place in the log, the block the
# next is written to, its checksum, and the records and bytes after this header it holds. A block that does not carry
# its checkpoint's generation and its place, or fails its checksum, ends the log.
LOG_MAGIC = b"DTOPLOG\0"
LOG_HEADER = struct.Struct("<8sQQQQII")
LOG_CHECKSUM_OFFSET = 32

# object, recordLength, nameLength, type, flags. A recordLength of zero ends the block, and an object of zero is a
# removed record whose space may be reused.
DIRECTORY_RECORD = struct.Struct("<QIHBB")
DIRECTORY_RECORD_SIZE = 16
assert DIRECTORY_RECORD.size == DIRECTORY_RECORD_SIZE

LABEL_SIZE = 64

# One snapshot: a kept root, its dead list and its name. generation, time and the name's length, then the object
# table's header, the dead list's header and the name.
SNAPSHOT_RECORD_SIZE = 512
MAXIMUM_SNAPSHOT_NAME = 168
SNAPSHOT_HEAD = struct.Struct("<QQH")
SNAPSHOT_TABLE_OFFSET = 64
SNAPSHOT_DEAD_OFFSET = 128
SNAPSHOT_NAME_OFFSET = 192
assert SNAPSHOT_NAME_OFFSET + MAXIMUM_SNAPSHOT_NAME <= SNAPSHOT_RECORD_SIZE

# One dead list entry: a block the volume stopped using while a snapshot may still hold it, and its birth.
FREED = struct.Struct("<QQ")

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

    Chosen for speed and for being easy to verify across implementations rather than for cryptographic strength: it
    detects bad sectors and misdirected writes, which is a pointer checksum's job. Sealing an install uses a different
    hash over different data; see services/storage.md.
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
    """SHA-256 over the blocks a volume uses, in order.

    What xxHash64 cannot do: a pointer checksum detects bad sectors and misdirected writes but is not collision
    resistant. This answers a different question (is this the volume that was built?), once, of a volume written once,
    so it can afford to be expensive.

    Block zero is hashed with its checksum and digest fields read as zeros, so the digest does not depend on the two
    fields written after it is computed.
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

    Zero means the root pointer names the single data block directly; one means a node of FANOUT pointers to data
    blocks, and so on.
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
    """Directory records are 8-byte aligned so scanning them is cheap."""
    return (DIRECTORY_RECORD_SIZE + len(name) + 7) & ~7


def with_identity(superblock: bytes, identity: bytes) -> bytes:
    """A superblock giving its volume another UUID, with its checksum recomputed.

    The UUID appears nowhere else on the volume, so this renames it. A sealed volume is refused: its digest covers the
    superblock, so the renamed volume would no longer match it.
    """
    if superblock[:8] != MAGIC:
        raise ValueError("not a desktopfs volume")
    if any(superblock[SUPERBLOCK_DIGEST_OFFSET : SUPERBLOCK_DIGEST_OFFSET + DIGEST_SIZE]):
        raise ValueError("a sealed volume cannot be renamed")

    renamed = bytearray(superblock[:BLOCK_SIZE])
    renamed[SUPERBLOCK_UUID_OFFSET : SUPERBLOCK_UUID_OFFSET + 16] = identity
    renamed[SUPERBLOCK_CHECKSUM_OFFSET : SUPERBLOCK_CHECKSUM_OFFSET + 8] = bytes(8)
    digest = checksum(bytes(renamed))
    renamed[SUPERBLOCK_CHECKSUM_OFFSET : SUPERBLOCK_CHECKSUM_OFFSET + 8] = digest.to_bytes(8, "little")
    return bytes(renamed)
