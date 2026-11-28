#!/usr/bin/env python3
"""The slots of an encrypted desktopfs volume's key area, as services/lock/slots.cpp writes and reads them.

A version, then records, each a kind, a length and its bytes, little-endian. A password slot and a recovery slot wrap
a random 256-bit wrapping key, and a volume slot for each key generation wraps the volume's 512-bit XTS key under it,
every one with AES-256-GCM and its record's other fields as associated data. A password slot sealed to a machine's TPM
needs that TPM, so only its recovery key opens it here. See services/storage.md#the-key-area."""

from __future__ import annotations

import os
import struct
from typing import NamedTuple

import crypto

VERSION = 1
PASSWORD = 1
RECOVERY = 2
VOLUME = 3
SEALED_PASSWORD = 4

WRAPPING_KEY_SIZE = 32
VOLUME_KEY_SIZE = 64
RECOVERY_KEY_SIZE = 16
SALT_SIZE = 16
NONCE_SIZE = 12
TAG_SIZE = 16

PASSWORD_INFO = b"desktop password slot"
RECOVERY_INFO = b"desktop recovery slot"
VOLUME_INFO = b"desktop volume key"

# Argon2id's parameters, memory in KiB, and the bounds a reader holds a slot's to.
MEMORY = 256 * 1024
PASSES = 3
LANES = 4
MOST_MEMORY = 1024 * 1024
MOST_PASSES = 16
MOST_LANES = 16


class Stretch(NamedTuple):
    memory: int = MEMORY
    passes: int = PASSES
    lanes: int = LANES


class Refused(Exception):
    """The password or recovery key does not open the slot, or the slot was changed."""


def _record(kind: int, prefix: bytes, wrapping: bytes, key: bytes) -> bytes:
    length = len(prefix) + NONCE_SIZE + len(key) + TAG_SIZE
    nonce = os.urandom(NONCE_SIZE)
    aad = struct.pack("<HH", kind, length) + prefix
    sealed, tag = crypto.gcm_seal(wrapping, nonce, aad, key)
    return struct.pack("<HH", kind, length) + prefix + nonce + sealed + tag


def _open(kind: int, record: bytes, before: int, wrapping: bytes, size: int) -> bytes | None:
    if len(record) != before + NONCE_SIZE + size + TAG_SIZE:
        return None
    nonce = record[before : before + NONCE_SIZE]
    sealed = record[before + NONCE_SIZE : before + NONCE_SIZE + size]
    tag = record[before + NONCE_SIZE + size :]
    return crypto.gcm_open(wrapping, nonce, struct.pack("<HH", kind, len(record)) + record[:before], sealed, tag)


def records(area: bytes) -> list[tuple[int, bytes]]:
    """Each record's kind and bytes. ValueError for a payload this does not read."""
    if len(area) < 4 or struct.unpack_from("<I", area)[0] != VERSION:
        raise ValueError("the key area is not a version this reads")
    found = []
    at = 4
    while at < len(area):
        if at + 4 > len(area):
            raise ValueError("the key area ends inside a record")
        kind, length = struct.unpack_from("<HH", area, at)
        at += 4
        if at + length > len(area):
            raise ValueError("the key area ends inside a record")
        found.append((kind, area[at : at + length]))
        at += length
    return found


def recovery_text(key: bytes) -> str:
    """Eight groups of four hexadecimal digits."""
    digits = key.hex()
    return "-".join(digits[at : at + 4] for at in range(0, len(digits), 4))


def parse_recovery(text: str) -> bytes:
    """A recovery key as typed, with any case and any dashes and spaces. ValueError for one that is not."""
    digits = "".join(character for character in text if character not in "- ")
    if len(digits) != 2 * RECOVERY_KEY_SIZE:
        raise ValueError("a recovery key is 32 hexadecimal digits")
    return bytes.fromhex(digits)


DEFAULT_STRETCH = Stretch()


def make(password: str, generation: int = 1, stretch: Stretch = DEFAULT_STRETCH) -> tuple[bytes, bytes, str]:
    """A key area for a volume newly encrypted as `generation`: the payload, the volume's key and the recovery key."""
    if not password or not generation:
        raise ValueError("a key area needs a password and a nonzero generation")
    wrapping = os.urandom(WRAPPING_KEY_SIZE)
    recovery = os.urandom(RECOVERY_KEY_SIZE)
    volume = os.urandom(VOLUME_KEY_SIZE)
    area = struct.pack("<I", VERSION)

    salt = os.urandom(SALT_SIZE)
    stretched = crypto.argon2id(password.encode(), salt, stretch.memory, stretch.passes, stretch.lanes)
    key = crypto.hkdf(stretched, b"", PASSWORD_INFO)
    area += _record(PASSWORD, salt + struct.pack("<III", *stretch), key, wrapping)

    salt = os.urandom(SALT_SIZE)
    area += _record(RECOVERY, salt, crypto.hkdf(recovery, salt, RECOVERY_INFO), wrapping)

    salt = os.urandom(SALT_SIZE)
    area += _record(VOLUME, struct.pack("<HH", generation, 0) + salt, crypto.hkdf(wrapping, salt, VOLUME_INFO), volume)
    return area, volume, recovery_text(recovery)


def _volumes(found: list[tuple[int, bytes]], wrapping: bytes) -> list[tuple[int, bytes]]:
    keys = []
    for kind, record in found:
        if kind != VOLUME:
            continue
        (generation,) = struct.unpack_from("<H", record)
        salt = record[4 : 4 + SALT_SIZE]
        key = _open(VOLUME, record, 4 + SALT_SIZE, crypto.hkdf(wrapping, salt, VOLUME_INFO), VOLUME_KEY_SIZE)
        if not generation or key is None:
            raise ValueError("a volume key in the key area does not unwrap")
        keys.append((generation, key))
    if not keys:
        raise ValueError("the key area holds no volume key")
    return sorted(keys)


def open_with_password(area: bytes, password: str) -> list[tuple[int, bytes]]:
    """Each volume key and its generation, oldest first. Refused for a wrong password, ValueError for a bad area."""
    found = records(area)
    if any(kind == SEALED_PASSWORD for kind, _ in found):
        raise ValueError("the password slot is sealed to a machine's TPM; give the recovery key instead")
    slot = next((record for kind, record in found if kind == PASSWORD), None)
    if slot is None or len(slot) != SALT_SIZE + 12 + NONCE_SIZE + WRAPPING_KEY_SIZE + TAG_SIZE:
        raise ValueError("the key area has no password slot this reads")
    stretch = Stretch(*struct.unpack_from("<III", slot, SALT_SIZE))
    if not (
        1 <= stretch.passes <= MOST_PASSES
        and 1 <= stretch.lanes <= MOST_LANES
        and 8 * stretch.lanes <= stretch.memory <= MOST_MEMORY
    ):
        raise ValueError("the password slot's Argon2id parameters are out of bounds")
    stretched = crypto.argon2id(password.encode(), slot[:SALT_SIZE], stretch.memory, stretch.passes, stretch.lanes)
    wrapping = _open(PASSWORD, slot, SALT_SIZE + 12, crypto.hkdf(stretched, b"", PASSWORD_INFO), WRAPPING_KEY_SIZE)
    if wrapping is None:
        raise Refused("that password does not unlock the volume")
    return _volumes(found, wrapping)


def open_with_recovery(area: bytes, recovery: str) -> list[tuple[int, bytes]]:
    """As open_with_password, with the recovery key."""
    found = records(area)
    slot = next((record for kind, record in found if kind == RECOVERY), None)
    if slot is None or len(slot) != SALT_SIZE + NONCE_SIZE + WRAPPING_KEY_SIZE + TAG_SIZE:
        raise ValueError("the key area has no recovery slot this reads")
    try:
        key = parse_recovery(recovery)
    except ValueError:
        raise Refused("that is not a recovery key") from None
    wrapping = _open(RECOVERY, slot, SALT_SIZE, crypto.hkdf(key, slot[:SALT_SIZE], RECOVERY_INFO), WRAPPING_KEY_SIZE)
    if wrapping is None:
        raise Refused("that recovery key does not unlock the volume")
    return _volumes(found, wrapping)
