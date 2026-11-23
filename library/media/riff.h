/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Codecs as Windows' video and sound headers name them
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <cstdint>
#include <media/streams.h>
#include <span>

// The headers AVI keeps for each stream, and Matroska for the tracks it carries as Video for
// Windows and the Audio Compression Manager did (V_MS/VFW/FOURCC and A_MS/ACM): a BITMAPINFOHEADER
// or a WAVEFORMATEX, then what the codec is configured with. See README.md#containers.
namespace desktop::media {

// The codec a BITMAPINFOHEADER's FourCC names, or kUnknown.
Codec codecOfFourcc(uint32_t fourcc);

// The codec a WAVEFORMATEX's format tag names, or kUnknown.
Codec codecOfWaveTag(uint16_t tag);

// Fills `track` from a BITMAPINFOHEADER and what follows it, or from a WAVEFORMATEX (or
// WAVEFORMATEXTENSIBLE) and what follows it: its codec, `tag`, size or rate and channels, bits,
// and `config`, the bytes after the header. False when `header` is too short to be one.
bool fromBitmapInfo(std::span<const uint8_t> header, Track &track);
bool fromWaveFormat(std::span<const uint8_t> header, Track &track);
} // namespace desktop::media
