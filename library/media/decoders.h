/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The video decoders, each compiled against its own library
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <media/media.h>

namespace desktop::media {

// H.264 through libavc and HEVC through libhevc, each in a file of its own since the two
// libraries' headers define the same structures differently; see avc.cpp and hevc.cpp.
std::unique_ptr<VideoDecoder> openH264(const Track &track, unsigned threads);
std::unique_ptr<VideoDecoder> openHevc(const Track &track, unsigned threads);

// VP8 and VP9 through libvpx; see vpx.cpp.
std::unique_ptr<VideoDecoder> openVpx(const Track &track, unsigned threads);

// PCM, MPEG audio, FLAC and Apple Lossless, through small decoders: dr_libs' and Apple's; see
// sounds.cpp.
std::unique_ptr<AudioDecoder> openSmallAudio(const Track &track);
} // namespace desktop::media
