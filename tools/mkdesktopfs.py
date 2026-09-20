#!/usr/bin/env python3
"""Build or check a desktopfs volume image.
Write a directory tree with sequential allocation and an initial checkpoint.
--check validates checksums, records, object headers, reachability and allocation.
Allocation follows input order; timestamps use SOURCE_DATE_EPOCH.
See services/storage.md and tools/desktopfs.py for the format."""

from __future__ import annotations

import argparse
import os
import string
import sys
import uuid as uuidlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import lz4
from desktopfs import (
    BLOCK_SIZE,
    CHECKPOINT,
    CHECKPOINT_CHECKSUM_OFFSET,
    CHECKPOINT_COUNT,
    CHECKPOINT_FIRST,
    CHECKPOINT_TABLE_OFFSET,
    CHECKPOINT_TAIL,
    CHUNK_COUNT,
    CHUNK_LENGTH,
    CHUNK_SIZE,
    DIGEST_SIZE,
    DIRECTORY_RECORD,
    DIRECTORY_RECORD_SIZE,
    FANOUT,
    FIRST_FREE_BLOCK,
    FIRST_OBJECT,
    FLAG_COMPRESSED,
    FLAG_EXECUTABLE,
    LABEL_SIZE,
    MAGIC,
    OBJECT_FREE_MAP,
    OBJECT_HEADER,
    OBJECT_HEADER_SIZE,
    OBJECT_ROOT,
    POINTER,
    SNAPSHOT_HEAD,
    SNAPSHOT_NAME_LENGTH_OFFSET,
    SNAPSHOT_NAME_OFFSET,
    SNAPSHOT_RECORD_SIZE,
    SNAPSHOT_TABLE_OFFSET,
    SUPERBLOCK,
    SUPERBLOCK_CHECKSUM_OFFSET,
    SUPERBLOCK_DIGEST_OFFSET,
    TYPE_DIRECTORY,
    TYPE_FILE,
    TYPE_NONE,
    TYPE_SYMLINK,
    VERSION,
    checksum,
    levels_for,
    record_length,
    seal,
)
from gpt import PARTITION_TYPE_DESKTOPFS, master_boot_record
from mkdisk import SECTOR, sector

DEFAULT_SIZE = 64 * 1024 * 1024

# Where the volume begins when this writes a whole disk, which is where every partitioning tool has
# put one since about 2009: aligned to any erase block a device is likely to have, and with room in
# front of it for a boot loader. tools/mkfatimage.py says the same at more length.
DEFAULT_PARTITION_OFFSET = 1024 * 1024

# 2000-01-01 UTC, for the reason tools/mkfatimage.py gives at length: a fixed instant, so that
# copying a rebuilt binary in does not change the bytes around it.
FIXED_TIMESTAMP = 946684800


class Entry:
    """One thing in the tree being built. A directory holds children; anything else holds bytes."""

    def __init__(self, kind: int, executable: bool = False) -> None:
        self.kind = kind
        self.executable = executable
        self.data = b""
        self.children: dict[str, Entry] = {}
        self.object = 0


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


_FOLD = str.maketrans(string.ascii_lowercase, string.ascii_uppercase)


def fold(name: str) -> str:
    """A name as the runtime compares it: ASCII letters upper cased, any other byte unchanged.

    The same rule as desktop::filesystem::foldName in user-include/filesystem/name.h, which is
    deliberately not Unicode case folding.
    """
    return name.translate(_FOLD)


def matching(children: dict[str, Entry], name: str) -> str | None:
    """The child that `name` names, in whatever case it was written down, or None.

    Names are matched the way the runtime matches them, so a directory may not hold two that
    differ only in case. Nothing on a sealed volume goes through the create path that enforces
    this at run time, so this tool is where it is enforced instead.
    """
    folded = fold(name)
    for existing in children:
        if fold(existing) == folded:
            return existing

    return None


def place(root: Entry, path: str, entry: Entry) -> str | None:
    """Puts `entry` at `path`, making the directories above it."""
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
    if existing == name:
        return f"duplicate path: {path}"
    if existing is not None:
        return f"{path} and {walked}/{existing} differ only in case"

    at.children[name] = entry
    return None


class Builder:
    """Lays a tree out in blocks.

    Run twice. The free map is an object of the volume, so its contents depend on where everything
    ended up -- including on where the map itself ended up. Nothing about the *sizes* depends on the
    map's contents, though, so a second pass over the same tree with the first pass's map allocates
    every block at the same number and simply writes the right bytes into it. The fixed point is
    reached in one step and the second pass asserts that it was.
    """

    def __init__(self, blocks: int, occupancy: bytearray | None) -> None:
        self.blocks = blocks
        self.image = bytearray(blocks * BLOCK_SIZE)
        self.used = bytearray(blocks)
        self.cursor = FIRST_FREE_BLOCK

        for block in range(FIRST_FREE_BLOCK):
            self.used[block] = 1

        # The map as the previous pass left it, or nothing on the first pass.
        self.occupancy = occupancy

    def allocate(self, count: int) -> int:
        first = self.cursor
        if first + count > self.blocks:
            raise SystemExit(
                f"mkdesktopfs: the image is too small: {self.blocks} blocks of {BLOCK_SIZE} "
                f"cannot hold what was asked for"
            )
        for block in range(first, first + count):
            self.used[block] = 1
        self.cursor += count
        return first

    def write(self, block: int, data: bytes) -> tuple[int, int]:
        assert len(data) <= BLOCK_SIZE
        padded = data + bytes(BLOCK_SIZE - len(data))
        self.image[block * BLOCK_SIZE : (block + 1) * BLOCK_SIZE] = padded
        return block, checksum(padded)

    def put(self, data: bytes) -> tuple[int, int]:
        return self.write(self.allocate(1), data)

    def store(self, data: bytes) -> tuple[int, tuple[int, int]]:
        """Writes an object's bytes and builds its pointer tree. Answers levels and the root."""
        count = (len(data) + BLOCK_SIZE - 1) // BLOCK_SIZE
        if count == 0:
            return 0, (0, 0)

        first = self.allocate(count)
        pointers = [
            self.write(first + index, data[index * BLOCK_SIZE : (index + 1) * BLOCK_SIZE]) for index in range(count)
        ]

        levels = 0
        while len(pointers) > 1:
            above = []
            for start in range(0, len(pointers), FANOUT):
                group = pointers[start : start + FANOUT]
                node = bytearray(BLOCK_SIZE)
                for slot, (block, digest) in enumerate(group):
                    POINTER.pack_into(node, slot * POINTER.size, block, digest)
                above.append(self.put(bytes(node)))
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
        data = bytearray((self.blocks + 7) // 8)
        for block in range(self.blocks):
            if self.used[block]:
                data[block // 8] |= 1 << (block % 8)
        return data


def compressed_stream(data: bytes) -> bytes | None:
    """A compressed object's bytes: a table of chunk lengths, then the chunks.

    None when compressing would not be worth it, which is the honest answer for anything already
    compressed or too small to have any redundancy in it -- a chunk that grew is stored as it was,
    and a whole object that grew is not compressed at all.
    """
    chunks = [lz4.compress(data[at : at + CHUNK_SIZE]) for at in range(0, len(data), CHUNK_SIZE)]

    table = CHUNK_COUNT.pack(len(chunks))
    table += b"".join(CHUNK_LENGTH.pack(len(chunk)) for chunk in chunks)
    table += bytes(-len(table) % 8)

    stream = table + b"".join(chunks)

    # Only if it actually saves a block. Compressing a file into the same number of blocks costs a
    # decompression per read and buys nothing.
    if len(stream) // BLOCK_SIZE >= (len(data) + BLOCK_SIZE - 1) // BLOCK_SIZE:
        return None

    return stream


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
            FLAG_EXECUTABLE if below.executable else 0,
        )
        record[DIRECTORY_RECORD_SIZE : DIRECTORY_RECORD_SIZE + len(encoded)] = encoded
        current += record

    if current or not blocks:
        blocks.append(current)

    return b"".join(bytes(block) + bytes(BLOCK_SIZE - len(block)) for block in blocks)


def number_objects(root: Entry) -> list[Entry]:
    """Object numbers, breadth first from the root, so that a listing reads roughly in order."""
    root.object = OBJECT_ROOT
    objects = [root]
    next_object = FIRST_OBJECT

    queue = [root]
    while queue:
        at = queue.pop(0)
        for name in sorted(at.children):
            below = at.children[name]
            below.object = next_object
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
) -> tuple[bytearray, bytearray]:
    builder = Builder(blocks, occupancy)
    objects = number_objects(root)

    headers: dict[int, bytes] = {}

    def header(entry: Entry, levels: int, root_pointer: tuple[int, int], size: int, stored: int = 0) -> bytes:
        flags = FLAG_EXECUTABLE if entry.executable else 0
        flags |= FLAG_COMPRESSED if stored else 0

        return OBJECT_HEADER.pack(
            entry.kind,
            flags,
            levels,
            size,
            when,
            when,
            root_pointer[0],
            root_pointer[1],
            stored,
            bytes(8),
        )

    # Files and symlinks first, so that their bytes land contiguously and in the order they were
    # named; then the directories, whose records need every object number to be settled.
    for entry in objects:
        if entry.kind != TYPE_DIRECTORY:
            stream = None
            if compress and (entry.kind == TYPE_FILE) and entry.data:
                stream = compressed_stream(entry.data)

            if stream is None:
                levels, pointer = builder.store(entry.data)
                headers[entry.object] = header(entry, levels, pointer, len(entry.data))
            else:
                levels, pointer = builder.store(stream)
                headers[entry.object] = header(entry, levels, pointer, len(entry.data), len(stream))

    for entry in objects:
        if entry.kind == TYPE_DIRECTORY:
            data = directory_bytes(entry, sorted(entry.children))
            levels, pointer = builder.store(data)
            headers[entry.object] = header(entry, levels, pointer, len(data))

    # The free map, whose contents are the previous pass's answer and whose size never depends on
    # them.
    map_data = builder.free_map()
    map_levels, map_pointer = builder.store(map_data)
    map_entry = Entry(TYPE_FILE)
    headers[OBJECT_FREE_MAP] = header(map_entry, map_levels, map_pointer, len(map_data))

    highest = max(headers)
    table = bytearray((highest + 1) * OBJECT_HEADER_SIZE)
    for number, encoded in headers.items():
        table[number * OBJECT_HEADER_SIZE : (number + 1) * OBJECT_HEADER_SIZE] = encoded

    table_levels, table_pointer = builder.store(bytes(table))
    table_header = OBJECT_HEADER.pack(
        TYPE_FILE,
        0,
        table_levels,
        len(table),
        when,
        when,
        table_pointer[0],
        table_pointer[1],
        0,
        bytes(8),
    )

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
        CHECKPOINT_FIRST,
        CHECKPOINT_COUNT,
        0,
        bytes(DIGEST_SIZE),
    )
    digest = checksum(bytes(superblock))
    superblock[SUPERBLOCK_CHECKSUM_OFFSET : SUPERBLOCK_CHECKSUM_OFFSET + 8] = digest.to_bytes(8, "little")
    builder.image[0:BLOCK_SIZE] = superblock

    checkpoint = bytearray(BLOCK_SIZE)
    CHECKPOINT.pack_into(checkpoint, 0, 1, 0, highest + 1, sum(builder.used))
    checkpoint[CHECKPOINT_TABLE_OFFSET : CHECKPOINT_TABLE_OFFSET + OBJECT_HEADER_SIZE] = table_header
    CHECKPOINT_TAIL.pack_into(checkpoint, CHECKPOINT_TABLE_OFFSET + OBJECT_HEADER_SIZE, 0, when)
    digest = checksum(bytes(checkpoint))
    checkpoint[CHECKPOINT_CHECKSUM_OFFSET : CHECKPOINT_CHECKSUM_OFFSET + 8] = digest.to_bytes(8, "little")

    # Generation one goes in slot one, which is what `generation mod CHECKPOINT_COUNT` says. The
    # other three stay zero, which is a slot that was never written.
    slot = CHECKPOINT_FIRST + (1 % CHECKPOINT_COUNT)
    builder.image[slot * BLOCK_SIZE : (slot + 1) * BLOCK_SIZE] = checkpoint

    # And the seal, last, because it covers everything above it. Written into the superblock, whose
    # own checksum is then recomputed -- the digest is taken with both of those fields read as
    # zeroes, so neither has to be settled before it is computed.
    if sealed:
        bits = builder.occupancy_now()
        digest = seal(bytes(builder.image), blocks, lambda block: bits[block // 8] & (1 << (block % 8)))

        superblock[SUPERBLOCK_DIGEST_OFFSET : SUPERBLOCK_DIGEST_OFFSET + DIGEST_SIZE] = digest
        superblock[SUPERBLOCK_CHECKSUM_OFFSET : SUPERBLOCK_CHECKSUM_OFFSET + 8] = bytes(8)
        again = checksum(bytes(superblock))
        superblock[SUPERBLOCK_CHECKSUM_OFFSET : SUPERBLOCK_CHECKSUM_OFFSET + 8] = again.to_bytes(8, "little")
        builder.image[0:BLOCK_SIZE] = superblock

    return builder.image, builder.occupancy_now()


class Volume:
    """Reading an image back, the way the running system reads one.

    Deliberately independent of the builder above: it starts from the superblock and follows only
    what it finds, so a checker that agrees with the writer because it shares the writer's opinion
    is not a thing this can accidentally become.
    """

    def __init__(self, image: bytes) -> None:
        self.image = image
        self.faults: list[str] = []
        self.seen_faults: set[str] = set()

        # A checkpoint slot that does not match its checksum is not damage. It is what a machine
        # that stopped in the middle of writing one leaves behind, and falling back to the
        # generation before it is what a mount is meant to do -- so it is said and not counted.
        self.notes: list[str] = []

        if len(image) < BLOCK_SIZE * FIRST_FREE_BLOCK:
            raise SystemExit("mkdesktopfs: the image is too small to hold a superblock")

        (magic, version, block_size, self.blocks, identity, label, first, count, digest, sealed) = (
            SUPERBLOCK.unpack_from(image, 0)
        )

        if magic != MAGIC:
            raise SystemExit("mkdesktopfs: not a desktopfs volume")
        if version != VERSION:
            raise SystemExit(f"mkdesktopfs: version {version} is not one this understands")
        if block_size != BLOCK_SIZE:
            raise SystemExit(f"mkdesktopfs: a block of {block_size} bytes is not one this understands")

        bare = bytearray(image[0:BLOCK_SIZE])
        bare[SUPERBLOCK_CHECKSUM_OFFSET : SUPERBLOCK_CHECKSUM_OFFSET + 8] = bytes(8)
        if checksum(bytes(bare)) != digest:
            self.complain("the superblock's checksum does not match its contents")

        self.sealed = sealed if any(sealed) else b""
        self.uuid = uuidlib.UUID(bytes=identity)
        self.label = label.rstrip(b"\0").decode(errors="replace")
        self.checkpoint_first = first
        self.checkpoint_count = count

        self.generation, self.table, self.next_object, self.blocks_used, self.snapshot_table = self.newest()
        self.table_data = self.read(self.table)

    def complain(self, what: str) -> None:
        if what not in self.seen_faults:
            self.seen_faults.add(what)
            self.faults.append(what)

    def block(self, number: int) -> bytes:
        if number >= self.blocks or (number + 1) * BLOCK_SIZE > len(self.image):
            raise SystemExit(f"mkdesktopfs: block {number} is outside the volume")
        return self.image[number * BLOCK_SIZE : (number + 1) * BLOCK_SIZE]

    def newest(self) -> tuple[int, bytes, int, int, int]:
        """The highest generation whose checksum validates, which is what a mount takes."""
        best = None
        for slot in range(self.checkpoint_count):
            data = self.block(self.checkpoint_first + slot)
            generation, digest, next_object, used = CHECKPOINT.unpack_from(data, 0)
            if generation == 0:
                continue

            bare = bytearray(data)
            bare[CHECKPOINT_CHECKSUM_OFFSET : CHECKPOINT_CHECKSUM_OFFSET + 8] = bytes(8)
            if checksum(bytes(bare)) != digest:
                self.notes.append(
                    f"checkpoint slot {slot} claims generation {generation} and does not match "
                    f"its checksum; the volume falls back past it"
                )
                continue

            table = data[CHECKPOINT_TABLE_OFFSET : CHECKPOINT_TABLE_OFFSET + OBJECT_HEADER_SIZE]
            (snapshots, _) = CHECKPOINT_TAIL.unpack_from(data, CHECKPOINT_TABLE_OFFSET + OBJECT_HEADER_SIZE)
            if best is None or generation > best[0]:
                best = (generation, table, next_object, used, snapshots)

        if best is None:
            raise SystemExit("mkdesktopfs: no checkpoint on this volume is readable")

        return best

    def walk(self, header: bytes, seen: set[int] | None = None) -> list[int]:
        """Every data block of an object, in order, checking every pointer on the way down."""
        (_, flags, levels, size, _, _, block, digest, stored, _) = OBJECT_HEADER.unpack(header)

        # What the tree holds, which for a compressed object is the stream and not the file.
        held = stored if flags & FLAG_COMPRESSED else size
        count = (held + BLOCK_SIZE - 1) // BLOCK_SIZE
        if count == 0:
            return []

        pointers = [(block, digest)]
        for _ in range(levels):
            below: list[tuple[int, int]] = []
            for node_block, node_digest in pointers:
                if node_block == 0:
                    below.extend([(0, 0)] * FANOUT)
                    continue
                data = self.block(node_block)
                if checksum(data) != node_digest:
                    self.complain(f"node block {node_block} does not match its pointer")
                if seen is not None:
                    seen.add(node_block)
                below.extend(POINTER.unpack_from(data, slot * POINTER.size) for slot in range(FANOUT))
            pointers = below

        pointers = pointers[:count]
        for data_block, data_digest in pointers:
            if data_block == 0:
                continue
            if checksum(self.block(data_block)) != data_digest:
                self.complain(f"data block {data_block} does not match its pointer")
            if seen is not None:
                seen.add(data_block)

        return [pointer[0] for pointer in pointers]

    def read(self, header: bytes, seen: set[int] | None = None) -> bytes:
        (_, flags, _, size, _, _, _, _, stored, _) = OBJECT_HEADER.unpack(header)
        data = b"".join(self.block(number) if number else bytes(BLOCK_SIZE) for number in self.walk(header, seen))

        # Nothing here expands a compressed object: the checker's business is that the blocks are
        # where they say they are, and what they hold is the running system's to make sense of.
        return data[: stored if flags & FLAG_COMPRESSED else size]

    def header(self, number: int) -> bytes:
        at = number * OBJECT_HEADER_SIZE
        if at + OBJECT_HEADER_SIZE > len(self.table_data):
            raise SystemExit(f"mkdesktopfs: object {number} is past the end of the object table")
        return self.table_data[at : at + OBJECT_HEADER_SIZE]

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

    def snapshots(self) -> list[tuple[str, int, bytes]]:
        """What the volume has been kept as: a name, a generation, and the root it names."""
        if not self.snapshot_table:
            return []

        data = self.read(self.header(self.snapshot_table))
        found = []

        for at in range(0, len(data) - SNAPSHOT_RECORD_SIZE + 1, SNAPSHOT_RECORD_SIZE):
            record = data[at : at + SNAPSHOT_RECORD_SIZE]
            generation, _ = SNAPSHOT_HEAD.unpack_from(record, 0)
            if not generation:
                continue

            length = int.from_bytes(record[SNAPSHOT_NAME_LENGTH_OFFSET : SNAPSHOT_NAME_LENGTH_OFFSET + 2], "little")
            name = record[SNAPSHOT_NAME_OFFSET : SNAPSHOT_NAME_OFFSET + length]
            table = record[SNAPSHOT_TABLE_OFFSET : SNAPSHOT_TABLE_OFFSET + OBJECT_HEADER_SIZE]
            found.append((name.decode(errors="replace"), generation, table))

        return found

    def reachable(self, table: bytes, seen: set[int]) -> None:
        """Everything one root can reach: its object table, every object in it, and their trees."""
        table_data = self.read(table, seen)

        for number in range(len(table_data) // OBJECT_HEADER_SIZE):
            at = number * OBJECT_HEADER_SIZE
            header = table_data[at : at + OBJECT_HEADER_SIZE]
            (kind, _, _, _, _, _, _, _, _, _) = OBJECT_HEADER.unpack(header)
            if kind == TYPE_NONE:
                continue

            self.walk(header, seen)

    def check(self) -> list[str]:
        """Validate reachable objects and compare their blocks with the allocation bitmap."""
        seen: set[int] = set(range(FIRST_FREE_BLOCK))
        self.walk(self.table, seen)

        if self.snapshot_table:
            self.walk(self.header(self.snapshot_table), seen)

        # Every object a name reaches, so that one no name reaches can be told apart below. The
        # three at the bottom belong to the volume rather than to a directory in it.
        named: set[int] = {OBJECT_FREE_MAP, OBJECT_ROOT}
        if self.snapshot_table:
            named.add(self.snapshot_table)

        def descend(number: int, path: str, depth: int) -> None:
            if depth > 64:
                self.complain(f"{path} is nested deeper than this will follow")
                return

            # Two names in one directory that differ only in case. The runtime matches names case
            # insensitively, so the second is unreachable: every lookup answers with the first
            # record that folds to what was asked for. See user-include/filesystem/entry.h.
            spelled: dict[str, str] = {}

            for name, obj, kind, _ in self.entries(number, seen):
                named.add(obj)
                already = spelled.setdefault(fold(name), name)
                if already != name:
                    self.complain(f"{path}/{name} and {path}/{already} differ only in case")

                if obj >= self.next_object:
                    self.complain(f"{path}/{name} names object {obj}, past the last one")
                    continue

                (recorded, _, _, _, _, _, _, _, _, _) = OBJECT_HEADER.unpack(self.header(obj))
                if recorded != kind:
                    self.complain(f"{path}/{name} is type {kind} in its directory and {recorded} in its header")

                if kind == TYPE_DIRECTORY:
                    descend(obj, f"{path}/{name}", depth + 1)
                else:
                    self.walk(self.header(obj), seen)

        descend(OBJECT_ROOT, "", 0)
        self.walk(self.header(OBJECT_FREE_MAP), seen)

        # An object with a type that no name reaches. Its blocks stay allocated and its number
        # stays out of the free list, so it holds the object table at its length for ever. The
        # shape an interrupted write leaves behind.
        for number in range(len(self.table_data) // OBJECT_HEADER_SIZE):
            at = number * OBJECT_HEADER_SIZE
            (kind, _, _, _, _, _, _, _, _, _) = OBJECT_HEADER.unpack(self.table_data[at : at + OBJECT_HEADER_SIZE])
            if (kind != TYPE_NONE) and (number not in named):
                self.complain(f"object {number} is type {kind} and no name reaches it")

        # What only a kept root reaches, counted apart from what the newest checkpoint reaches.
        # The two are both marked used and are not the same thing: one is what a snapshot is
        # holding on to, and the rest is what no root reaches and a sweep has yet to take back.
        current = set(seen)
        for name, generation, table in self.snapshots():
            del name, generation
            self.reachable(table, seen)

        retained = seen - current

        recorded = self.read(self.header(OBJECT_FREE_MAP))

        # Check the volume digest. It detects changed content but is not authenticated:
        # someone who can replace the image can also replace its digest.
        if self.sealed and len(recorded) >= (self.blocks + 7) // 8:
            computed = seal(self.image, self.blocks, lambda block: recorded[block // 8] & (1 << (block % 8)))

            if computed != self.sealed:
                self.complain("the volume does not match the digest it was sealed with")
        expected = (self.blocks + 7) // 8
        if len(recorded) != expected:
            self.complain(f"the free map is {len(recorded)} bytes and the volume needs {expected}")
        else:
            claimed = {block for block in range(self.blocks) if recorded[block // 8] & (1 << (block % 8))}
            # Reachable blocks marked free could be reallocated over live data.
            for block in sorted(seen - claimed)[:8]:
                self.complain(f"block {block} is referred to and the free map calls it free")

            # Allocated but unreachable blocks waste space. With snapshots, reclamation
            # is deferred until the mark-and-sweep performed by forget.
            spare = sorted(claimed - seen)
            if spare and not self.snapshots():
                for block in spare[:8]:
                    self.complain(f"block {block} is marked in use and nothing refers to it")
            elif spare:
                # Said apart from `retained` above, because a reader who sees one number for both
                # cannot tell a volume keeping a root from one whose frees are all still waiting.
                self.notes.append(
                    f"{len(retained)} block(s) are reached only by a kept root, and {len(spare)} "
                    f"more are reached by nothing and wait for a sweep"
                )

        if self.blocks_used != len(seen):
            message = f"the checkpoint says {self.blocks_used} blocks are used and {len(seen)} are reachable"
            if self.snapshots():
                self.notes.append(message)
            else:
                self.complain(message)

        return self.faults

    def show(self) -> None:
        print(f"{self.label or '(no label)'}  {self.uuid}  {self.blocks} blocks of {BLOCK_SIZE}")
        print(f"generation {self.generation}, {self.blocks_used} blocks used, {self.next_object - 1} objects")

        for name, generation, table in self.snapshots():
            (_, _, _, size, _, _, _, _, _, _) = OBJECT_HEADER.unpack(table)
            print(f'  kept as "{name}" at generation {generation}, {size // OBJECT_HEADER_SIZE} objects')

        def descend(number: int, indent: str) -> None:
            for name, obj, kind, flags in self.entries(number):
                (_, _, _, size, _, _, _, _, _, _) = OBJECT_HEADER.unpack(self.header(obj))
                mark = "/" if kind == TYPE_DIRECTORY else ("@" if kind == TYPE_SYMLINK else "")
                star = "*" if flags & FLAG_EXECUTABLE else ""
                print(f"{indent}{name}{mark}{star}  {size}  #{obj}")
                if kind == TYPE_DIRECTORY:
                    descend(obj, indent + "  ")

        descend(OBJECT_ROOT, "  ")


def fixture(sectors: int) -> bytes:
    return b"".join(sector(number) for number in range(sectors))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", help="image to produce")
    parser.add_argument("--check", metavar="IMAGE", help="verify an image instead of writing one")
    parser.add_argument("--list", metavar="IMAGE", help="print an image's tree instead of writing one")
    parser.add_argument(
        "--offset",
        type=int,
        default=None,
        metavar="BYTES",
        help="where the volume begins in what --check or --list was given, for looking inside a"
        " disk rather than at a volume of its own",
    )
    parser.add_argument("--size", type=int, default=DEFAULT_SIZE, help="image size in bytes (default: %(default)d)")
    parser.add_argument(
        "--seal",
        action="store_true",
        help="record a SHA-256 of the volume in its superblock. A sealed volume may not be written"
        " to -- a digest of a volume that then changed would be a digest of nothing",
    )
    parser.add_argument(
        "--compress",
        action="store_true",
        help="store files compressed. Only worth it for a volume that is read far more often than"
        " it is built, which is what an install is",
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
        help="the volume's stable identity, which is what Boot.json names (default: %(default)s)",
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
        help="the same, marked executable",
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

    if options.check or options.list:
        name = options.check or options.list
        with open(name, "rb") as handle:
            data = handle.read()

        # Where the caller said, or -- for a disk this wrote itself, which has one volume at a
        # known place -- where that one is. Being told beats guessing when the disk holds several.
        if options.offset is not None:
            data = data[options.offset :]
        elif data[:8] != MAGIC and len(data) > DEFAULT_PARTITION_OFFSET:
            data = data[DEFAULT_PARTITION_OFFSET:]

        volume = Volume(data)

        if options.list:
            volume.show()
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
        print(f"{name}: {volume.blocks_used} of {volume.blocks} blocks, generation {volume.generation}{held}, sound")
        return 0

    if not options.output:
        sys.stderr.write("mkdesktopfs: --output, --check or --list is required\n")
        return 1

    try:
        identity = uuidlib.UUID(options.uuid)
    except ValueError:
        sys.stderr.write(f"mkdesktopfs: {options.uuid} is not a UUID\n")
        return 1

    if options.size % BLOCK_SIZE or options.size < BLOCK_SIZE * (FIRST_FREE_BLOCK + 4):
        sys.stderr.write(
            f"mkdesktopfs: the image must be a whole number of {BLOCK_SIZE}-byte blocks, and hold a volume\n"
        )
        return 1

    when = int(os.environ.get("SOURCE_DATE_EPOCH", FIXED_TIMESTAMP))
    root = Entry(TYPE_DIRECTORY)

    named: list[tuple[str, Entry]] = []

    plain = [(path, source, False) for path, source in options.entry]
    marked = [(path, source, True) for path, source in options.executable]

    for image_path, source, executable in plain + marked:
        if not os.path.isfile(source):
            sys.stderr.write(f"mkdesktopfs: missing input: {source}\n")
            return 1
        entry = Entry(TYPE_FILE, executable=executable)
        with open(source, "rb") as handle:
            entry.data = handle.read()
        named.append((image_path, entry))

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
        if error := place(root, image_path, entry):
            sys.stderr.write(f"mkdesktopfs: {error}\n")
            return 1

    blocks = options.size // BLOCK_SIZE

    # Twice, for the reason Builder gives: the free map describes the volume it is part of.
    _, occupancy = build(blocks, root, options.label, identity, when, None, options.seal, options.compress)
    image, settled = build(blocks, root, options.label, identity, when, occupancy, options.seal, options.compress)
    if settled != occupancy:
        sys.stderr.write("mkdesktopfs: the layout did not settle, which is a bug in this tool\n")
        return 1

    directory = os.path.dirname(options.output)
    if directory:
        os.makedirs(directory, exist_ok=True)

    with open(options.output, "wb") as handle:
        # A bare volume, or a disk with the volume as its one partition. The volume's own block
        # numbers are relative to where it begins either way, which is what the partition layer
        # makes true: whatever reads a file system off a volume reads one off a whole disk
        # unchanged, except in where block zero is.
        if options.partition_offset is not None:
            handle.write(
                master_boot_record(
                    options.partition_offset // SECTOR,
                    options.size // SECTOR,
                    PARTITION_TYPE_DESKTOPFS,
                    bootable=False,
                )
            )
            handle.truncate(options.partition_offset)
            handle.seek(options.partition_offset)

        handle.write(image)

    return 0


if __name__ == "__main__":
    sys.exit(main())
