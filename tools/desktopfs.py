"""Shared desktopfs encoding for the image writer and checker.
Values are little-endian; block addresses use BLOCK_SIZE bytes.
See services/storage.md for the format."""

from __future__ import annotations

import ctypes
import hashlib
import struct
import sys
from typing import NamedTuple

MAGIC = b"DTOPFS\0\0"
VERSION = 3

BLOCK_SIZE = 4096

# A pointer is a block number with its flags in the top sixteen bits, a birth with the key generation it is encrypted
# under in the top sixteen, and a 128-bit check of the block, low half first. The birth is the generation the next
# commit had when the block was taken, which no older checkpoint can name. A node block holds exactly this many
# pointers with no header: a header would make the fanout 127, turning each tree-walk index step from a shift into a
# division.
POINTER_SIZE = 32
FANOUT = BLOCK_SIZE // POINTER_SIZE
POINTER = struct.Struct("<QQQQ")
assert POINTER.size == POINTER_SIZE
FIELD_MASK = (1 << 48) - 1

# The root area: the superblock, the checkpoint slots, one block each so writing one cannot damage the one it replaces,
# and the key area. A volume holds it twice, at its start and, reversed, at its end, so each copy's superblock is at
# one end of the volume.
SUPERBLOCK_BLOCK = 0
CHECKPOINT_FIRST = 1
CHECKPOINT_COUNT = 4
KEY_AREA_FIRST = CHECKPOINT_FIRST + CHECKPOINT_COUNT
KEY_AREA_BLOCKS = 4
ROOT_AREA_BLOCKS = KEY_AREA_FIRST + KEY_AREA_BLOCKS
FIRST_FREE_BLOCK = ROOT_AREA_BLOCKS


def root_block(blocks: int, at: int, end: bool) -> int:
    """Where block `at` of the root area is, in the copy at a volume's start or the one at its end."""
    return blocks - 1 - at if end else at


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

# Whether some chunk of the object is stored compressed, so its bytes are read a chunk at a time and decompressed.
FLAG_COMPRESSED = 1 << 0

# A pointer's flags. A mirrored block has a copy at its partner (partner_of), which a read falls back to. The first
# pointer of a compressed chunk records how the chunk is compressed and in how many blocks, named by that pointer and
# the ones after it; the rest of the chunk's pointers are holes.
POINTER_MIRRORED = 1 << 0
POINTER_ALGORITHM_SHIFT = 1
POINTER_ALGORITHM_MASK = 0x3 << POINTER_ALGORITHM_SHIFT
POINTER_STORED_SHIFT = 3
POINTER_STORED_MASK = 0xF << POINTER_STORED_SHIFT
ALGORITHM_LZ4 = 1


def chunk_flags(algorithm: int, stored: int) -> int:
    return (algorithm << POINTER_ALGORITHM_SHIFT) | (stored << POINTER_STORED_SHIFT)


def algorithm_of(flags: int) -> int:
    return (flags & POINTER_ALGORITHM_MASK) >> POINTER_ALGORITHM_SHIFT


def stored_of(flags: int) -> int:
    return (flags & POINTER_STORED_MASK) >> POINTER_STORED_SHIFT


MODE_MASK = 0o7777

# Times are recorded in nanoseconds since the epoch.
NANOSECONDS = 1_000_000_000

# How every pointer checks its block: XXH3-128 on a writable volume, and SHA-256 truncated to 128 bits on a sealed one.
CHECKS_XXH3 = 1
CHECKS_SHA256 = 2

# The features a checkpoint may record, which a reader that does not know one refuses. FEATURE_MIRRORED: blocks may
# have copies at their partners. FEATURE_CONVERTING: the volume is part way through being converted to another key
# generation, so its blocks are under two. FEATURE_REVERTING: the next mount returns the live volume to a snapshot
# (services/storage.md#reverting). FEATURE_NAMES_LOGGED: the intent log may hold records of names made, removed and
# renamed and of files exchanged (services/storage.md#the-intent-log). FEATURE_SHARED: more than one file names some
# blocks, which the shared-block table counts (services/storage.md#clones). FEATURE_REPLICA: the volume is a replica,
# made by receiving what another volume sent, which nothing else writes (services/storage.md#sending-and-receiving).
FEATURE_MIRRORED = 1 << 0
FEATURE_CONVERTING = 1 << 1
FEATURE_REVERTING = 1 << 2
FEATURE_NAMES_LOGGED = 1 << 3
FEATURE_SHARED = 1 << 4
FEATURE_REPLICA = 1 << 5
KNOWN_FEATURES = (
    FEATURE_MIRRORED | FEATURE_CONVERTING | FEATURE_REVERTING | FEATURE_NAMES_LOGGED | FEATURE_SHARED | FEATURE_REPLICA
)


def partner_of(block: int, distance: int) -> int:
    """Where a mirrored block's copy is: the block with the superblock's mirror distance, a power of two, flipped."""
    return block ^ distance


def mirror_distance(blocks: int) -> int:
    """The mirror distance a writable volume of that many blocks is made with: 512 MB, or on one under 2 GB the
    largest power of two no more than a quarter of it. Zero, mirroring nothing, unless the blocks an empty volume uses
    past its root area, and their copies, all fit below the root area at its end. As mirrorDistance in
    services/desktopfs/desktopfs.cpp."""
    most = (512 << 20) // BLOCK_SIZE
    distance = 1
    while distance * 2 <= blocks // 4 and distance * 2 <= most:
        distance *= 2

    # What an empty volume uses below the root area's copy at its end: the root area, the root directory's block, the
    # free map and its nodes, the object map and the table.
    map_blocks = ((blocks + 7) // 8 + BLOCK_SIZE - 1) // BLOCK_SIZE
    used = ROOT_AREA_BLOCKS + 1 + map_blocks
    count = map_blocks
    while count > 1:
        count = (count + FANOUT - 1) // FANOUT
        used += count
    used += 2

    if blocks <= 2 * ROOT_AREA_BLOCKS or distance < used or distance + used > blocks - ROOT_AREA_BLOCKS:
        return 0
    return distance


# How much of a file one compressed chunk covers, aligned within the file. A compressed chunk is stored as the length of
# its LZ4 block, four bytes, then the block, in as few blocks as hold them.
CHUNK_BLOCKS = 16
CHUNK_SIZE = CHUNK_BLOCKS * BLOCK_SIZE
CHUNK_LENGTH = struct.Struct("<I")

# type, levels, flags, mode, two reserved bytes, size, modified, created, born, parent, contents, changed, grafted, the
# root pointer, one more than the data blocks the object holds or zero for no count, and sixteen reserved bytes.
OBJECT_HEADER = struct.Struct("<BBHHHQQQQQQQQ32sQ16s")
OBJECT_HEADER_SIZE = 128
assert OBJECT_HEADER.size == OBJECT_HEADER_SIZE
OBJECTS_PER_BLOCK = BLOCK_SIZE // OBJECT_HEADER_SIZE


class Header(NamedTuple):
    """One object table entry, or the header of one of the volume's own structures."""

    kind: int = TYPE_NONE
    levels: int = 0
    flags: int = 0
    mode: int = 0
    size: int = 0
    modified: int = 0
    created: int = 0
    born: int = 0
    parent: int = 0
    contents: int = 0
    changed: int = 0
    grafted: int = 0

    # The root pointer: block, check, birth and flags.
    root: tuple[int, int, int, int] = (0, 0, 0, 0)

    # The key generation the root pointer's block is under, zero in the clear.
    key: int = 0

    # How many data blocks the object holds, its holes not counted, or None for no count, which the system takes when
    # it next loads the object's block list.
    occupied: int | None = None

    def pack(self) -> bytes:
        return OBJECT_HEADER.pack(
            self.kind,
            self.levels,
            self.flags,
            self.mode & MODE_MASK,
            0,
            self.size,
            self.modified,
            self.created,
            self.born,
            self.parent,
            self.contents,
            self.changed,
            self.grafted,
            pack_pointer(*self.root, key=self.key),
            0 if self.occupied is None else self.occupied + 1,
            bytes(16),
        )

    @property
    def compressed(self) -> bool:
        return bool(self.flags & FLAG_COMPRESSED)


def unpack_header(data: bytes, at: int = 0) -> Header:
    fields = OBJECT_HEADER.unpack_from(data, at)
    (kind, levels, flags, mode, _, size, modified, created, born, parent, contents, changed, grafted) = fields[:13]
    block, check, birth, root_flags, key = unpack_pointer(fields[13])
    occupied = fields[14] - 1 if fields[14] else None
    return Header(
        kind,
        levels,
        flags,
        mode & MODE_MASK,
        size,
        modified,
        created,
        born,
        parent,
        contents,
        changed,
        grafted,
        (block, check, birth, root_flags),
        key,
        occupied,
    )


def pack_pointer(block: int, check: int, birth: int, flags: int = 0, key: int = 0) -> bytes:
    return POINTER.pack(
        (block & FIELD_MASK) | (flags << 48),
        (birth & FIELD_MASK) | (key << 48),
        check & MASK,
        check >> 64,
    )


def unpack_pointer(data: bytes, at: int = 0) -> tuple[int, int, int, int, int]:
    """A pointer's block, check, birth, flags and key generation."""
    placed, born, low, high = POINTER.unpack_from(data, at)
    return placed & FIELD_MASK, low | (high << 64), born & FIELD_MASK, placed >> 48, born >> 48


# magic, version, blockSize, blockCount, uuid, label, how pointers check their blocks, the volume's flags, the distance
# between a mirrored block and its copy, the check, and the volume's digest as built (all zeros if unsealed).
SUPERBLOCK = struct.Struct("<8sIIQ16s64sHHIQ8s16s32s")
SUPERBLOCK_UUID_OFFSET = 24
SUPERBLOCK_FLAGS_OFFSET = 106

# The superblock's flags. VOLUME_USER marks a volume made to hold a person's files, which the namespace may choose as
# the user volume without being told its identity (services/storage.md#the-system-and-user-volumes). A reader refuses
# a volume with a flag it does not know.
VOLUME_USER = 1 << 0
KNOWN_VOLUME_FLAGS = VOLUME_USER
SUPERBLOCK_CHECK_OFFSET = 128
DIGEST_SIZE = 32
SUPERBLOCK_DIGEST_OFFSET = 144
assert SUPERBLOCK.size == SUPERBLOCK_DIGEST_OFFSET + DIGEST_SIZE

# generation, the key generation the rest is encrypted under, the check, then time, features, nextObject, blocksUsed,
# the first block of the intent log, flags, when a scrub last went over the whole volume, zero for never, and with
# FEATURE_CONVERTING the conversion under way: the key generation it converts from and the one written now, and the
# object and data block it has got to (services/storage.md#converting), then how many blocks the newest snapshot alone
# holds, and with FEATURE_REVERTING the generation of the snapshot the next mount reverts to. Then the headers of the
# volume's own structures: the object table, the object map, the free map, the snapshot table, the live volume's dead
# list, the shared blocks and the kept list. A structure the volume does not have yet has a header of zeros. At
# CHECKPOINT_REPLICA_OFFSET, a replica's: the UUID of the volume it copies, and with CHECKPOINT_RECEIVING those of the
# snapshots the stream it is part way through receiving starts from and ends in. Zeros in every checkpoint this writes.
CHECKPOINT = struct.Struct("<QH6s16sQQQQQQQHH4sQQQQ")
CHECKPOINT_CHECK_OFFSET = 16

# How much of a checkpoint stays in the clear on an encrypted volume: its generation, the key generation of the rest
# and its check, which covers the block as stored.
CHECKPOINT_CLEAR = 32
CHECKPOINT_TABLE_OFFSET = 128
CHECKPOINT_OBJECTS_OFFSET = 256
CHECKPOINT_MAP_OFFSET = 384
CHECKPOINT_SNAPSHOTS_OFFSET = 512
CHECKPOINT_DEAD_OFFSET = 640
CHECKPOINT_SHARED_OFFSET = 768
CHECKPOINT_KEPT_OFFSET = 896
CHECKPOINT_REPLICA_OFFSET = 1024

# The checkpoint's flags. Bit 0 says every block free before the commit that wrote it had been discarded, so a mount
# need not discard them all (services/storage.md#discarding-free-blocks); bit 1, CHECKPOINT_DAMAGED, that a scrub found
# a block no copy of which matched its pointer (services/storage.md#scrubbing); bit 2, CHECKPOINT_COUNTED, that the
# snapshots' counts of what each alone holds are current; bit 3, CHECKPOINT_RECEIVING, that a replica is part way
# through receiving a stream. Zero in every checkpoint this writes.
CHECKPOINT_FLAGS_OFFSET = 72
CHECKPOINT_DAMAGED = 1 << 1
CHECKPOINT_COUNTED = 1 << 2
CHECKPOINT_RECEIVING = 1 << 3

# One block of an intent log: magic, the generation of the checkpoint it extends, its place in the log, the block the
# next is written to, its check, and the records and bytes after this header it holds. A block that does not carry its
# checkpoint's generation and its place, or fails its check, ends the log.
LOG_MAGIC = b"DTOPLOG\0"
LOG_HEADER = struct.Struct("<8sQQQ16sII")
LOG_CHECK_OFFSET = 32

# object, recordLength, nameLength, type, flags. A recordLength of zero ends the block, and an object of zero is a
# removed record whose space may be reused.
DIRECTORY_RECORD = struct.Struct("<QIHBB")
DIRECTORY_RECORD_SIZE = 16
assert DIRECTORY_RECORD.size == DIRECTORY_RECORD_SIZE

LABEL_SIZE = 64

# One snapshot: generation, time, the blocks only it holds, who took it and its name's length, then its UUID and the
# UUID of the snapshot it was received from, then the object table's header, the dead list's header and the name.
SNAPSHOT_RECORD_SIZE = 1024
MAXIMUM_SNAPSHOT_NAME = 255
SNAPSHOT_HEAD = struct.Struct("<QQQHH4s16s16s")
SNAPSHOT_TABLE_OFFSET = 64
SNAPSHOT_DEAD_OFFSET = 192
SNAPSHOT_NAME_OFFSET = 320
assert SNAPSHOT_NAME_OFFSET + MAXIMUM_SNAPSHOT_NAME <= SNAPSHOT_RECORD_SIZE

# One dead list entry: a block the volume stopped using while a snapshot may still hold it, and its birth.
FREED = struct.Struct("<QQ")

# One shared-block table entry: a run's first block, how many blocks long it is, and how many files beyond one name each
# of its blocks.
SHARED = struct.Struct("<QII")

MASK = (1 << 64) - 1

# XXH3's default secret, from the reference implementation.
_SECRET = bytes.fromhex(
    "b8fe6c3923a44bbe7c01812cf721ad1cded46de9839097db7240a4a4b7b3671f"
    "cb79e64eccc0e578825ad07dccff7221b8084674f743248ee03590e6813a264c"
    "3c2852bb91c300cb88d0658b1b532ea371644897a20df94e3819ef46a9deacd8"
    "a8fa763fe39c343ff9dcbbc7c70b4f1d8a51e04bcdb45931c89f7ec9d9787364"
    "eac5ac8334d3ebc3c581a0fffa1363eb170ddd51b7f0da49d316552629d4689e"
    "2b16be587d47a1fc8ff8b8d17ad031ce45cb3a8f95160428afd7fbcabb4b407e"
)
_P32_1 = 0x9E3779B1
_P32_2 = 0x85EBCA77
_P32_3 = 0xC2B2AE3D
_P64_1 = 0x9E3779B185EBCA87
_P64_2 = 0xC2B2AE3D27D4EB4F
_P64_3 = 0x165667B19E3779F9
_P64_4 = 0x85EBCA77C2B2AE63
_P64_5 = 0x27D4EB2F165667C5


def _keys(offset: int) -> tuple[int, ...]:
    return struct.unpack_from("<8Q", _SECRET, offset)


_STRIPE_KEYS = [_keys(8 * stripe) for stripe in range(16)]
_SCRAMBLE = _keys(len(_SECRET) - 64)
_LAST = _keys(len(_SECRET) - 64 - 7)
_LOW = _keys(11)
_HIGH = _keys(len(_SECRET) - 64 - 11)


def _avalanche(value: int) -> int:
    value ^= value >> 37
    value = (value * 0x165667919E3779F9) & MASK
    return value ^ (value >> 32)


def _merge(accumulators: list[int], keys: tuple[int, ...], start: int) -> int:
    result = start
    for pair in range(4):
        product = (accumulators[2 * pair] ^ keys[2 * pair]) * (accumulators[2 * pair + 1] ^ keys[2 * pair + 1])
        result = (result + ((product & MASK) ^ (product >> 64))) & MASK
    return _avalanche(result)


def _accumulate(accumulators: list[int], lanes, keys: tuple[int, ...]) -> None:
    for lane in range(8):
        value = lanes[lane]
        keyed = value ^ keys[lane]
        accumulators[lane ^ 1] = (accumulators[lane ^ 1] + value) & MASK
        accumulators[lane] = (accumulators[lane] + (keyed & 0xFFFFFFFF) * (keyed >> 32)) & MASK


class _Hash128(ctypes.Structure):
    """XXH128_hash_t, as xxhash.h lays it out."""

    _fields_ = [("low", ctypes.c_uint64), ("high", ctypes.c_uint64)]


def _find_xxh3():
    """libxxhash's XXH3_128bits, or None where the machine has no libxxhash or one older than 0.8, whose XXH3 gave other
    values. ccache and apt each bring it."""
    names = (
        ("/opt/homebrew/lib/libxxhash.0.dylib", "/usr/local/lib/libxxhash.0.dylib")
        if sys.platform == "darwin"
        else ("libxxhash.so.0",)
    )
    for name in names:
        try:
            library = ctypes.CDLL(name)
            library.XXH_versionNumber.restype = ctypes.c_uint
            if library.XXH_versionNumber() < 800:
                continue
            function = library.XXH3_128bits
        except (OSError, AttributeError):
            continue
        function.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
        function.restype = _Hash128
        return function
    return None


_XXH3 = _find_xxh3()


def check(data: bytes) -> int:
    """XXH3-128 of a block, with the default secret and no seed, as `xxh128sum` computes it: the low half in the low 64
    bits.

    Chosen for speed and for being easy to verify across implementations rather than for cryptographic strength: it
    detects bad sectors and misdirected writes, which is a pointer check's job. Sealing an install uses a different hash
    over different data; see services/storage.md.

    libxxhash computes it where the machine has it, about a hundred times as fast as check_in_python() does elsewhere.
    """
    if _XXH3 is None:
        return check_in_python(data)
    assert len(data) > 240, "only blocks are checked"
    found = _XXH3(bytes(data), len(data))
    return found.low | (found.high << 64)


def check_in_python(data: bytes) -> int:
    """check() without libxxhash. Only XXH3's path for inputs over 240 bytes is here, which every block takes."""
    length = len(data)
    assert length > 240, "only blocks are checked"
    accumulators = [_P32_3, _P64_1, _P64_2, _P64_3, _P64_4, _P32_2, _P64_5, _P32_1]
    lanes = struct.unpack_from(f"<{length // 8}Q", data, 0)

    rounds = (length - 1) // 1024
    for round_ in range(rounds):
        for stripe in range(16):
            at = round_ * 128 + stripe * 8
            _accumulate(accumulators, lanes[at : at + 8], _STRIPE_KEYS[stripe])
        for lane in range(8):
            value = accumulators[lane]
            value ^= value >> 47
            value ^= _SCRAMBLE[lane]
            accumulators[lane] = (value * _P32_1) & MASK

    for stripe in range(((length - 1) - 1024 * rounds) // 64):
        at = rounds * 128 + stripe * 8
        _accumulate(accumulators, lanes[at : at + 8], _STRIPE_KEYS[stripe])
    _accumulate(accumulators, struct.unpack_from("<8Q", data, length - 64), _LAST)

    low = _merge(accumulators, _LOW, (length * _P64_1) & MASK)
    high = _merge(accumulators, _HIGH, ~((length * _P64_2) & MASK) & MASK)
    return low | (high << 64)


def check_bytes(value: int) -> bytes:
    """A check as a structure stores it: the low half, then the high, each little-endian."""
    return value.to_bytes(16, "little")


def check_except(block: bytes, offset: int) -> int:
    """The check of a block with its own 16-byte check field read as zeros."""
    bare = bytearray(block)
    bare[offset : offset + 16] = bytes(16)
    return check(bytes(bare))


def seal_check(data: bytes) -> int:
    """A sealed volume's check of a block: SHA-256, its first sixteen bytes read as the low and high halves, each
    little-endian. Collision resistant, unlike XXH3, so the volume's tree is a hash tree that ends in the seal."""
    return int.from_bytes(hashlib.sha256(data).digest()[:16], "little")


def seal(superblock: bytes, checkpoint: bytes) -> bytes:
    """A sealed volume's seal: SHA-256 over its superblock, with the check and digest fields read as zeros, and its one
    checkpoint. Every block below the checkpoint is checked against a pointer's SHA-256, so this covers the volume."""
    bare = bytearray(superblock[:BLOCK_SIZE])
    bare[SUPERBLOCK_CHECK_OFFSET : SUPERBLOCK_CHECK_OFFSET + 16] = bytes(16)
    bare[SUPERBLOCK_DIGEST_OFFSET : SUPERBLOCK_DIGEST_OFFSET + DIGEST_SIZE] = bytes(DIGEST_SIZE)
    return hashlib.sha256(bytes(bare) + bytes(checkpoint[:BLOCK_SIZE])).digest()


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
    """A superblock giving its volume another UUID, with its check recomputed. Both copies, at the volume's first block
    and its last, are to be replaced with it.

    The UUID appears nowhere else on the volume, so this renames it. A sealed volume is refused: its digest covers the
    superblock, so the renamed volume would no longer match it.
    """
    if superblock[:8] != MAGIC:
        raise ValueError("not a desktopfs volume")
    if any(superblock[SUPERBLOCK_DIGEST_OFFSET : SUPERBLOCK_DIGEST_OFFSET + DIGEST_SIZE]):
        raise ValueError("a sealed volume cannot be renamed")

    renamed = bytearray(superblock[:BLOCK_SIZE])
    renamed[SUPERBLOCK_UUID_OFFSET : SUPERBLOCK_UUID_OFFSET + 16] = identity
    renamed[SUPERBLOCK_CHECK_OFFSET : SUPERBLOCK_CHECK_OFFSET + 16] = check_bytes(
        check_except(bytes(renamed), SUPERBLOCK_CHECK_OFFSET)
    )
    return bytes(renamed)


# The key area: each copy holds this magic, a generation, the payload's length and its SHA-256, then from byte 64 the
# payload, which tools/keyslots.py reads. See services/storage.md#the-key-area.
KEY_AREA_MAGIC = b"DTOPKEYS"
KEY_AREA_HEAD = struct.Struct("<8sQI12s32s")
KEY_AREA_HEADER = 64
KEY_AREA_PAYLOAD = KEY_AREA_BLOCKS * BLOCK_SIZE - KEY_AREA_HEADER


def key_area_copy(generation: int, payload: bytes) -> bytes:
    """One copy of the key area, KEY_AREA_BLOCKS blocks."""
    if len(payload) > KEY_AREA_PAYLOAD:
        raise ValueError("the key area's payload is too large")
    head = KEY_AREA_HEAD.pack(KEY_AREA_MAGIC, generation, len(payload), bytes(12), hashlib.sha256(payload).digest())
    return (head + bytes(KEY_AREA_HEADER - len(head)) + payload).ljust(KEY_AREA_BLOCKS * BLOCK_SIZE, b"\0")


def read_key_area_copy(area: bytes) -> tuple[int, bytes] | None:
    """A copy's generation and payload, or None for one never written or damaged."""
    magic, generation, length, _, digest = KEY_AREA_HEAD.unpack_from(area, 0)
    if magic != KEY_AREA_MAGIC or length > KEY_AREA_PAYLOAD:
        return None
    payload = bytes(area[KEY_AREA_HEADER : KEY_AREA_HEADER + length])
    if hashlib.sha256(payload).digest() != digest:
        return None
    return generation, payload


def encrypt_checkpoint(block: bytes, number: int, cipher) -> bytes:
    """A checkpoint going to block `number` under `cipher`: all but its clear part encrypted, then checked again as
    stored. XTS encrypts each sixteen bytes apart under a tweak of their place, so the clear part can be put back."""
    stored = bytearray(cipher.encrypt(number, bytes(block)))
    stored[:CHECKPOINT_CLEAR] = block[:CHECKPOINT_CLEAR]
    stored[CHECKPOINT_CHECK_OFFSET : CHECKPOINT_CHECK_OFFSET + 16] = bytes(16)
    stored[CHECKPOINT_CHECK_OFFSET : CHECKPOINT_CHECK_OFFSET + 16] = check_bytes(check(bytes(stored)))
    return bytes(stored)


def decrypt_checkpoint(block: bytes, number: int, cipher) -> bytes:
    """What encrypt_checkpoint encrypted, with the clear part as stored."""
    plain = bytearray(cipher.decrypt(number, bytes(block)))
    plain[:CHECKPOINT_CLEAR] = block[:CHECKPOINT_CLEAR]
    return bytes(plain)
