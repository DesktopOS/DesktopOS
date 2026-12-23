# FDK AAC

DesktopOS builds the unmodified [fdk-aac source](../../external/fdk-aac), the standalone release of
Fraunhofer's AAC codec from Android, pinned to release 3.0.0
(`a68a51aa45d86a43c7b228e3d45624af09dcdd8d`), into `/Desktop/Libraries/libfdk-aac.so` in test and
production system images. The [media engine](../../library/media/README.md) decodes AAC with it:
AAC-LC, HE-AAC with SBR and parametric stereo, and the other profiles the library decodes, from
MP4 files and ADTS streams. The [Bluetooth driver](../../drivers/bluetooth.md#audio-devices)
encodes AAC-LC with it for headphones.

[The port build](meson.build) compiles the sources upstream's CMake build names for `libfdk-aac`:
the AAC decoder and encoder, SBR, MPEG Surround, USAC's arithmetic coding, DRC, the transport layer,
PCM handling, and the FDK and system libraries under them. The separate xHE-AAC encoder library is
not built. The library exports every external name, as upstream's builds do.

The SDK does not export it.

## License

The library is under Fraunhofer's own license, the
[Software License for The Fraunhofer FDK AAC Codec Library for Android](../../external/fdk-aac/NOTICE),
installed as `/Desktop/Licenses/fdk-aac`. It is not the GPL and not the LGPL, and permits
redistribution in source and binary form, with these conditions among others:

- A binary copy carries the license's complete text, and its recipients are offered the library's
  complete source code, free of charge. The system builds the source unmodified, at the commit
  this repository pins.
- A modified copy says so, with the date, and is called a third-party modified version.
- It grants no patent license; AAC's patents are licensed separately, and the library may be used
  only as appropriate patent licenses allow. The decision to build patented codecs is recorded in
  [library/media-proposal.md](../../library/media-proposal.md#decisions).
