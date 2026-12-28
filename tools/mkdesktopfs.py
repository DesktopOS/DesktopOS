#!/usr/bin/env python3
"""Build or check a desktopfs volume image.
Write a directory tree with sequential allocation and an initial checkpoint.
--update writes an existing image's live tree again with entries added, which is how files reach a
user volume from the host.
--check validates checks, records, object headers, reachability and allocation.
--encrypt encrypts a new volume, or with --update one in the clear, under a password read from --password-file, and
prints a recovery key; --check, --list, --read and --update read an encrypted one with --password-file or
--recovery-file. That needs OpenSSL's libcrypto (tools/crypto.py).
Allocation follows input order; a new image's files are dated as the file --date-file names says, else
SOURCE_DATE_EPOCH, or 2000-01-01. An update keeps the dates of what the volume holds and gives what it adds the present
one, so that a program can tell that a file changed.
A sealed volume is as large as what it holds unless --size says otherwise, since nothing will ever use its free space.
See services/storage.md and tools/desktopfs.py for the format."""

from __future__ import annotations

import argparse
import collections
import concurrent.futures
import os
import re
import stat
import sys
import time
import uuid as uuidlib
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import lz4
import parallelism
from desktopfs import (
    ALGORITHM_LZ4,
    BLOCK_SIZE,
    CHECKPOINT,
    CHECKPOINT_CHECK_OFFSET,
    CHECKPOINT_COUNT,
    CHECKPOINT_COUNTED,
    CHECKPOINT_DAMAGED,
    CHECKPOINT_DEAD_OFFSET,
    CHECKPOINT_FIRST,
    CHECKPOINT_KEPT_OFFSET,
    CHECKPOINT_MAP_OFFSET,
    CHECKPOINT_OBJECTS_OFFSET,
    CHECKPOINT_SHARED_OFFSET,
    CHECKPOINT_SNAPSHOTS_OFFSET,
    CHECKPOINT_TABLE_OFFSET,
    CHECKS_SHA256,
    CHECKS_XXH3,
    CHUNK_BLOCKS,
    CHUNK_LENGTH,
    CHUNK_SIZE,
    DIGEST_SIZE,
    DIRECTORY_RECORD,
    DIRECTORY_RECORD_SIZE,
    FANOUT,
    FEATURE_CONVERTING,
    FEATURE_MIRRORED,
    FEATURE_SHARED,
    FIRST_FREE_BLOCK,
    FIRST_OBJECT,
    FLAG_COMPRESSED,
    FREED,
    KEY_AREA_BLOCKS,
    KEY_AREA_FIRST,
    KNOWN_FEATURES,
    KNOWN_VOLUME_FLAGS,
    LABEL_SIZE,
    LOG_CHECK_OFFSET,
    LOG_HEADER,
    LOG_MAGIC,
    MAGIC,
    NANOSECONDS,
    OBJECT_HEADER_SIZE,
    OBJECT_ROOT,
    POINTER_MIRRORED,
    POINTER_SIZE,
    ROOT_AREA_BLOCKS,
    SHARED,
    SNAPSHOT_DEAD_OFFSET,
    SNAPSHOT_HEAD,
    SNAPSHOT_NAME_OFFSET,
    SNAPSHOT_RECORD_SIZE,
    SNAPSHOT_TABLE_OFFSET,
    SUPERBLOCK,
    SUPERBLOCK_BLOCK,
    SUPERBLOCK_CHECK_OFFSET,
    SUPERBLOCK_DIGEST_OFFSET,
    TYPE_DIRECTORY,
    TYPE_FILE,
    TYPE_NONE,
    TYPE_SYMLINK,
    VERSION,
    VOLUME_USER,
    Header,
    algorithm_of,
    check,
    check_bytes,
    check_except,
    chunk_flags,
    decrypt_checkpoint,
    encrypt_checkpoint,
    key_area_copy,
    levels_for,
    mirror_distance,
    pack_pointer,
    partner_of,
    read_key_area_copy,
    record_length,
    root_block,
    seal,
    seal_check,
    stored_of,
    unpack_header,
    unpack_pointer,
)
from gpt import PARTITION_TYPE_DESKTOPFS, master_boot_record
from mkdisk import SECTOR, sector

# The size of a volume that is neither sealed nor a device, unless --size gives one.
DEFAULT_SIZE = 64 * 1024 * 1024

# What --grow enlarges a volume by a whole number of.
GROWTH = 64 * 1024 * 1024

# The smallest volume: the root area at both ends, and room for the root directory, free map, object map and object
# table with a block to spare.
MINIMUM_BLOCKS = 2 * ROOT_AREA_BLOCKS + 5

# The volume's starting offset when writing a whole disk, where partitioning tools have placed the first partition since
# about 2009: aligned to any likely erase block, with room before it for a boot loader. tools/mkfatimage.py explains
# further.
DEFAULT_PARTITION_OFFSET = 1024 * 1024

# 2000-01-01 UTC, for the reason tools/mkfatimage.py gives: a fixed instant, so copying in a rebuilt binary does not
# change the surrounding bytes.
FIXED_TIMESTAMP = 946684800

# How much of a file compress_files hands a process at a time, a whole number of chunks, and how much there has to be to
# compress before it starts any.
BATCH_SIZE = 16 * CHUNK_SIZE
LEAST_SHARED = 4 * 1024 * 1024

# The generation of the one checkpoint a volume is written with, which is every block's birth.
GENERATION = 1

# A pointer: block, check, birth and flags.
Pointer = tuple[int, int, int, int]


# The modes the writer gives what it places: a program, any other file, a directory, and a symbolic link, whose mode
# nothing changes. Fixed rather than taken from the files given, so an image does not depend on the umask it was built
# under. See services/files.md#permissions.
PROGRAM_MODE = 0o755
FILE_MODE = 0o644
DIRECTORY_MODE = 0o755
LINK_MODE = 0o777


class Sparse:
    """A file's bytes where it has holes: its length, and each block it holds by the block's index in it. What no block
    holds reads as zeros and is written as a hole, so a file a terabyte long that holds a few blocks costs those."""

    def __init__(self, size: int, blocks: dict[int, bytes]) -> None:
        self.size = size
        self.blocks = blocks

    def __len__(self) -> int:
        return self.size


class Entry:
    """One node in the tree being built. A directory holds children; anything else holds bytes, or a file Sparse."""

    def __init__(self, kind: int, mode: int | None = None) -> None:
        self.kind = kind
        if mode is None:
            mode = {TYPE_DIRECTORY: DIRECTORY_MODE, TYPE_SYMLINK: LINK_MODE}.get(kind, FILE_MODE)
        self.mode = mode
        self.data: bytes | Sparse = b""
        self.children: dict[str, Entry] = {}
        self.object = 0
        # When it was last changed and made, in nanoseconds, or None for the image's own date.
        self.modified: int | None = None
        self.created: int | None = None
        # The object number of the directory naming it.
        self.parent = OBJECT_ROOT
        # Each chunk of `data` as compress_chunks stores it, once compress_files has: every layout pass stores the same
        # chunks.
        self.chunks: list[bytes | None] | None = None


def path_error(path: str) -> str | None:
    if not path.isascii():
        return "path must be ASCII"
    if not path.startswith("/"):
        return "path must be absolute"
    if path == "/" or path.endswith("/"):
        return "path must name a file"
    components = path.split("/")[1:]
    if any(not component for component in components):
        return "path has an empty component"
    if any(component in (".", "..") for component in components):
        return 'path cannot contain "." or ".."'
    if any(len(component.encode()) > 255 for component in components):
        return "a name may not exceed 255 bytes"
    return None


def _read_folding() -> dict[int, int]:
    """Unicode simple case folding, from the runs the runtime folds with, so this tool and
    desktop::filesystem::sameName in user-include/filesystem/name.h agree on which names match."""
    header = Path(__file__).resolve().parent.parent / "user-include" / "text" / "casefold.h"
    folding = {point: point + 32 for point in range(ord("A"), ord("Z") + 1)}
    for first, delta, count, stride in re.findall(
        r"\{0x([0-9a-f]+), (-?[0-9]+), ([0-9]+), ([0-9]+)\}", header.read_text(encoding="utf-8")
    ):
        for step in range(int(count)):
            point = int(first, 16) + step * int(stride)
            folding[point] = point + int(delta)
    return folding


_FOLD = _read_folding()


def fold(name: str) -> str:
    """A name as the runtime compares it: each character case folded, one to one."""
    return name.translate(_FOLD)


def matching(children: dict[str, Entry], name: str) -> str | None:
    """The child named `name`, in any case, or None.

    Names match as the runtime matches them, so a directory cannot hold two differing only in case. Nothing on a sealed
    volume goes through the runtime's create path that enforces this, so this tool enforces it.
    """
    folded = fold(name)
    for existing in children:
        if fold(existing) == folded:
            return existing

    return None


def place(root: Entry, path: str, entry: Entry, replace: bool = False) -> str | None:
    """Puts `entry` at `path`, creating the directories above it. With `replace`, a file or symbolic link already at
    `path` gives way to it; a directory does not."""
    components = path.split("/")[1:]
    at = root
    walked = ""

    for component in components[:-1]:
        existing = matching(at.children, component)
        if existing is None:
            below = Entry(TYPE_DIRECTORY)
            at.children[component] = below
        else:
            below = at.children[existing]
            if below.kind != TYPE_DIRECTORY:
                return f"{walked}/{existing} is a file and a directory"
            if existing != component:
                return f"{walked}/{component} and {walked}/{existing} differ only in case"
        walked += "/" + component
        at = below

    name = components[-1]
    existing = matching(at.children, name)
    if existing == name and replace and at.children[name].kind != TYPE_DIRECTORY and entry.kind != TYPE_DIRECTORY:
        at.children[name] = entry
        return None
    if existing == name:
        return f"duplicate path: {path}"
    if existing is not None:
        return f"{path} and {walked}/{existing} differ only in case"

    at.children[name] = entry
    return None


def remove(root: Entry, path: str) -> None:
    """Takes whatever is at `path` out of the tree, matching names as the volume does. Nothing there is not an
    error."""
    at = root
    components = path.split("/")[1:]
    for component in components[:-1]:
        existing = matching(at.children, component)
        if existing is None or at.children[existing].kind != TYPE_DIRECTORY:
            return
        at = at.children[existing]
    if (existing := matching(at.children, components[-1])) is not None:
        del at.children[existing]


class SparseImage:
    """A volume's blocks, keeping only those written.

    A volume made for a disk partition is mostly free space that nothing reads, so it costs what it holds rather than
    what it spans. Reading a range gives unwritten blocks as zeros, which is what the seal and --seal-output read.
    """

    def __init__(self, blocks: int) -> None:
        self.blocks = blocks
        self.written: dict[int, bytes] = {}

    def __len__(self) -> int:
        return self.blocks * BLOCK_SIZE

    def put(self, block: int, data: bytes) -> None:
        assert len(data) == BLOCK_SIZE and block < self.blocks
        self.written[block] = bytes(data)

    def __bytes__(self) -> bytes:
        """The whole volume, for a caller that reads it as a small image, such as --check's reader."""
        return self[:]

    def __getitem__(self, key: slice) -> bytes:
        start, stop, _ = key.indices(len(self))
        first = start // BLOCK_SIZE
        last = (stop + BLOCK_SIZE - 1) // BLOCK_SIZE
        zero = bytes(BLOCK_SIZE)
        joined = b"".join(self.written.get(block, zero) for block in range(first, last))
        return joined[start - first * BLOCK_SIZE : stop - first * BLOCK_SIZE]

    def write_to(self, handle, base: int) -> None:
        """Writes every written block, and both root areas whether written or not, at `base`.

        The checkpoint slots and key area are written as zeros when empty because a device may hold an earlier volume,
        and a stale checkpoint with a higher generation would be the one a mount chose. Every other stale block is
        unreachable: the free map says it is free, and nothing is read that no pointer names.
        """
        zero = bytes(BLOCK_SIZE)
        roots = set(range(ROOT_AREA_BLOCKS)) | set(range(self.blocks - ROOT_AREA_BLOCKS, self.blocks))
        for block in sorted(set(self.written) | roots):
            handle.seek(base + block * BLOCK_SIZE)
            handle.write(self.written.get(block, zero))


class ImageFile:
    """The volume in an image file, read a range at a time as a Volume asks for it. An image is mostly holes, so this
    costs what the volume holds rather than the image's length."""

    def __init__(self, path: str, offset: int | None = None) -> None:
        """The volume at `offset`, or without one at the file's start, or where a disk this tool wrote has its volume.
        An explicit offset is better than guessing when the disk holds several volumes."""
        self.file = open(path, "rb", buffering=0)  # noqa: SIM115, read for as long as the volume is
        status = os.fstat(self.file.fileno())
        self.size = status.st_size if stat.S_ISREG(status.st_mode) else device_size(path)
        self.base = 0
        if offset is not None:
            self.base = offset
        elif self[:BLOCK_SIZE][: len(MAGIC)] != MAGIC and self.size > DEFAULT_PARTITION_OFFSET:
            self.base = DEFAULT_PARTITION_OFFSET
        self.size = max(self.size - self.base, 0)

    def __len__(self) -> int:
        return self.size

    def __getitem__(self, key: slice) -> bytes:
        start, stop, _ = key.indices(self.size)
        return os.pread(self.file.fileno(), max(stop - start, 0), self.base + start)


class TooSmall(SystemExit):
    """A layout that does not fit in the volume's blocks."""


class Builder:
    """Lays a tree out in blocks.

    Run twice. The free map is on the volume it describes, so its contents depend on where everything was placed,
    including the map itself. No sizes depend on the map's contents, so a second pass over the same tree with the first
    pass's map allocates every block at the same number and writes the correct bytes. The fixed point is reached in one
    step, which main() asserts. The first pass, which has no map, only places blocks: it neither checks nor keeps their
    contents, so what it returns is not a volume.

    An unbounded builder allocates past `blocks` rather than refusing, so fitted_blocks can learn what a layout uses,
    and leaves out the root area at the end, whose place depends on the size being found. It has no map either.

    With a mirror distance, metadata is mirrored: every block but a file's data and the nodes just above it is written
    to a block and its partner, both found free from the cursor on, as the running system's allocator finds them. See
    services/storage.md#mirrored-metadata.
    """

    def __init__(
        self,
        blocks: int,
        occupancy: bytearray | None,
        bounded: bool = True,
        sealed: bool = False,
        cipher=None,
        key: int = 0,
        mirror: int = 0,
    ) -> None:
        self.blocks = blocks
        self.check = seal_check if sealed else check
        self.mirror = mirror

        # The copies written, which lie past the cursor.
        self.partners: list[int] = []

        # An encrypted volume's cipher, a crypto.Xts, and the key generation its pointers record.
        self.cipher = cipher
        self.key = key if cipher else 0
        self.bounded = bounded
        self.image = SparseImage(blocks)
        self.used = bytearray(blocks)
        self.cursor = FIRST_FREE_BLOCK
        self.end = blocks - ROOT_AREA_BLOCKS

        for block in range(FIRST_FREE_BLOCK):
            self.used[block] = 1
        if bounded:
            for block in range(self.end, blocks):
                self.used[block] = 1

        # The map from the previous pass, or None on the first pass, which only places blocks.
        self.occupancy = occupancy

    def too_small(self) -> TooSmall:
        return TooSmall(
            f"mkdesktopfs: the image is too small: {self.blocks} blocks of {BLOCK_SIZE} cannot hold what was asked for"
        )

    def allocate(self, count: int) -> int:
        """The first run of `count` free blocks from the cursor on: the cursor itself, until copies lie ahead."""
        first = self.cursor
        while (blocked := self.used.rfind(1, first, min(first + count, len(self.used)))) >= 0:
            first = blocked + 1
        if first + count > self.end and self.bounded:
            raise self.too_small()
        if first + count > len(self.used):
            self.used.extend(bytes(first + count - len(self.used)))
        for block in range(first, first + count):
            self.used[block] = 1
        self.cursor = first + count
        return first

    def allocate_pair(self) -> int:
        """The first free block from the cursor on whose partner is free too, both taken; with the partner's flag in the
        bits above the block number. A block alone where no pair is left."""
        if self.mirror and self.bounded:
            for block in range(self.cursor, self.end):
                other = partner_of(block, self.mirror)
                if self.used[block] or other >= self.end or other < FIRST_FREE_BLOCK or self.used[other]:
                    continue
                self.used[block] = 1
                self.used[other] = 1
                self.partners.append(other)
                self.cursor = block + 1
                return block | (POINTER_MIRRORED << 48)
        return self.allocate(1)

    def write(self, place: int, data: bytes) -> Pointer:
        """Writes a block to a place `allocate` or `allocate_pair` gave, and to its partner if it has one: the same
        bytes as stored, encrypted under the block's own tweak."""
        assert len(data) <= BLOCK_SIZE
        block = place & ((1 << 48) - 1)
        flags = place >> 48
        if self.occupancy is None:
            return block, 0, GENERATION, flags
        padded = data + bytes(BLOCK_SIZE - len(data))
        stored = self.cipher.encrypt(block, padded) if self.cipher else padded
        self.image.put(block, stored)
        if flags & POINTER_MIRRORED:
            self.image.put(partner_of(block, self.mirror), stored)
        return block, self.check(padded), GENERATION, flags

    def put(self, data: bytes, mirrored: bool = True) -> Pointer:
        return self.write(self.allocate_pair() if mirrored else self.allocate(1), data)

    def store(self, data: bytes, mirrored: bool = True) -> tuple[int, Pointer]:
        """Writes an object's bytes and builds its pointer tree, mirroring every block, as metadata is, or none but the
        nodes above those naming its data, as a file's are. Returns the depth and the root."""
        count = (len(data) + BLOCK_SIZE - 1) // BLOCK_SIZE
        if mirrored:
            places = [self.allocate_pair() for _ in range(count)]
        else:
            first = self.allocate(count) if count else 0
            places = list(range(first, first + count))
        pointers = [
            self.write(place, data[index * BLOCK_SIZE : (index + 1) * BLOCK_SIZE]) for index, place in enumerate(places)
        ]
        return self.tree(pointers, mirrored)

    def store_sparse(self, data: Sparse) -> tuple[int, Pointer]:
        """Writes a file with holes: the blocks it holds, in one run, and the nodes above them, mirrored as store()
        mirrors a file's. A node that would name nothing is left a hole in the node above it."""
        count = (data.size + BLOCK_SIZE - 1) // BLOCK_SIZE
        indices = sorted(index for index in data.blocks if index < count)
        first = self.allocate(len(indices)) if indices else 0
        present = [(index, self.write(first + at, data.blocks[index])) for at, index in enumerate(indices)]

        levels = levels_for(count)
        for level in range(levels):
            above: list[tuple[int, Pointer]] = []
            at = 0
            while at < len(present):
                index = present[at][0] // FANOUT
                node = bytearray(BLOCK_SIZE)
                while at < len(present) and present[at][0] // FANOUT == index:
                    slot = present[at][0] % FANOUT
                    pointer = present[at][1]
                    node[slot * POINTER_SIZE : (slot + 1) * POINTER_SIZE] = pack_pointer(*pointer, key=self.key)
                    at += 1
                above.append((index, self.put(bytes(node), level > 0)))
            present = above
        return levels, (present[0][1] if present else (0, 0, 0, 0))

    def store_chunks(self, data: bytes, chunks: list[bytes | None]) -> tuple[int, Pointer]:
        """Writes a file a chunk at a time: compressed where `chunks` has its stored bytes, in as many blocks as they
        need, named by the chunk's first pointers, the rest holes; otherwise as it is."""
        pointers: list[Pointer] = []
        for index, stored in enumerate(chunks):
            raw = data[index * CHUNK_SIZE : (index + 1) * CHUNK_SIZE]
            logical = (len(raw) + BLOCK_SIZE - 1) // BLOCK_SIZE
            if stored is None:
                first = self.allocate(logical)
                pointers += [
                    self.write(first + at, raw[at * BLOCK_SIZE : (at + 1) * BLOCK_SIZE]) for at in range(logical)
                ]
                continue

            count = len(stored) // BLOCK_SIZE
            first = self.allocate(count)
            written = [self.write(first + at, stored[at * BLOCK_SIZE : (at + 1) * BLOCK_SIZE]) for at in range(count)]
            block, digest, birth, _ = written[0]
            written[0] = (block, digest, birth, chunk_flags(ALGORITHM_LZ4, count))
            pointers += written + [(0, 0, 0, 0)] * (logical - count)
        return self.tree(pointers, False)

    def tree(self, pointers: list[Pointer], lowest: bool) -> tuple[int, Pointer]:
        """Builds the pointer tree above an object's data pointers, mirroring the nodes just above the data if `lowest`
        and every node above those. Returns the depth and the root."""
        count = len(pointers)
        if count == 0:
            return 0, (0, 0, 0, 0)

        levels = 0
        while len(pointers) > 1:
            above = []
            for start in range(0, len(pointers), FANOUT):
                group = pointers[start : start + FANOUT]
                node = bytearray(BLOCK_SIZE)
                for slot, pointer in enumerate(group):
                    node[slot * POINTER_SIZE : (slot + 1) * POINTER_SIZE] = pack_pointer(
                        *pointer, key=self.key if pointer[0] else 0
                    )
                above.append(self.put(bytes(node), lowest or levels > 0))
            pointers = above
            levels += 1

        assert levels == levels_for(count), "the tree the walk expects is not the tree that was built"
        return levels, pointers[0]

    def free_map(self) -> bytes:
        """One bit per block, set when the block is in use."""
        if self.occupancy is not None:
            return bytes(self.occupancy)

        return bytes((self.blocks + 7) // 8)

    def occupancy_now(self) -> bytearray:
        # Allocation is sequential from the cursor, so nothing past it is used but the copies and the root area at the
        # end. A volume the size of a disk partition has millions of blocks between.
        data = bytearray((max(self.blocks, self.cursor) + 7) // 8)
        ending = range(self.end, self.blocks) if self.bounded else range(0)
        for block in list(range(max(self.cursor, FIRST_FREE_BLOCK))) + self.partners + list(ending):
            if self.used[block]:
                data[block // 8] |= 1 << (block % 8)
        return data


def blocks_of(size: int) -> int:
    """How many blocks `size` bytes cover."""
    return (size + BLOCK_SIZE - 1) // BLOCK_SIZE


def compress_chunks(data: bytes) -> list[bytes | None]:
    """Each chunk of a file as a compressed chunk stores it: the LZ4 block's length, then the block, padded to whole
    blocks. None for a chunk that would not save a block, which is stored as it is and costs no decompression to read.
    """
    chunks: list[bytes | None] = []
    for at in range(0, len(data), CHUNK_SIZE):
        raw = data[at : at + CHUNK_SIZE]
        packed = lz4.compress(raw)
        stored = CHUNK_LENGTH.pack(len(packed)) + packed
        stored += bytes(-len(stored) % BLOCK_SIZE)
        logical = (len(raw) + BLOCK_SIZE - 1) // BLOCK_SIZE
        chunks.append(stored if len(stored) // BLOCK_SIZE < logical else None)
    return chunks


def compress_files(entries: list[Entry]) -> None:
    """Fills in the chunks of every file in `entries` that lacks them, on every processor where there is enough to do.

    A chunk's compressed bytes depend on nothing but the chunk, so the image is the same however the work is shared.
    """
    files = [entry for entry in entries if entry.kind == TYPE_FILE and entry.data and entry.chunks is None]
    files = [entry for entry in files if not isinstance(entry.data, Sparse)]
    workers = parallelism.processors()
    if workers == 1 or sum(len(entry.data) for entry in files) < LEAST_SHARED:
        for entry in files:
            entry.chunks = compress_chunks(entry.data)
        return

    # Collected in the order they were handed out, which is the order of each file's chunks. Only so many wait at once,
    # since each holds a copy of its part of the file.
    waiting: collections.deque[tuple[Entry, concurrent.futures.Future]] = collections.deque()

    def collect() -> None:
        entry, batch = waiting.popleft()
        entry.chunks += batch.result()

    with concurrent.futures.ProcessPoolExecutor(workers) as pool:
        for entry in files:
            entry.chunks = []
            for at in range(0, len(entry.data), BATCH_SIZE):
                if len(waiting) == 4 * workers:
                    collect()
                waiting.append((entry, pool.submit(compress_chunks, entry.data[at : at + BATCH_SIZE])))
        while waiting:
            collect()


def directory_bytes(entry: Entry, order: list[str]) -> bytes:
    """A directory's records, packed into blocks with none straddling one."""
    blocks: list[bytearray] = []
    current = bytearray()

    for name in order:
        below = entry.children[name]
        encoded = name.encode()
        length = record_length(encoded)

        if len(current) + length > BLOCK_SIZE:
            blocks.append(current)
            current = bytearray()

        record = bytearray(length)
        DIRECTORY_RECORD.pack_into(
            record,
            0,
            below.object,
            length,
            len(encoded),
            below.kind,
            0,
        )
        record[DIRECTORY_RECORD_SIZE : DIRECTORY_RECORD_SIZE + len(encoded)] = encoded
        current += record

    if current or not blocks:
        blocks.append(current)

    return b"".join(bytes(block) + bytes(BLOCK_SIZE - len(block)) for block in blocks)


def number_objects(root: Entry) -> list[Entry]:
    """Object numbers, breadth first from the root, so a listing reads roughly in order."""
    root.object = OBJECT_ROOT
    objects = [root]
    next_object = FIRST_OBJECT

    queue = [root]
    while queue:
        at = queue.pop(0)
        for name in sorted(at.children):
            below = at.children[name]
            below.object = next_object
            below.parent = at.object
            next_object += 1
            objects.append(below)
            if below.kind == TYPE_DIRECTORY:
                queue.append(below)

    return objects


def build(
    blocks: int,
    root: Entry,
    label: str,
    identity: uuidlib.UUID,
    when: int,
    occupancy: bytearray | None,
    sealed: bool = False,
    compress: bool = False,
    bounded: bool = True,
    cipher=None,
    key: int = 1,
    keys: bytes = b"",
    flags: int = 0,
) -> tuple[SparseImage, bytearray]:
    """With a cipher, every block but the superblock, the key area and the checkpoint's first 32 bytes is encrypted
    under it, as key generation `key`, and the key area holds `keys`. See services/storage.md#encryption. `flags` are
    the superblock's, such as VOLUME_USER."""
    mirror = 0 if sealed or not bounded else mirror_distance(blocks)
    builder = Builder(blocks, occupancy, bounded, sealed, cipher, key, mirror)
    objects = number_objects(root)
    if compress:
        compress_files(objects)
    moment = when * NANOSECONDS

    headers: dict[int, bytes] = {}

    def entry_header(
        entry: Entry, levels: int, root: Pointer, size: int, occupied: int, compressed: bool = False
    ) -> bytes:
        return Header(
            kind=entry.kind,
            levels=levels,
            flags=FLAG_COMPRESSED if compressed else 0,
            mode=entry.mode,
            size=size,
            modified=moment if entry.modified is None else entry.modified,
            created=moment if entry.created is None else entry.created,
            born=GENERATION,
            parent=entry.parent,
            contents=GENERATION,
            changed=GENERATION,
            root=root,
            key=builder.key if root[0] else 0,
            occupied=occupied,
        ).pack()

    def structure(levels: int, root: Pointer, size: int) -> bytes:
        return Header(kind=TYPE_FILE, levels=levels, size=size, root=root, key=builder.key if root[0] else 0).pack()

    # Files and symlinks first, so their bytes are contiguous and in input order; then directories, whose records need
    # every object number settled.
    for entry in objects:
        if entry.kind != TYPE_DIRECTORY:
            if isinstance(entry.data, Sparse):
                levels, pointer = builder.store_sparse(entry.data)
                held = sum(1 for index in entry.data.blocks if index < blocks_of(entry.data.size))
                headers[entry.object] = entry_header(entry, levels, pointer, len(entry.data), held)
                continue

            if compress and entry.chunks and any(chunk is not None for chunk in entry.chunks):
                levels, pointer = builder.store_chunks(entry.data, entry.chunks)
                held = sum(
                    len(stored) // BLOCK_SIZE
                    if stored is not None
                    else blocks_of(len(entry.data[index * CHUNK_SIZE : (index + 1) * CHUNK_SIZE]))
                    for index, stored in enumerate(entry.chunks)
                )
                headers[entry.object] = entry_header(entry, levels, pointer, len(entry.data), held, True)
            else:
                # A link's target is metadata, and mirrored; a file's data is not.
                levels, pointer = builder.store(entry.data, entry.kind == TYPE_SYMLINK)
                headers[entry.object] = entry_header(
                    entry, levels, pointer, len(entry.data), blocks_of(len(entry.data))
                )

    for entry in objects:
        if entry.kind == TYPE_DIRECTORY:
            data = directory_bytes(entry, sorted(entry.children))
            levels, pointer = builder.store(data)
            headers[entry.object] = entry_header(entry, levels, pointer, len(data), blocks_of(len(data)))

    # The free map, whose contents come from the previous pass and whose size never depends on them.
    map_data = builder.free_map()
    map_levels, map_pointer = builder.store(map_data)
    map_header = structure(map_levels, map_pointer, len(map_data))

    # The object map: a bit for each number in use, and for 0 and 1, which never are.
    highest = max(headers)
    numbers = bytearray((highest + 1 + 7) // 8)
    for number in [0, 1, *headers]:
        numbers[number // 8] |= 1 << (number % 8)
    objects_levels, objects_pointer = builder.store(bytes(numbers))
    objects_header = structure(objects_levels, objects_pointer, len(numbers))

    table = bytearray((highest + 1) * OBJECT_HEADER_SIZE)
    for number, encoded in headers.items():
        table[number * OBJECT_HEADER_SIZE : (number + 1) * OBJECT_HEADER_SIZE] = encoded

    table_levels, table_pointer = builder.store(bytes(table))
    table_header = structure(table_levels, table_pointer, len(table))

    def place_superblock(digest: bytes) -> None:
        superblock = bytearray(BLOCK_SIZE)
        SUPERBLOCK.pack_into(
            superblock,
            0,
            MAGIC,
            VERSION,
            BLOCK_SIZE,
            blocks,
            identity.bytes,
            label.encode()[:LABEL_SIZE].ljust(LABEL_SIZE, b"\0"),
            CHECKS_SHA256 if sealed else CHECKS_XXH3,
            flags,
            0,
            mirror,
            bytes(8),
            bytes(16),
            digest,
        )
        superblock[SUPERBLOCK_CHECK_OFFSET : SUPERBLOCK_CHECK_OFFSET + 16] = check_bytes(check(bytes(superblock)))
        for end in (False, True):
            builder.image.put(root_block(blocks, SUPERBLOCK_BLOCK, end), bytes(superblock))
        return bytes(superblock)

    if bounded:
        superblock = place_superblock(bytes(DIGEST_SIZE))

    # The volume has no snapshots, so the snapshot table's, the lists' and the shared blocks' headers stay zero.
    checkpoint = bytearray(BLOCK_SIZE)
    features = FEATURE_MIRRORED if mirror else 0
    CHECKPOINT.pack_into(
        checkpoint,
        0,
        GENERATION,
        builder.key,
        bytes(6),
        bytes(16),
        moment,
        features,
        highest + 1,
        sum(builder.used),
        0,
        0,
        0,
        0,
        0,
        bytes(4),
        0,
        0,
        0,
        0,
    )
    for offset, encoded in (
        (CHECKPOINT_TABLE_OFFSET, table_header),
        (CHECKPOINT_OBJECTS_OFFSET, objects_header),
        (CHECKPOINT_MAP_OFFSET, map_header),
    ):
        checkpoint[offset : offset + OBJECT_HEADER_SIZE] = encoded
    checkpoint[CHECKPOINT_CHECK_OFFSET : CHECKPOINT_CHECK_OFFSET + 16] = check_bytes(check(bytes(checkpoint)))

    # Generation one goes in slot one (`generation mod CHECKPOINT_COUNT`), at both ends. The other slots stay zero,
    # meaning never written.
    # Each copy under its own block's tweak.
    if bounded:
        for end in (False, True):
            slot = root_block(blocks, CHECKPOINT_FIRST + (GENERATION % CHECKPOINT_COUNT), end)
            stored = encrypt_checkpoint(bytes(checkpoint), slot, cipher) if cipher else bytes(checkpoint)
            builder.image.put(slot, stored)

        # The key area, in the clear, at both ends, the end's reversed as the rest of its root area is.
        if cipher:
            area = key_area_copy(1, keys)
            for end in (False, True):
                for at in range(KEY_AREA_BLOCKS):
                    builder.image.put(
                        root_block(blocks, KEY_AREA_FIRST + at, end), area[at * BLOCK_SIZE : (at + 1) * BLOCK_SIZE]
                    )

    # The seal, last: over the superblock and the checkpoint, below which every block is checked against a SHA-256 in
    # the pointer naming it. Written into both superblocks, whose checks are then recomputed; the seal treats both
    # fields as zero, so neither must be final before it is computed.
    if sealed and bounded:
        place_superblock(seal(superblock, bytes(checkpoint)))

    return builder.image, builder.occupancy_now()


def fitted_blocks(root: Entry, compress: bool) -> int:
    """The fewest blocks a sealed volume holding the tree can have. A volume that is not sealed may need more: the
    copies of its metadata lie a mirror distance from it, between the runs its files' data is laid out in.

    The free map lies inside the volume and is sized by it, so the answer is the least `blocks` that a layout for that
    many blocks fits in. What a layout uses only grows with `blocks`, so climbing from the smallest volume, each step
    to what the last layout used, stops at that least count.
    """
    blocks = MINIMUM_BLOCKS
    while True:
        _, occupancy = build(blocks, root, "", uuidlib.UUID(int=0), 0, None, compress=compress, bounded=False)
        used = sum(bin(byte).count("1") for byte in occupancy) + ROOT_AREA_BLOCKS
        if used <= blocks:
            return blocks
        blocks = used


class Volume:
    """Reads an image back as the running system does.

    Deliberately independent of the builder: it starts from the superblock and follows only what it finds, so it cannot
    agree with the writer merely by sharing its assumptions.
    """

    def __init__(
        self,
        image: bytes | ImageFile,
        password: str | None = None,
        recovery: str | None = None,
        keys: dict[int, bytes] | None = None,
        before: int | None = None,
    ) -> None:
        """An encrypted volume is unlocked with its password or recovery key, through its key area, or with `keys`, its
        volume keys by generation. With `before`, the newest checkpoint older than that generation is used, as a repair
        falls back to one."""
        self.image = image
        self.before = before
        self.faults: list[str] = []
        self.seen_faults: set[str] = set()

        # A checkpoint slot failing its check is not damage: it is what an interrupted write leaves, and falling back to
        # the previous generation is what a mount should do. So it is reported but not counted as an error.
        self.notes: list[str] = []

        if len(image) < BLOCK_SIZE * MINIMUM_BLOCKS:
            raise SystemExit("mkdesktopfs: the image is too small to hold a volume")

        # The superblock at the start, or its copy at the image's last block, which is the volume's last when the volume
        # fills the image, as every writable one does.
        superblock = None
        for at in (SUPERBLOCK_BLOCK, len(image) // BLOCK_SIZE - 1):
            data = image[at * BLOCK_SIZE : (at + 1) * BLOCK_SIZE]
            fields = SUPERBLOCK.unpack_from(data, 0)
            if fields[0] != MAGIC:
                continue
            if fields[1] != VERSION:
                raise SystemExit(f"mkdesktopfs: version {fields[1]} is not one this understands")
            if fields[2] != BLOCK_SIZE:
                raise SystemExit(f"mkdesktopfs: a block of {fields[2]} bytes is not one this understands")
            if check_except(data, SUPERBLOCK_CHECK_OFFSET) != int.from_bytes(fields[11], "little"):
                self.complain(f"the superblock at block {at} does not match its check")
                continue
            superblock = fields
            break

        if superblock is None:
            raise SystemExit("mkdesktopfs: not a desktopfs volume")

        (_, _, _, self.blocks, identity, label, checks, self.flags, _, self.mirror, _, _, digest) = superblock
        self.sealed = digest if any(digest) else b""
        if self.flags & ~KNOWN_VOLUME_FLAGS:
            raise SystemExit(f"mkdesktopfs: flags {self.flags:#x} are not ones this understands")

        # A mirrored block's copy is at its partner, a power of two away inside the volume; a sealed volume has none.
        if self.mirror and (self.sealed or self.mirror & (self.mirror - 1) or self.mirror >= self.blocks):
            raise SystemExit(f"mkdesktopfs: a mirror distance of {self.mirror} blocks is not one a volume has")

        # Blocks whose copies were read in their place, since they did not match their pointers, and blocks no copy of
        # which matched, which read as zeros.
        self.copied: set[int] = set()
        self.bad: set[int] = set()

        # A sealed volume's tree is a hash tree, and only a sealed volume's.
        if checks not in (CHECKS_XXH3, CHECKS_SHA256) or (checks == CHECKS_SHA256) != bool(self.sealed):
            raise SystemExit(f"mkdesktopfs: checks of kind {checks} are not ones this understands for this volume")
        self.checked = seal_check if checks == CHECKS_SHA256 else check
        self.superblock = SUPERBLOCK.pack(*superblock) + bytes(BLOCK_SIZE - SUPERBLOCK.size)
        self.uuid = uuidlib.UUID(bytes=identity)
        self.label = label.rstrip(b"\0").decode(errors="replace")

        # The other copy must be there and agree.
        for end in (False, True):
            at = root_block(self.blocks, SUPERBLOCK_BLOCK, end)
            if self.block(at)[: SUPERBLOCK.size] != SUPERBLOCK.pack(*superblock):
                self.complain(f"the superblock at block {at} differs from the one in use")

        # Each block's key generation, as the pointers naming it record it, and the ciphers of those this was given.
        self.key_of: dict[int, int] = {}
        self.ciphers: dict[int, object] = {}
        self.volume_keys: list[tuple[int, bytes]] = []
        self.key_area = self.read_key_area()
        self.unlock = (password, recovery, keys)

        checkpoint = self.newest()
        (self.generation, self.next_object, self.blocks_used, self.log, self.features) = checkpoint[:5]
        (self.table, self.objects, self.map, self.snapshot_table, self.dead, self.shared, self.kept) = checkpoint[5:]
        self.table_data = self.read(self.table)

    def complain(self, what: str) -> None:
        if what not in self.seen_faults:
            self.seen_faults.add(what)
            self.faults.append(what)

    def block(self, number: int) -> bytes:
        """A block as the device holds it."""
        if number >= self.blocks or (number + 1) * BLOCK_SIZE > len(self.image):
            raise SystemExit(f"mkdesktopfs: block {number} is outside the volume")
        return self.image[number * BLOCK_SIZE : (number + 1) * BLOCK_SIZE]

    def plain(self, number: int, key: int | None = None) -> bytes:
        """A block decrypted under `key`, or the key generation the pointer naming it records. A mirrored block that did
        not match its pointer is read from its copy, and one no copy of which did reads as zeros."""
        if number in self.bad:
            return bytes(BLOCK_SIZE)
        key = self.key_of.get(number, 0) if key is None else key
        stored = self.block(partner_of(number, self.mirror) if number in self.copied else number)
        if not key:
            return stored
        if key not in self.ciphers:
            raise SystemExit(f"mkdesktopfs: block {number} is under key generation {key}, which this was not given")
        return self.ciphers[key].decrypt(number, bytes(stored))

    def verify(self, block: int, digest: int, flags: int, what: str, seen: set[int] | None) -> bytes:
        """A block's contents, checked against its pointer, and for a mirrored block its copy's too, each copy that does
        not match a fault. One that does not when its copy does is read from the copy from then on."""
        if seen is not None:
            seen.add(block)
        data = self.plain(block)
        if self.checked(data) != digest:
            self.complain(f"{what} {block} does not match its pointer")
            good = False
        else:
            good = True
        if not flags & POINTER_MIRRORED:
            if not good:
                self.bad.add(block)
            return data

        other = partner_of(block, self.mirror)
        if not self.mirror or not FIRST_FREE_BLOCK <= other < self.blocks - ROOT_AREA_BLOCKS:
            self.complain(f"{what} {block} is mirrored and has no partner block")
            return data
        if seen is not None:
            seen.add(other)
        self.copied.add(block)
        copy = self.plain(block)
        if self.checked(copy) != digest:
            self.complain(f"the copy of {what} {block} at block {other} does not match its pointer")
            self.copied.discard(block)
            if not good:
                self.bad.add(block)
            return data
        if good:
            self.copied.discard(block)
        return copy

    def read_key_area(self) -> bytes | None:
        """The payload of the newest copy of the key area that checks, or None if neither does."""
        best = None
        for end in (False, True):
            area = b"".join(
                self.block(root_block(self.blocks, KEY_AREA_FIRST + at, end)) for at in range(KEY_AREA_BLOCKS)
            )
            if (found := read_key_area_copy(area)) and (best is None or found[0] > best[0]):
                best = found
        return best[1] if best else None

    def open_keys(self) -> None:
        """Takes the volume keys from what __init__ was given."""
        import crypto
        import keyslots

        password, recovery, keys = self.unlock
        if keys is None:
            if self.key_area is None:
                raise SystemExit("mkdesktopfs: the volume is encrypted and neither copy of its key area is readable")
            if password is None and recovery is None:
                raise SystemExit("mkdesktopfs: the volume is encrypted; give --password-file or --recovery-file")
            try:
                if password is not None:
                    found = keyslots.open_with_password(self.key_area, password)
                else:
                    found = keyslots.open_with_recovery(self.key_area, recovery or "")
            except keyslots.Refused as refused:
                raise SystemExit(f"mkdesktopfs: {refused}") from None
            except ValueError as error:
                raise SystemExit(f"mkdesktopfs: {error}") from None
            keys = dict(found)
        self.volume_keys = sorted(keys.items())
        self.ciphers = {generation: crypto.Xts(key) for generation, key in keys.items()}

    def newest(self) -> tuple:
        """The highest generation whose check matches, in either root area, which is what a mount uses: its generation,
        next object, blocks used, intent log and features, and the headers of the object table, object map, free map,
        snapshot table, dead list, shared blocks and kept list."""
        chosen = None
        for end in (False, True):
            for slot in range(CHECKPOINT_COUNT):
                at = root_block(self.blocks, CHECKPOINT_FIRST + slot, end)
                data = self.block(at)
                (generation, _, _, recorded, *_) = CHECKPOINT.unpack_from(data, 0)
                if generation == 0:
                    continue

                if check_except(data, CHECKPOINT_CHECK_OFFSET) != int.from_bytes(recorded, "little"):
                    self.notes.append(
                        f"the checkpoint at block {at} claims generation {generation} and does not match its check; "
                        f"the volume falls back past it"
                    )
                    continue

                if self.before is not None and generation >= self.before:
                    continue
                if chosen is None or generation > chosen[0]:
                    chosen = (generation, at, bytes(data))

        if chosen is None:
            raise SystemExit("mkdesktopfs: no checkpoint on this volume is readable")

        # Its clear part says which key the rest is under, which the volume must be unlocked to read.
        _, at, data = chosen
        self.checkpoint_block = data
        (generation, self.checkpoint_key, *_) = CHECKPOINT.unpack_from(data, 0)
        if self.checkpoint_key:
            if self.sealed:
                raise SystemExit("mkdesktopfs: the volume is sealed and encrypted, which no writer makes")
            self.open_keys()
            if self.checkpoint_key not in self.ciphers:
                raise SystemExit(
                    f"mkdesktopfs: the checkpoint is under key generation {self.checkpoint_key}, "
                    "which the key area does not hold"
                )
            data = decrypt_checkpoint(data, at, self.ciphers[self.checkpoint_key])

        (
            _,
            _,
            _,
            _,
            _,
            features,
            next_object,
            used,
            log,
            self.checkpoint_flags,
            _,
            *converting,
        ) = CHECKPOINT.unpack_from(data, 0)
        convert_from, convert_to, _, convert_object, convert_index, self.held, self.revert = converting
        self.converting = None
        if features & FEATURE_CONVERTING:
            self.converting = (convert_from, convert_to, convert_object, convert_index)
        headers = (
            unpack_header(data, offset)
            for offset in (
                CHECKPOINT_TABLE_OFFSET,
                CHECKPOINT_OBJECTS_OFFSET,
                CHECKPOINT_MAP_OFFSET,
                CHECKPOINT_SNAPSHOTS_OFFSET,
                CHECKPOINT_DEAD_OFFSET,
                CHECKPOINT_SHARED_OFFSET,
                CHECKPOINT_KEPT_OFFSET,
            )
        )
        best = (generation, next_object, used, log, features, *headers)

        if best[4] & ~KNOWN_FEATURES:
            raise SystemExit(
                f"mkdesktopfs: the volume uses features this does not understand ({best[4] & ~KNOWN_FEATURES:x})"
            )
        if self.mirror and not best[4] & FEATURE_MIRRORED:
            self.complain("the superblock has a mirror distance and the checkpoint does not say it mirrors")

        return best

    def logged(self) -> int:
        """How many records the intent log holds: changes fsync made durable that no checkpoint holds yet, which only a
        mount, replaying them, applies. Its blocks are followed as a mount follows them, until one that does not
        carry this checkpoint's generation and its place in the log, or fails its check."""
        records = 0
        block = self.log
        sequence = 0
        while 0 < block < self.blocks:
            data = self.plain(block, self.checkpoint_key)
            magic, generation, place, following, recorded, count, _ = LOG_HEADER.unpack_from(data, 0)
            if (magic != LOG_MAGIC) or (generation != self.generation) or (place != sequence):
                break
            if check_except(data, LOG_CHECK_OFFSET) != int.from_bytes(recorded, "little"):
                break
            records += count
            block = following
            sequence += 1
        return records

    def walk(self, header: Header, seen: set[int] | None = None, generation: int | None = None) -> list[int]:
        """Every data block of an object, in order, checking every pointer on the way down. Holes are left out, but for
        the compressed chunks pointers() checks."""
        if not header.compressed:
            found = self.present(header, seen, generation)
            if not any(pointer[3] & ~POINTER_MIRRORED for _, pointer in found):
                return [pointer[0] for _, pointer in found]
        return [pointer[0] for pointer in self.pointers(header, seen, generation)]

    def present(
        self, header: Header, seen: set[int] | None = None, generation: int | None = None
    ) -> list[tuple[int, Pointer]]:
        """Each data pointer of an object that names a block, block, check, birth and flags, with the block's index in
        the object, in order, checking every pointer on the way down. A node that names nothing is a hole as long as
        what it would name, and is not expanded, so a file with holes costs what it holds.

        No pointer may be born after the node above it, since a commit that changes a block rewrites every node above
        it, nor the root after `generation`, the checkpoint naming it, which defaults to the newest.
        """
        count = (header.size + BLOCK_SIZE - 1) // BLOCK_SIZE
        if count == 0:
            return []

        block, digest, birth, flags = header.root
        self.key_of[block] = header.key
        limit = self.generation if generation is None else generation
        if block and birth > limit:
            self.complain(f"block {block} was born in generation {birth}, after the checkpoint naming it ({limit})")

        span = FANOUT**header.levels
        found: list[tuple[int, Pointer]] = [(0, (block, digest, birth, flags))] if block else []
        for _ in range(header.levels):
            span //= FANOUT
            below: list[tuple[int, Pointer]] = []
            for first, (node_block, node_digest, node_birth, node_flags) in found:
                data = self.verify(node_block, node_digest, node_flags, "node block", seen)
                for slot in range(FANOUT):
                    child, child_digest, child_birth, child_flags, child_key = unpack_pointer(data, slot * POINTER_SIZE)
                    if not child:
                        continue
                    self.key_of[child] = child_key
                    if child_birth > node_birth:
                        self.complain(
                            f"block {child} was born in generation {child_birth}, after the node above it "
                            f"({node_birth})"
                        )
                    below.append((first + slot * span, (child, child_digest, child_birth, child_flags)))
            found = below

        found = [(index, pointer) for index, pointer in found if index < count]
        for _, (data_block, data_digest, _, data_flags) in found:
            self.verify(data_block, data_digest, data_flags, "data block", seen)
        return found

    def pointers(
        self, header: Header, seen: set[int] | None = None, generation: int | None = None
    ) -> list[tuple[int, int, int, int]]:
        """Every data pointer of an object, in order, a hole's as zeros, checked as present() checks them, and its
        compressed chunks checked as well. A list as long as the object has blocks, so only for one known to be small,
        or compressed, which only a sealed volume's files are."""
        count = (header.size + BLOCK_SIZE - 1) // BLOCK_SIZE
        if count == 0:
            return []

        pointers: list[tuple[int, int, int, int]] = [(0, 0, 0, 0)] * count
        for index, pointer in self.present(header, seen, generation):
            pointers[index] = pointer

        # A compressed chunk is named by its first pointers, the first saying how and in how many; the rest of the
        # chunk is holes. An object none of whose chunks is compressed says so.
        compressed = False
        for first in range(0, count, CHUNK_BLOCKS):
            chunk = pointers[first : first + CHUNK_BLOCKS]
            flags = chunk[0][3] & ~POINTER_MIRRORED
            if any(pointer[3] & ~POINTER_MIRRORED for pointer in chunk[1:]) or (
                flags and algorithm_of(flags) != ALGORITHM_LZ4
            ):
                self.complain(f"a chunk at block {first} of an object has flags this does not understand")
                continue
            if not flags:
                continue
            compressed = True
            stored = stored_of(flags)
            if not 0 < stored < len(chunk) or not all(pointer[0] for pointer in chunk[:stored]):
                self.complain(f"a compressed chunk at block {first} of an object claims {stored} blocks")
            elif any(pointer[0] for pointer in chunk[stored:]):
                self.complain(f"a compressed chunk at block {first} of an object names blocks past what it stores")
        if compressed != header.compressed:
            self.complain("an object's header and its chunks disagree about whether it is compressed")

        return pointers

    def read(self, header: Header, seen: set[int] | None = None, generation: int | None = None) -> bytes:
        """An object's bytes, with compressed chunks decompressed."""
        pointers = self.pointers(header, seen, generation)
        if not header.compressed:
            data = b"".join(self.plain(number) if number else bytes(BLOCK_SIZE) for number, _, _, _ in pointers)
            return data[: header.size]

        pieces = []
        for first in range(0, len(pointers), CHUNK_BLOCKS):
            chunk = pointers[first : first + CHUNK_BLOCKS]
            covers = min(CHUNK_SIZE, header.size - first * BLOCK_SIZE)
            stored = stored_of(chunk[0][3])
            if not stored:
                raw = b"".join(self.plain(number) if number else bytes(BLOCK_SIZE) for number, _, _, _ in chunk)
                pieces.append(raw[:covers])
                continue
            packed = b"".join(self.plain(number) for number, _, _, _ in chunk[:stored])
            (length,) = CHUNK_LENGTH.unpack_from(packed, 0)
            try:
                pieces.append(lz4.decompress(packed[CHUNK_LENGTH.size : CHUNK_LENGTH.size + length], covers))
            except Exception as error:
                raise SystemExit(f"mkdesktopfs: a compressed chunk failed to decompress: {error}") from None
        return b"".join(pieces)

    def contents(self, header: Header) -> bytes | Sparse:
        """A file's bytes to write again: as read() gives them, or Sparse where the file has holes and is not
        compressed, which keeps them holes."""
        if header.compressed:
            return self.read(header)
        count = (header.size + BLOCK_SIZE - 1) // BLOCK_SIZE
        found = self.present(header)
        if len(found) == count:
            return b"".join(self.plain(pointer[0]) for _, pointer in found)[: header.size]
        return Sparse(header.size, {index: self.plain(pointer[0]) for index, pointer in found})

    def header(self, number: int) -> Header:
        at = number * OBJECT_HEADER_SIZE
        if at + OBJECT_HEADER_SIZE > len(self.table_data):
            raise SystemExit(f"mkdesktopfs: object {number} is past the end of the object table")
        return unpack_header(self.table_data, at)

    def entries(self, number: int, seen: set[int] | None = None) -> list[tuple[str, int, int, int]]:
        """A directory's records: name, object, type, flags."""
        data = self.read(self.header(number), seen)
        found = []

        for start in range(0, len(data), BLOCK_SIZE):
            block = data[start : start + BLOCK_SIZE]
            at = 0
            while at + DIRECTORY_RECORD_SIZE <= len(block):
                obj, length, name_length, kind, flags = DIRECTORY_RECORD.unpack_from(block, at)
                if length == 0:
                    break
                if length < DIRECTORY_RECORD_SIZE + name_length or at + length > len(block):
                    self.complain(f"object {number} holds a record that runs past its block")
                    break
                if obj:
                    name = block[at + DIRECTORY_RECORD_SIZE : at + DIRECTORY_RECORD_SIZE + name_length]
                    found.append((name.decode(errors="replace"), obj, kind, flags))
                at += length

        return found

    def snapshots(self) -> list[tuple[str, int, Header, Header]]:
        """The volume's snapshots, oldest first: a name, a generation, the root it refers to, and its dead list."""
        return [(name, generation, table, dead) for name, generation, table, dead, _ in self.snapshot_records()]

    def snapshot_records(self) -> list[tuple[str, int, Header, Header, int]]:
        """The snapshots as snapshots() lists them, each with how many blocks its record says it alone holds."""
        data = self.read(self.snapshot_table)
        found = []

        for at in range(0, len(data) - SNAPSHOT_RECORD_SIZE + 1, SNAPSHOT_RECORD_SIZE):
            record = data[at : at + SNAPSHOT_RECORD_SIZE]
            generation, _, held, _, length, _, _, _ = SNAPSHOT_HEAD.unpack_from(record, 0)
            if not generation:
                continue

            name = record[SNAPSHOT_NAME_OFFSET : SNAPSHOT_NAME_OFFSET + length]
            table = unpack_header(record, SNAPSHOT_TABLE_OFFSET)
            dead = unpack_header(record, SNAPSHOT_DEAD_OFFSET)
            found.append((name.decode(errors="replace"), generation, table, dead, held))

        return sorted(found, key=lambda snapshot: snapshot[1])

    def dead_list(self, header: Header, seen: set[int]) -> list[tuple[int, int]]:
        """A dead list's entries, each a block and its birth."""
        data = self.read(header, seen)
        entries = [FREED.unpack_from(data, at) for at in range(0, len(data) - FREED.size + 1, FREED.size)]
        return [(block, birth) for block, birth in entries if block]

    def reachable(self, table: Header, seen: set[int], generation: int) -> None:
        """Everything one kept root reaches: its object table, every object in it, and their trees."""
        table_data = self.read(table, seen, generation)

        for number in range(len(table_data) // OBJECT_HEADER_SIZE):
            header = unpack_header(table_data, number * OBJECT_HEADER_SIZE)
            if header.kind == TYPE_NONE:
                continue

            self.walk(header, seen, generation)

    def check(self) -> list[str]:
        """Validate what the newest checkpoint and the snapshots reach, the dead lists, the object map and the
        allocation bitmap."""
        seen: set[int] = set(range(FIRST_FREE_BLOCK)) | set(range(self.blocks - ROOT_AREA_BLOCKS, self.blocks))
        self.walk(self.table, seen)

        # Every object reachable by name, so unreachable ones can be found below, and how many files name each data
        # block.
        named: set[int] = {OBJECT_ROOT}
        references: dict[int, int] = {}

        if self.header(OBJECT_ROOT).parent != OBJECT_ROOT:
            self.complain("the root does not name itself as its parent")

        def descend(number: int, path: str, depth: int) -> None:
            if depth > 64:
                self.complain(f"{path} is nested deeper than this will follow")
                return

            # Two names in one directory differing only in case. The runtime matches names case-insensitively, so the
            # second is unreachable: every lookup returns the first record that folds to the requested name. See
            # user-include/filesystem/entry.h.
            spelled: dict[str, str] = {}

            for name, obj, kind, _ in self.entries(number, seen):
                named.add(obj)
                already = spelled.setdefault(fold(name), name)
                if already != name:
                    self.complain(f"{path}/{name} and {path}/{already} differ only in case")

                if obj >= self.next_object:
                    self.complain(f"{path}/{name} names object {obj}, past the last one")
                    continue

                header = self.header(obj)
                if header.kind != kind:
                    self.complain(f"{path}/{name} is type {kind} in its directory and {header.kind} in its header")
                if header.parent != number:
                    self.complain(f"{path}/{name} records object {header.parent} as its parent, not {number}")

                # Made, then changed, with its bytes changed no later than anything else and nothing after the
                # checkpoint that names it.
                if not 1 <= header.born <= header.contents <= header.changed <= self.generation:
                    self.complain(
                        f"{path}/{name} was made in generation {header.born}, last rewritten in {header.contents} and "
                        f"last changed in {header.changed}, which the checkpoint, {self.generation}, cannot hold"
                    )

                if kind == TYPE_DIRECTORY:
                    descend(obj, f"{path}/{name}", depth + 1)
                else:
                    blocks = self.walk(header, seen)
                    if kind == TYPE_FILE:
                        for block in blocks:
                            if block:
                                references[block] = references.get(block, 0) + 1

        descend(OBJECT_ROOT, "", 0)

        # An object with a type that no name reaches. Its blocks stay allocated and its number stays off the free list,
        # so it keeps the object table at its length forever. This is what an interrupted write leaves.
        in_use: set[int] = {0, 1}
        for number in range(len(self.table_data) // OBJECT_HEADER_SIZE):
            kind = self.header(number).kind
            if kind != TYPE_NONE:
                in_use.add(number)
            if (kind != TYPE_NONE) and (number not in named):
                self.complain(f"object {number} is type {kind} and no name reaches it")

        # The volume's own structures, which the checkpoint names and no snapshot holds.
        structures: set[int] = set()
        self.walk(self.map, structures)
        numbers = self.read(self.objects, structures)
        snapshots = self.snapshots()
        self.walk(self.snapshot_table, structures)

        # The object map has a number's bit set exactly when the table has its slot filled, for every number in the
        # table, and is the table's length.
        if len(numbers) != (self.next_object + 7) // 8:
            self.complain(f"the object map is {len(numbers)} bytes and the table needs {(self.next_object + 7) // 8}")
        for number in range(len(numbers) * 8):
            marked = bool(numbers[number // 8] & (1 << (number % 8)))
            if marked != (number in in_use):
                self.complain(f"the object map has number {number} {'in use' if marked else 'free'}, and the table not")

        # The first block of the intent log, which the commit that wrote the checkpoint took for it. The blocks after
        # it, and the data its records name, are free in this map: a mount that replays them takes them.
        if self.log:
            if self.log >= self.blocks:
                self.complain(f"the intent log starts at block {self.log}, outside the volume")
            else:
                structures.add(self.log)
                if records := self.logged():
                    self.notes.append(
                        f"the intent log holds {records} record(s) of changes no checkpoint holds; a mount applies them"
                    )

        # What the snapshots hold beyond what the volume does. A snapshot's root is the checkpoint it kept, so nothing
        # in it can be born after that.
        kept: set[int] = set()
        for _, generation, table, _ in snapshots:
            self.reachable(table, kept, generation)

        # Each dead list holds blocks the volume stopped using between the snapshot before its owner and its owner, or
        # since the newest for the live volume's own list, that were born no later than that snapshot before. A block
        # born later would be in no snapshot and should have been freed; one listed twice, or still in use, would be
        # freed twice or under the volume.
        listed: set[int] = set()
        previous = 0
        owners = [(f'the snapshot "{name}"', generation, dead) for name, generation, _, dead in snapshots]
        owners.append(("the volume", None, self.dead))

        # What forgetting each snapshot would free, which its record says, or for the newest the checkpoint: the entries
        # of the list that follows it born after the snapshot before it. Counted from the lists while the checkpoint
        # says the counts are kept, which a build that does not keep them leaves unsaid.
        records = self.snapshot_records()
        expected = [0] * len(records)
        for owner_at, (_, _, dead) in enumerate(owners):
            for _, birth in self.dead_list(dead, structures):
                if owner_at and birth > (records[owner_at - 2][1] if owner_at >= 2 else 0):
                    expected[owner_at - 1] += 1
        if records and (self.checkpoint_flags & CHECKPOINT_COUNTED):
            recorded_counts = [held for *_, held in records[:-1]] + [self.held]
            for (name, *_), wanted, found in zip(records, expected, recorded_counts):
                if wanted != found:
                    self.complain(f'the snapshot "{name}" is said to hold {found} block(s) alone, and holds {wanted}')
        if not records and self.held:
            self.complain(f"the checkpoint says its newest snapshot holds {self.held} block(s), and it has none")

        # A revert the next mount makes, to the newest snapshot.
        if self.revert:
            if not records or records[-1][1] != self.revert:
                self.complain(f"the volume is to revert to generation {self.revert}, which is not its newest snapshot")
            else:
                self.notes.append(f'the next mount reverts it to the snapshot "{records[-1][0]}"')

        for owner, generation, dead in owners:
            for block, birth in self.dead_list(dead, structures):
                if birth > previous:
                    self.complain(
                        f"{owner}'s dead list holds block {block}, born in generation {birth}, after the snapshot "
                        f"before it ({previous})"
                    )
                if block in listed:
                    self.complain(f"block {block} is on more than one dead list")
                if block in seen or block in structures:
                    self.complain(f"block {block} is on a dead list and in use")
                listed.add(block)
            if generation is not None:
                previous = generation

        # The shared-block table: runs of blocks more than one file names, and how many beyond one, each named by
        # files or by orphans open when the checkpoint was written, which the kept list lists. With FEATURE_SHARED
        # exactly when it holds any. See services/storage.md#clones.
        table = self.read(self.shared, structures)
        shared: dict[int, int] = {}
        for at in range(0, len(table) - SHARED.size + 1, SHARED.size):
            first, length, extra = SHARED.unpack_from(table, at)
            if not first or not length or not extra or first + length > self.blocks:
                self.complain(f"the shared-block table holds a run of {length} from block {first}, {extra} more")
                continue
            for block in range(first, first + length):
                shared[block] = extra
        if bool(shared) != bool(self.features & FEATURE_SHARED):
            self.complain("the checkpoint's shared-blocks feature does not say whether its table holds any")

        # The kept list: blocks orphans open when the checkpoint was written held that a snapshot or another file may
        # hold too, which no tree of theirs names, the map leaves marked used, and a mount gives back.
        newest = max((generation for _, generation, _, _ in snapshots), default=0)
        held: set[int] = set()
        orphaned: dict[int, int] = {}
        for block, birth in self.dead_list(self.kept, structures):
            if block in shared:
                orphaned[block] = orphaned.get(block, 0) + 1
                continue
            if not 0 < birth <= newest:
                self.complain(f"the kept list holds block {block}, born in generation {birth}, which no snapshot holds")
            if block in seen or block in listed or block in held:
                self.complain(f"block {block} is on the kept list and in use or listed elsewhere")
            held.add(block)

        named_more = {
            block: count + orphaned.get(block, 0) - 1
            for block, count in references.items()
            if count + orphaned.get(block, 0) > 1
        }
        wrong = [block for block in sorted(set(named_more) | set(shared)) if named_more.get(block) != shared.get(block)]
        for block in wrong[:8]:
            self.complain(
                f"block {block} is named by {named_more.get(block, 0) + 1} file(s) and the shared-block table says "
                f"{shared.get(block, 0) + 1}"
            )
        held |= {block for block in orphaned if block not in seen}

        recorded = self.read(self.map, set())

        if self.checkpoint_flags & CHECKPOINT_DAMAGED:
            self.notes.append("a scrub found damage on the volume that it could not repair")

        # Part way through a conversion, which a mount goes on with: what it has got to, and the two key generations its
        # blocks are under.
        if self.converting:
            convert_from, convert_to, convert_object, convert_index = self.converting
            self.notes.append(
                f"it is being converted from key generation {convert_from} to {convert_to}, and has got to block "
                f"{convert_index} of object {convert_object} of {self.next_object}"
            )

        # An encrypted volume's key area: both copies, which a change writes one after the other, so one may be a
        # generation behind or damaged without anything being lost.
        if self.checkpoint_key:
            copies = []
            for end in (False, True):
                area = b"".join(
                    self.block(root_block(self.blocks, KEY_AREA_FIRST + at, end)) for at in range(KEY_AREA_BLOCKS)
                )
                copies.append(read_key_area_copy(area))
            if None in copies or copies[0] != copies[1]:
                self.notes.append("the two copies of the key area differ, or one is damaged; the newer is used")

        # The seal, over the superblock and the checkpoint, whose tree every block below it is checked against. It
        # detects changed content but is not authenticated: someone who can replace the image can also replace it.
        if self.sealed and seal(self.superblock, self.checkpoint_block) != self.sealed:
            self.complain("the volume does not match the digest it was sealed with")
        expected = (self.blocks + 7) // 8
        used = seen | structures | kept | listed | held
        if len(recorded) != expected:
            self.complain(f"the free map is {len(recorded)} bytes and the volume needs {expected}")
            return self.faults

        claimed = {block for block in range(self.blocks) if recorded[block // 8] & (1 << (block % 8))}

        # Blocks in use marked free could be reallocated over live data.
        for block in sorted(used - claimed)[:8]:
            self.complain(f"block {block} is referred to and the free map calls it free")

        # Allocated blocks nothing accounts for are wasted space, which nothing reclaims and no path known leaves.
        # Blocks a dead list holds that no snapshot reaches are counted too.
        spare = sorted(claimed - used)
        waiting = listed - kept
        if spare or waiting:
            self.notes.append(
                f"{len(kept - seen)} block(s) are reached only by a kept root, {len(waiting)} wait on a dead list "
                f"that no kept root reaches, and {len(spare)} more are reached by nothing"
            )

        # The checkpoint counts what the free map marks used.
        if self.blocks_used != len(claimed):
            self.complain(
                f"the checkpoint says {self.blocks_used} blocks are used and the free map marks {len(claimed)}"
            )

        return self.faults

    def file(self, path: str) -> bytes:
        """A file's contents, by absolute path, with names matched as the volume matches them."""
        number = OBJECT_ROOT
        parts = [part for part in path.split("/") if part]
        for index, part in enumerate(parts):
            wanted = TYPE_FILE if index == len(parts) - 1 else TYPE_DIRECTORY
            found = [(obj, kind) for name, obj, kind, _ in self.entries(number) if fold(name) == fold(part)]
            if not found or found[0][1] != wanted:
                raise SystemExit(f"mkdesktopfs: the volume holds no file {path}")
            number = found[0][0]

        return self.read(self.header(number))

    def salvage(self) -> tuple[Entry, list[str]]:
        """The volume's live tree as far as it reads, as entries the builder can write again, and what was lost, a line
        each. A directory whose records do not read holds the objects that record it as parent, named by their numbers;
        an object no directory names goes in its recorded parent, named so too, or in "Lost files" at the root when that
        is gone; file data no copy of which matched reads as zeros. As DesktopFs repairs a volume, but by writing it
        again, so snapshots are not carried. See services/storage.md#repairing."""
        lost: list[str] = []
        headers: dict[int, Header] = {}
        for number in range(OBJECT_ROOT, len(self.table_data) // OBJECT_HEADER_SIZE):
            header = unpack_header(self.table_data, number * OBJECT_HEADER_SIZE)
            if header.kind != TYPE_NONE:
                headers[number] = header
        if OBJECT_ROOT not in headers or headers[OBJECT_ROOT].kind != TYPE_DIRECTORY:
            raise SystemExit("mkdesktopfs: the volume's root is not a directory, so there is nothing to repair from")

        def damaged(header: Header) -> tuple[list[tuple[int, int]], bool]:
            """The runs of an object's data blocks that read as zeros, a block's index to the end of its run, and
            whether a node of its tree did, which makes holes of what it named."""
            runs: list[tuple[int, int]] = []
            seen: set[int] = set()
            found = self.present(header, seen)
            for index, (block, _, _, _) in found:
                if block in self.bad:
                    if runs and runs[-1][1] == index:
                        runs[-1] = (runs[-1][0], index + 1)
                    else:
                        runs.append((index, index + 1))
            return runs, bool(seen & self.bad - {block for _, (block, _, _, _) in found})

        # Each directory's records, where every block of them reads; the rest are rebuilt from parents.
        children: dict[int, dict[str, int]] = {}
        for number, header in headers.items():
            if header.kind != TYPE_DIRECTORY:
                continue
            found = self.entries(number)
            runs, nodes = damaged(header)
            if runs or nodes:
                lost.append(f"directory {number}: its records did not read, so it holds its objects by number")
                children[number] = {
                    f"#{child}": child
                    for child, below in headers.items()
                    if below.parent == number and child != OBJECT_ROOT
                }
                continue
            children[number] = {name: obj for name, obj, _, _ in found if obj in headers}

        # Every object no directory names, in its recorded parent if that is a directory, or in Lost files.
        named = {obj for names in children.values() for obj in names.values()} | {OBJECT_ROOT}
        for number in sorted(set(headers) - named):
            parent = headers[number].parent
            if parent not in children or parent == number:
                lost_files = next((obj for name, obj in children[OBJECT_ROOT].items() if name == "Lost files"), None)
                if lost_files is None:
                    lost_files = max(headers) + 1
                    headers[lost_files] = Header(kind=TYPE_DIRECTORY, mode=DIRECTORY_MODE, parent=OBJECT_ROOT)
                    children[lost_files] = {}
                    children[OBJECT_ROOT]["Lost files"] = lost_files
                parent = lost_files
            children[parent][f"#{number}"] = number
            lost.append(f"object {number}: no directory named it, so it is #{number} in directory {parent}")

        def entry(number: int, path: str, depth: int) -> Entry:
            header = headers[number]
            made = Entry(header.kind, header.mode)
            # One made here for lost files has no date of its own.
            made.modified, made.created = header.modified or None, header.created or None
            if header.kind == TYPE_DIRECTORY:
                if depth > 64:
                    return made
                for name, child in sorted(children.get(number, {}).items()):
                    made.children[name] = entry(child, f"{path}/{name}", depth + 1)
                return made
            made.data = self.contents(header) if header.kind == TYPE_FILE else self.read(header)
            runs, nodes = damaged(header)
            for first, end in runs:
                lost.append(f"{path}: bytes {first * BLOCK_SIZE} to {end * BLOCK_SIZE} did not read, and are zeros")
            if nodes:
                lost.append(f"{path}: a node of its tree did not read, and what it named reads as zeros")
            return made

        return entry(OBJECT_ROOT, "", 0), lost

    def tree(self) -> Entry:
        """The volume's live tree, as entries the builder can write again. Snapshots are not carried."""

        def descend(number: int) -> Entry:
            above = self.header(number)
            directory = Entry(TYPE_DIRECTORY, above.mode)
            directory.modified, directory.created = above.modified, above.created
            for name, obj, kind, _ in self.entries(number):
                if kind == TYPE_DIRECTORY:
                    directory.children[name] = descend(obj)
                    continue
                header = self.header(obj)
                entry = Entry(kind, header.mode)
                entry.modified, entry.created = header.modified, header.created
                entry.data = self.contents(header) if kind == TYPE_FILE else self.read(header)
                directory.children[name] = entry
            return directory

        return descend(OBJECT_ROOT)

    def show(self) -> None:
        print(f"{self.label or '(no label)'}  {self.uuid}  {self.blocks} blocks of {BLOCK_SIZE}")
        print(f"generation {self.generation}, {self.blocks_used} blocks used, {self.next_object - 1} objects")

        records = self.snapshot_records()
        for at, (name, generation, table, dead, held) in enumerate(records):
            alone = self.held if at == len(records) - 1 else held
            print(
                f'  kept as "{name}" at generation {generation}, {table.size // OBJECT_HEADER_SIZE} objects, '
                f"{dead.size // FREED.size} on its dead list, {alone} block(s) held by it alone"
            )

        def descend(number: int, indent: str) -> None:
            for name, obj, kind, _ in self.entries(number):
                header = self.header(obj)
                mark = "/" if kind == TYPE_DIRECTORY else ("@" if kind == TYPE_SYMLINK else "")
                print(f"{indent}{name}{mark}  {header.mode:04o}  {header.size}  #{obj}")
                if kind == TYPE_DIRECTORY:
                    descend(obj, indent + "  ")

        descend(OBJECT_ROOT, "  ")


def fixture(sectors: int) -> bytes:
    return b"".join(sector(number) for number in range(sectors))


def device_size(path: str) -> int:
    """How many bytes a disk or partition holds.

    Seeking to the end says on Linux. A macOS disk seeks to zero, so there the disk is asked for its block size and
    count, DKIOCGETBLOCKSIZE and DKIOCGETBLOCKCOUNT in <sys/disk.h>.
    """
    descriptor = os.open(path, os.O_RDONLY)
    try:
        size = os.lseek(descriptor, 0, os.SEEK_END)
        if size or sys.platform != "darwin":
            return size

        import fcntl
        import struct

        block = struct.unpack("<I", fcntl.ioctl(descriptor, 0x40046418, bytes(4)))[0]
        count = struct.unpack("<Q", fcntl.ioctl(descriptor, 0x40086419, bytes(8)))[0]
        return block * count
    finally:
        os.close(descriptor)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", help="image to produce")
    parser.add_argument(
        "--update",
        metavar="IMAGE",
        help="rewrite an existing image, a bare volume or a disk this tool wrote, with the entries added. A file"
        " already at an entry's path is replaced. The volume keeps its label, identity and size, unless --grow"
        " enlarges it, and loses its snapshots",
    )
    parser.add_argument(
        "--repair",
        action="store_true",
        help="with --update, write the volume again from what its live tree still reads, from an older checkpoint if"
        " the newest's object table does not read: directories that do not read hold their objects by number, an object"
        " no directory names goes in its parent or in Lost files, and damaged file data reads as zeros. Snapshots are"
        " not kept",
    )
    parser.add_argument(
        "--grow",
        action="store_true",
        help="with --update, enlarge a volume too small for what it holds, to a whole multiple of"
        f" {GROWTH // (1024 * 1024)} MB with at least a quarter of it free, and a disk's partition with it",
    )
    parser.add_argument(
        "--free",
        type=int,
        default=0,
        metavar="BYTES",
        help="with --grow, count a volume with less than this free as too small",
    )
    parser.add_argument("--check", metavar="IMAGE", help="verify an image instead of writing one")
    parser.add_argument("--list", metavar="IMAGE", help="print an image's tree instead of writing one")
    parser.add_argument(
        "--read",
        nargs=2,
        metavar=("IMAGE", "PATH"),
        help="write one file of an image to standard output instead of writing one",
    )
    parser.add_argument(
        "--offset",
        type=int,
        default=None,
        metavar="BYTES",
        help="where the volume begins in what --check, --list, --read or --update was given, for looking inside"
        " a disk rather than at a volume of its own",
    )
    parser.add_argument(
        "--size",
        type=int,
        default=None,
        help="volume size in bytes (default: what the volume holds with --seal, the whole device when --output is"
        f" one, else {DEFAULT_SIZE})",
    )
    parser.add_argument(
        "--user-volume",
        action="store_true",
        help="mark the volume as one made to hold a person's files, which the namespace may choose as /User without"
        " user= naming it; see services/storage.md#the-system-and-user-volumes. With --update, marks a volume that"
        " was not, and a volume marked before stays marked either way",
    )
    parser.add_argument(
        "--seal",
        action="store_true",
        help="record a SHA-256 of the volume in its superblock. A sealed volume may not be written"
        " to -- a digest of a volume that then changed would be a digest of nothing",
    )
    parser.add_argument(
        "--seal-output",
        metavar="FILE",
        help="with --seal, also write the digest to FILE as hexadecimal. The boot archive carries it, so the"
        " namespace can tell this build's system volume from another's with the same UUID",
    )
    parser.add_argument(
        "--compress",
        action="store_true",
        help="store files compressed. Only worth it for a volume that is read far more often than"
        " it is built, which is what an install is",
    )
    parser.add_argument(
        "--encrypt",
        action="store_true",
        help="encrypt the volume under a new key, wrapped under the password --password-file holds and a recovery key"
        " this prints, or with --update, one in the clear. Needs OpenSSL's libcrypto",
    )
    parser.add_argument(
        "--password-file",
        metavar="FILE",
        help="the password of an encrypted volume, the first line of FILE: the one --encrypt sets, or the one that"
        " unlocks the volume --check, --list, --read or --update is given",
    )
    parser.add_argument(
        "--recovery-file",
        metavar="FILE",
        help="the recovery key that unlocks an encrypted volume, in place of --password-file",
    )
    parser.add_argument(
        "--date-file",
        metavar="FILE",
        help="date what this writes by the time in FILE, in seconds since 1970 (default: SOURCE_DATE_EPOCH, else"
        " 2000-01-01, or now with --update)",
    )
    parser.add_argument("--label", default="DESKTOP", help="volume label (default: %(default)s)")
    parser.add_argument(
        "--partition-offset",
        type=int,
        default=None,
        metavar="BYTES",
        help="write a whole disk: a master boot record, then the volume at this offset",
    )
    parser.add_argument(
        "--uuid",
        default="00000000-0000-0000-0000-000000000000",
        help="the volume's stable identity, which is what Boot.json or user= names, or `random` for a new one, which"
        " is printed (default: %(default)s)",
    )
    parser.add_argument(
        "--entry",
        nargs=2,
        action="append",
        default=[],
        metavar=("IMAGE_PATH", "FILE"),
        help="a file to place at an absolute path in the volume; repeat once per entry",
    )
    parser.add_argument(
        "--executable",
        nargs=2,
        action="append",
        default=[],
        metavar=("IMAGE_PATH", "FILE"),
        help=f"the same, as a program: mode {PROGRAM_MODE:o} rather than {FILE_MODE:o}",
    )
    parser.add_argument(
        "--remove",
        action="append",
        default=[],
        metavar="IMAGE_PATH",
        help="with --update, remove the file or directory at IMAGE_PATH, if there is one, before placing entries."
        " Replacing a bundle this way leaves none of the old copy's files behind",
    )
    parser.add_argument(
        "--tree",
        nargs=2,
        action="append",
        default=[],
        metavar=("IMAGE_PATH", "DIRECTORY"),
        help="every file and symbolic link under DIRECTORY, placed under IMAGE_PATH,"
        f" as a program (mode {PROGRAM_MODE:o}) where the file is executable",
    )
    parser.add_argument(
        "--symlink",
        nargs=2,
        action="append",
        default=[],
        metavar=("IMAGE_PATH", "TARGET"),
        help="a symbolic link at an absolute path, naming TARGET",
    )
    parser.add_argument(
        "--fixture",
        nargs=2,
        action="append",
        default=[],
        metavar=("IMAGE_PATH", "SECTORS"),
        help="a generated file of that many self-describing 512-byte sectors; see tools/mkdisk.py",
    )
    options = parser.parse_args()

    def first_line(name: str | None) -> str | None:
        if name is None:
            return None
        with open(name, encoding="utf-8") as handle:
            return handle.readline().rstrip("\r\n")

    password = first_line(options.password_file)
    recovery = first_line(options.recovery_file)

    if options.check or options.list or options.read:
        name = options.check or options.list or options.read[0]
        volume = Volume(ImageFile(name, options.offset), password, recovery)

        if options.list:
            volume.show()
            return 0

        if options.read:
            sys.stdout.buffer.write(volume.file(options.read[1]))
            return 0

        complaints = volume.check()
        for note in volume.notes:
            sys.stderr.write(f"mkdesktopfs: {name}: {note}\n")

        for complaint in complaints:
            sys.stderr.write(f"mkdesktopfs: {name}: {complaint}\n")

        if complaints:
            return 1

        kept = len(volume.snapshots())
        held = f", {kept} snapshot(s)" if kept else ""
        held += ", sealed" if volume.sealed else ""
        held += ", a user volume" if volume.flags & VOLUME_USER else ""
        held += ", encrypted" if volume.checkpoint_key else ""
        print(f"{name}: {volume.blocks_used} of {volume.blocks} blocks, generation {volume.generation}{held}, sound")
        return 0

    if bool(options.output) == bool(options.update):
        sys.stderr.write("mkdesktopfs: one of --output, --update, --check or --list is required\n")
        return 1

    if options.encrypt and (options.seal or password is None):
        sys.stderr.write("mkdesktopfs: --encrypt makes an unsealed volume under the password --password-file holds\n")
        return 1

    if options.seal_output and not options.seal:
        sys.stderr.write("mkdesktopfs: --seal-output needs --seal\n")
        return 1

    if options.update and (
        options.partition_offset is not None or options.seal or options.uuid != parser.get_default("uuid")
    ):
        sys.stderr.write("mkdesktopfs: --update keeps the volume's layout, identity and seal\n")
        return 1
    if options.seal and options.user_volume:
        sys.stderr.write("mkdesktopfs: a sealed volume cannot be written, so it holds no one's files\n")
        return 1
    if options.remove and not options.update:
        sys.stderr.write("mkdesktopfs: --remove needs --update\n")
        return 1
    if options.grow and not options.update:
        sys.stderr.write("mkdesktopfs: --grow needs --update\n")
        return 1
    if options.free and not options.grow:
        sys.stderr.write("mkdesktopfs: --free needs --grow\n")
        return 1
    if options.repair and not options.update:
        sys.stderr.write("mkdesktopfs: --repair needs --update\n")
        return 1

    # What an update starts from: the volume's live tree, and where in the file the volume is.
    existing = None
    base = 0
    if options.update:
        if not os.path.isfile(options.update):
            sys.stderr.write(f"mkdesktopfs: {options.update} is not an image file\n")
            return 1
        opened = ImageFile(options.update, options.offset)
        base = opened.base
        existing = Volume(opened, password, recovery)

        # A repair falls back past a checkpoint whose object table does not read whole.
        while options.repair and existing.bad:
            sys.stderr.write(
                f"mkdesktopfs: {options.update}: the object table of generation {existing.generation} does not read; "
                "trying the checkpoint before it\n"
            )
            existing = Volume(opened, password, recovery, before=existing.generation)

        complaints = existing.check()
        if complaints and not options.repair:
            for complaint in complaints:
                sys.stderr.write(f"mkdesktopfs: {options.update}: {complaint}\n")
            return 1
        if existing.sealed:
            sys.stderr.write(f"mkdesktopfs: {options.update} is sealed, and may not be written to\n")
            return 1
        # Rebuilding from the checkpoint would lose what fsync made durable since it, which a repair says.
        if (records := existing.logged()) and options.repair:
            sys.stderr.write(f"mkdesktopfs: {options.update}: the {records} change(s) its intent log holds are lost\n")
        elif records:
            sys.stderr.write(
                f"mkdesktopfs: {options.update} holds {records} change(s) in its intent log that no checkpoint holds; "
                "mount it once, which applies them, before updating it\n"
            )
            return 1
        # Its live tree is not what a mount serves, which reverts it first.
        if existing.revert:
            sys.stderr.write(
                f"mkdesktopfs: {options.update} is to be reverted to a snapshot; mount it once, which reverts it, "
                "before updating it\n"
            )
            return 1
        # Written again under the key it was under, with its key area as it was, which a volume converting is under
        # two of.
        if existing.converting:
            sys.stderr.write(
                f"mkdesktopfs: {options.update} is being converted to another key; mount it until that finishes\n"
            )
            return 1
        if existing.checkpoint_key and len(existing.volume_keys) != 1:
            sys.stderr.write(f"mkdesktopfs: {options.update} is under more than one key generation\n")
            return 1
        options.output = options.update
        options.uuid = str(existing.uuid)
        options.label = existing.label
        options.size = existing.blocks * BLOCK_SIZE
        options.user_volume = options.user_volume or bool(existing.flags & VOLUME_USER)

    try:
        identity = uuidlib.uuid4() if options.uuid == "random" else uuidlib.UUID(options.uuid)
    except ValueError:
        sys.stderr.write(f"mkdesktopfs: {options.uuid} is not a UUID\n")
        return 1

    # A device, such as a Linux partition, is written in place: only the blocks the volume uses, and sized to fit it.
    device = os.path.exists(options.output) and not stat.S_ISREG(os.stat(options.output).st_mode)
    if device and options.partition_offset is not None:
        sys.stderr.write("mkdesktopfs: --partition-offset writes a disk image, not a device\n")
        return 1

    # A sealed volume is sized once its tree is known.
    if options.size is None and not options.seal:
        options.size = DEFAULT_SIZE
        if device:
            options.size = device_size(options.output) // BLOCK_SIZE * BLOCK_SIZE

    if options.size is not None and (options.size % BLOCK_SIZE or options.size < BLOCK_SIZE * MINIMUM_BLOCKS):
        sys.stderr.write(
            f"mkdesktopfs: the image must be a whole number of {BLOCK_SIZE}-byte blocks, and hold a volume\n"
        )
        return 1

    if options.date_file:
        with open(options.date_file, encoding="ascii") as handle:
            when = int(handle.read())
    else:
        when = int(os.environ.get("SOURCE_DATE_EPOCH", time.time() if existing else FIXED_TIMESTAMP))
    if existing and options.repair:
        root, lost = existing.salvage()
        for line in lost:
            sys.stderr.write(f"mkdesktopfs: {options.update}: {line}\n")
    else:
        root = existing.tree() if existing else Entry(TYPE_DIRECTORY)

    for image_path in options.remove:
        if error := path_error(image_path):
            sys.stderr.write(f"mkdesktopfs: {error}: {image_path}\n")
            return 1
        remove(root, image_path)

    named: list[tuple[str, Entry]] = []

    plain = [(path, source, FILE_MODE) for path, source in options.entry]
    marked = [(path, source, PROGRAM_MODE) for path, source in options.executable]

    for image_path, source, mode in plain + marked:
        if not os.path.isfile(source):
            sys.stderr.write(f"mkdesktopfs: missing input: {source}\n")
            return 1
        entry = Entry(TYPE_FILE, mode)
        with open(source, "rb") as handle:
            entry.data = handle.read()
        named.append((image_path, entry))

    for image_path, directory in options.tree:
        if not os.path.isdir(directory):
            sys.stderr.write(f"mkdesktopfs: missing directory: {directory}\n")
            return 1
        for parent, directories, files in os.walk(directory):
            directories.sort()
            for name in sorted(files) + [name for name in directories if os.path.islink(os.path.join(parent, name))]:
                source = os.path.join(parent, name)
                relative = os.path.relpath(source, directory).replace(os.sep, "/")
                if os.path.islink(source):
                    entry = Entry(TYPE_SYMLINK)
                    entry.data = os.readlink(source).encode()
                else:
                    entry = Entry(TYPE_FILE, PROGRAM_MODE if os.access(source, os.X_OK) else FILE_MODE)
                    with open(source, "rb") as handle:
                        entry.data = handle.read()
                named.append((image_path.rstrip("/") + "/" + relative, entry))

    for image_path, target in options.symlink:
        entry = Entry(TYPE_SYMLINK)
        entry.data = target.encode()
        named.append((image_path, entry))

    for image_path, count in options.fixture:
        entry = Entry(TYPE_FILE)
        entry.data = fixture(int(count, 0))
        named.append((image_path, entry))

    for image_path, entry in named:
        if error := path_error(image_path):
            sys.stderr.write(f"mkdesktopfs: {error}: {image_path}\n")
            return 1
        if error := place(root, image_path, entry, replace=existing is not None):
            sys.stderr.write(f"mkdesktopfs: {error}\n")
            return 1

    if options.size is None:
        options.size = fitted_blocks(root, options.compress) * BLOCK_SIZE
    grown = False
    if options.grow:
        needed = fitted_blocks(root, options.compress) * BLOCK_SIZE + options.free
        if needed > options.size:
            wanted = needed + needed // 3
            options.size = (wanted + GROWTH - 1) // GROWTH * GROWTH
            grown = True
    blocks = options.size // BLOCK_SIZE

    # The key an encrypted volume is under, its key generation and what its key area holds.
    cipher = None
    key = 1
    keys = b""
    printed = None
    if options.encrypt or (existing and existing.checkpoint_key):
        import crypto
        import keyslots

        if existing and existing.checkpoint_key:
            key, volume_key = existing.volume_keys[0]
            keys = existing.key_area or b""
        else:
            keys, volume_key, printed = keyslots.make(password or "", key)
        cipher = crypto.Xts(volume_key)

    # Twice, for the reason Builder gives: the free map describes the volume containing it. A volume being grown grows
    # again while the layout does not fit, as one with as many blocks as fitted_blocks counts may have no free run long
    # enough for a large file between its metadata's copies.
    shared = (options.seal, options.compress, True, cipher, key, keys, VOLUME_USER if options.user_volume else 0)
    while True:
        try:
            _, occupancy = build(blocks, root, options.label, identity, when, None, *shared)
            image, settled = build(blocks, root, options.label, identity, when, occupancy, *shared)
            break
        except TooSmall:
            if not options.grow:
                raise
            options.size = (options.size // GROWTH + 1) * GROWTH
            blocks = options.size // BLOCK_SIZE
            grown = True
    if settled != occupancy:
        sys.stderr.write("mkdesktopfs: the layout did not settle, which is a bug in this tool\n")
        return 1

    if existing:
        # Everything before the volume, such as a disk's master boot record, is kept as it was, except that a grown
        # volume's partition grows with it.
        with open(options.output, "r+b") as handle:
            handle.truncate(base)
            if grown and base:
                handle.seek(0)
                handle.write(
                    master_boot_record(base // SECTOR, options.size // SECTOR, PARTITION_TYPE_DESKTOPFS, bootable=False)
                )
            image.write_to(handle, base)
            handle.truncate(base + options.size)
    elif device:
        with open(options.output, "r+b", buffering=0) as handle:
            image.write_to(handle, 0)
            os.fsync(handle.fileno())
    else:
        directory = os.path.dirname(options.output)
        if directory:
            os.makedirs(directory, exist_ok=True)

        with open(options.output, "wb") as handle:
            # A bare volume, or a disk with the volume as its only partition. Block numbers are relative to the volume
            # start either way, as the partition layer ensures, so a file system reads the same from a volume or a whole
            # disk apart from where block zero is.
            base = 0
            if options.partition_offset is not None:
                handle.write(
                    master_boot_record(
                        options.partition_offset // SECTOR,
                        options.size // SECTOR,
                        PARTITION_TYPE_DESKTOPFS,
                        bootable=False,
                    )
                )
                base = options.partition_offset

            image.write_to(handle, base)
            handle.truncate(base + options.size)

    if options.uuid == "random":
        print(f"desktopfs:{identity}")

    if printed:
        print(f"recovery key: {printed}")

    if options.seal_output:
        with open(options.seal_output, "w") as handle:
            handle.write(bytes(image[SUPERBLOCK_DIGEST_OFFSET : SUPERBLOCK_DIGEST_OFFSET + DIGEST_SIZE]).hex())

    return 0


if __name__ == "__main__":
    sys.exit(main())
