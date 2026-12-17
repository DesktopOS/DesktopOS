"""The cryptography the host tools share with the running system, over OpenSSL's libcrypto through ctypes.

desktopfs's cipher, AES-256-XTS with a block's number as its tweak (services/desktopfs/cipher.cpp), and what the
key area's slots use (services/lock/slots.cpp): Argon2id, HKDF-SHA256 and AES-256-GCM. OpenSSL 3.2 or later has
all of them; the build machine's comes from Homebrew on a Mac and from the system on Linux. DESKTOP_LIBCRYPTO names
another library."""

from __future__ import annotations

import ctypes
import ctypes.util
import os
import sys
from functools import cache

import hosttools

BLOCK_SIZE = 4096
XTS_KEY_SIZE = 64


class _Param(ctypes.Structure):
    """OSSL_PARAM, as openssl/core.h lays it out."""

    _fields_ = [
        ("key", ctypes.c_char_p),
        ("data_type", ctypes.c_uint),
        ("data", ctypes.c_void_p),
        ("data_size", ctypes.c_size_t),
        ("return_size", ctypes.c_size_t),
    ]


# openssl/core.h's OSSL_PARAM data types.
_INTEGER = 1
_UNSIGNED_INTEGER = 2
_UTF8_STRING = 4
_OCTET_STRING = 5


def _candidates() -> list[str]:
    if os.environ.get("DESKTOP_LIBCRYPTO"):
        return [os.environ["DESKTOP_LIBCRYPTO"]]
    if sys.platform == "darwin":
        # Never the system's unversioned libcrypto, which ends any process that loads it.
        return [
            "/opt/homebrew/opt/openssl/lib/libcrypto.dylib",
            "/usr/local/opt/openssl/lib/libcrypto.dylib",
        ]
    found = ctypes.util.find_library("crypto")
    return [found] if found else []


@cache
def _library() -> ctypes.CDLL:
    for path in _candidates():
        try:
            library = ctypes.CDLL(path)
        except OSError:
            continue
        if hasattr(library, "EVP_KDF_fetch") and hasattr(library, "EVP_EncryptInit_ex2"):
            _declare(library)
            return library
    raise RuntimeError(
        "encrypted desktopfs images need OpenSSL 3.2 or later's libcrypto "
        f"({hosttools.install('openssl', 'libssl-dev')}), or DESKTOP_LIBCRYPTO naming one"
    )


def available() -> bool:
    """Whether libcrypto could be loaded."""
    try:
        _library()
    except RuntimeError:
        return False
    return True


def _declare(library: ctypes.CDLL) -> None:
    pointer = ctypes.c_void_p
    for name, restype, argtypes in (
        ("EVP_CIPHER_fetch", pointer, [pointer, ctypes.c_char_p, ctypes.c_char_p]),
        ("EVP_CIPHER_free", None, [pointer]),
        ("EVP_CIPHER_CTX_new", pointer, []),
        ("EVP_CIPHER_CTX_free", None, [pointer]),
        ("EVP_EncryptInit_ex2", ctypes.c_int, [pointer, pointer, ctypes.c_char_p, ctypes.c_char_p, pointer]),
        ("EVP_DecryptInit_ex2", ctypes.c_int, [pointer, pointer, ctypes.c_char_p, ctypes.c_char_p, pointer]),
        (
            "EVP_EncryptUpdate",
            ctypes.c_int,
            [pointer, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int), ctypes.c_char_p, ctypes.c_int],
        ),
        (
            "EVP_DecryptUpdate",
            ctypes.c_int,
            [pointer, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int), ctypes.c_char_p, ctypes.c_int],
        ),
        ("EVP_EncryptFinal_ex", ctypes.c_int, [pointer, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int)]),
        ("EVP_DecryptFinal_ex", ctypes.c_int, [pointer, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int)]),
        ("EVP_CIPHER_CTX_get_params", ctypes.c_int, [pointer, ctypes.POINTER(_Param)]),
        ("EVP_CIPHER_CTX_set_params", ctypes.c_int, [pointer, ctypes.POINTER(_Param)]),
        ("EVP_KDF_fetch", pointer, [pointer, ctypes.c_char_p, ctypes.c_char_p]),
        ("EVP_KDF_free", None, [pointer]),
        ("EVP_KDF_CTX_new", pointer, [pointer]),
        ("EVP_KDF_CTX_free", None, [pointer]),
        ("EVP_KDF_derive", ctypes.c_int, [pointer, ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(_Param)]),
    ):
        function = getattr(library, name)
        function.restype = restype
        function.argtypes = argtypes


def _params(*entries: tuple[bytes, int, object]) -> tuple[ctypes.Array, list]:
    """An OSSL_PARAM array ending in an empty entry, and the buffers it points at, which must outlive it."""
    held: list = []
    array = (_Param * (len(entries) + 1))()
    for index, (key, kind, value) in enumerate(entries):
        if kind == _UNSIGNED_INTEGER:
            buffer = ctypes.c_uint32(value)  # type: ignore[arg-type]
            size = ctypes.sizeof(buffer)
        else:
            data = value if isinstance(value, bytes) else str(value).encode()
            buffer = ctypes.create_string_buffer(data, len(data))
            size = len(data)
        held.append(buffer)
        array[index] = _Param(key, kind, ctypes.cast(ctypes.pointer(buffer), ctypes.c_void_p), size, 0)
    return array, held


def _derive(algorithm: bytes, length: int, *entries: tuple[bytes, int, object]) -> bytes:
    library = _library()
    kdf = library.EVP_KDF_fetch(None, algorithm, None)
    context = library.EVP_KDF_CTX_new(kdf) if kdf else None
    library.EVP_KDF_free(kdf)
    if not context:
        raise RuntimeError(f"libcrypto has no {algorithm.decode()}")
    params, held = _params(*entries)
    out = ctypes.create_string_buffer(length)
    try:
        if library.EVP_KDF_derive(context, out, length, params) != 1:
            raise RuntimeError(f"{algorithm.decode()} failed")
    finally:
        library.EVP_KDF_CTX_free(context)
        del held
    return out.raw


def argon2id(password: bytes, salt: bytes, memory: int, passes: int, lanes: int, length: int = 32) -> bytes:
    """RFC 9106's Argon2id, `memory` in KB, on one thread, as slots.cpp runs it."""
    return _derive(
        b"ARGON2ID",
        length,
        (b"pass", _OCTET_STRING, password),
        (b"salt", _OCTET_STRING, salt),
        (b"iter", _UNSIGNED_INTEGER, passes),
        (b"threads", _UNSIGNED_INTEGER, 1),
        (b"lanes", _UNSIGNED_INTEGER, lanes),
        (b"memcost", _UNSIGNED_INTEGER, memory),
    )


def hkdf(key: bytes, salt: bytes, info: bytes, length: int = 32) -> bytes:
    """HKDF-SHA256, extracting with `salt` (none when empty) and expanding with `info`."""
    entries = [(b"digest", _UTF8_STRING, b"SHA256"), (b"key", _OCTET_STRING, key)]
    if salt:
        entries.append((b"salt", _OCTET_STRING, salt))
    entries.append((b"info", _OCTET_STRING, info))
    return _derive(b"HKDF", length, *entries)


def _cipher(name: bytes):
    library = _library()
    cipher = library.EVP_CIPHER_fetch(None, name, None)
    if not cipher:
        raise RuntimeError(f"libcrypto has no {name.decode()}")
    return cipher


def gcm_seal(key: bytes, nonce: bytes, aad: bytes, plain: bytes) -> tuple[bytes, bytes]:
    """AES-256-GCM: the ciphertext and the 16-byte tag."""
    library = _library()
    cipher = _cipher(b"AES-256-GCM")
    context = library.EVP_CIPHER_CTX_new()
    out = ctypes.create_string_buffer(len(plain) + 16)
    moved = ctypes.c_int(0)
    tag = ctypes.create_string_buffer(16)
    try:
        ok = (
            library.EVP_EncryptInit_ex2(context, cipher, key, nonce, None) == 1
            and library.EVP_EncryptUpdate(context, None, ctypes.byref(moved), aad, len(aad)) == 1
            and library.EVP_EncryptUpdate(context, out, ctypes.byref(moved), plain, len(plain)) == 1
            and library.EVP_EncryptFinal_ex(context, out, ctypes.byref(ctypes.c_int(0))) == 1
        )
        params, held = _params((b"tag", _OCTET_STRING, bytes(16)))
        ok = ok and library.EVP_CIPHER_CTX_get_params(context, params) == 1
        if not ok:
            raise RuntimeError("AES-256-GCM failed")
        ctypes.memmove(tag, held[0], 16)
    finally:
        library.EVP_CIPHER_CTX_free(context)
        library.EVP_CIPHER_free(cipher)
    return out.raw[: len(plain)], tag.raw


def gcm_open(key: bytes, nonce: bytes, aad: bytes, sealed: bytes, tag: bytes) -> bytes | None:
    """The plaintext, or None if the tag does not match."""
    library = _library()
    cipher = _cipher(b"AES-256-GCM")
    context = library.EVP_CIPHER_CTX_new()
    out = ctypes.create_string_buffer(len(sealed) + 16)
    moved = ctypes.c_int(0)
    params, held = _params((b"tag", _OCTET_STRING, tag))
    try:
        ok = (
            library.EVP_DecryptInit_ex2(context, cipher, key, nonce, None) == 1
            and library.EVP_DecryptUpdate(context, None, ctypes.byref(moved), aad, len(aad)) == 1
            and library.EVP_DecryptUpdate(context, out, ctypes.byref(moved), sealed, len(sealed)) == 1
            and library.EVP_CIPHER_CTX_set_params(context, params) == 1
            and library.EVP_DecryptFinal_ex(context, out, ctypes.byref(ctypes.c_int(0))) == 1
        )
    finally:
        library.EVP_CIPHER_CTX_free(context)
        library.EVP_CIPHER_free(cipher)
        del held
    return out.raw[: len(sealed)] if ok else None


class Xts:
    """AES-256-XTS under one 64-byte key, a desktopfs block at a time with its number as the tweak."""

    def __init__(self, key: bytes) -> None:
        if len(key) != XTS_KEY_SIZE:
            raise ValueError("an XTS key is 64 bytes")
        self._library = _library()
        self._cipher = _cipher(b"AES-256-XTS")
        self._key = key
        self._context = self._library.EVP_CIPHER_CTX_new()
        self._out = ctypes.create_string_buffer(BLOCK_SIZE)

    def __del__(self) -> None:
        if getattr(self, "_context", None):
            self._library.EVP_CIPHER_CTX_free(self._context)
            self._library.EVP_CIPHER_free(self._cipher)

    def _run(self, block: int, data: bytes, encrypting: bool) -> bytes:
        if len(data) != BLOCK_SIZE:
            raise ValueError("XTS here encrypts whole blocks")
        tweak = block.to_bytes(16, "little")
        moved = ctypes.c_int(0)
        library = self._library
        initialize = library.EVP_EncryptInit_ex2 if encrypting else library.EVP_DecryptInit_ex2
        update = library.EVP_EncryptUpdate if encrypting else library.EVP_DecryptUpdate
        if (
            initialize(self._context, self._cipher, self._key, tweak, None) != 1
            or update(self._context, self._out, ctypes.byref(moved), data, BLOCK_SIZE) != 1
            or moved.value != BLOCK_SIZE
        ):
            raise RuntimeError("AES-256-XTS failed")
        return self._out.raw

    def encrypt(self, block: int, data: bytes) -> bytes:
        return self._run(block, data, True)

    def decrypt(self, block: int, data: bytes) -> bytes:
        return self._run(block, data, False)
