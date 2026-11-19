/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The containers the media engine reads
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <media/media.h>

namespace desktop::media {

// MP4 and QuickTime; see mp4.cpp.
bool isMp4(std::span<const uint8_t> head);
std::unique_ptr<Container> openMp4(std::shared_ptr<Source> source);

// Matroska and WebM; see matroska.cpp.
bool isMatroska(std::span<const uint8_t> head);
std::unique_ptr<Container> openMatroska(std::shared_ptr<Source> source);

// AAC in ADTS frames; see adts.cpp.
bool isAdts(std::span<const uint8_t> head);
std::unique_ptr<Container> openAdts(std::shared_ptr<Source> source);
} // namespace desktop::media
