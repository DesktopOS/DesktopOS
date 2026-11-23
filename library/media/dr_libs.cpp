/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   dr_libs' decoders, compiled once
 *   Desktop Libraries
 **********************************************************/
// The single-file decoders of dr_libs (external/dr_libs) the engine decodes FLAC and MPEG audio in
// containers with (sounds.cpp), and Previewer reads FLAC, MP3 and WAVE files with: their
// implementations, compiled here once for both, without stdio, since every reader gives them memory
// or callbacks of its own.
#define DR_WAV_IMPLEMENTATION
#define DR_FLAC_IMPLEMENTATION
#define DR_MP3_IMPLEMENTATION
#define DR_WAV_NO_STDIO
#define DR_FLAC_NO_STDIO
#define DR_MP3_NO_STDIO
#include <dr_flac.h>
#include <dr_mp3.h>
#include <dr_wav.h>
