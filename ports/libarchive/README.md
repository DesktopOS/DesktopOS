# libarchive

DesktopOS builds the unmodified [libarchive source](../../external/libarchive), pinned to release
3.8.11 (`03036ffa409a2aa1c5bbad35be2202641a040fda`), into `/Desktop/Libraries/libarchive.so` in test
and production system images. It reads and writes tar, cpio, Zip, 7-Zip, ISO 9660, XAR, ar, WARC and
shar archives, and reads RAR, RAR 5, CAB and LHA too, in gzip, bzip2, xz, LZMA, lzip, Zstandard and
compress streams, over [zlib](../zlib), [bzip2](../bzip2/README.md), [liblzma](../xz/README.md),
[zstd](../zstd/README.md) and [Expat](../expat/README.md), which it links. It uses mlibc in
`libbase.so` and loads from the system volume.

[The port build](meson.build) compiles the sources upstream's CMake build names for a POSIX system,
with BLAKE2s, which RAR 5 checks with, from its own copy. What upstream's build would find is written
down in [config.h](config.h), started from upstream's `contrib/android/config/linux_host.h`:

- mlibc's POSIX functions and headers, without extended attributes, ACLs, file flags or Linux's own
  headers, which mlibc has none of, so extracting to disk restores none of them.
- No iconv: names in character sets other than UTF-8 are converted by libarchive's own code where it
  can.
- No cryptography: encrypted Zip entries cannot be read, and archives' digests are not checked.
- No LZ4, lzop or lrzip libraries: those filters run as external programs, which the system has none
  of, so archives in them do not open.

With `__LIBARCHIVE_ENABLE_VISIBILITY` the library exports its API and hides the rest. It is not in
[the SDK](../../library/sdk.md).

[Previewer](../../library/ui/files.md#archives) lists archives with it, and takes the pictures
documents kept as Zip archives carry out of them; the suite's `usePreviews` writes the archives and
documents it opens with it.

Upstream's [license](../../external/libarchive/COPYING) is installed as
`/Desktop/Licenses/libarchive`.
