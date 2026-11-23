/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Media extensions: what a bundle reading or decoding media provides
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <media/streams.h>
#include <memory>
#include <string_view>

// A media extension is a bundle in /User/Apps whose program reads containers or decodes codecs the
// system names but does not read or decode itself, for Previewer, which plays what files hold. Its
// manifest's `media` section says which (library/media/extensions.md). The Media service starts it,
// restricted to nothing but the channel it serves, for each Previewer that needs it, and
// libmediaextension speaks to Previewer for it: the program implements a Provider and calls
// serve().
namespace desktop::media::extension {

// What the extension provides. Each answers null for what it does not read or decode, as the
// engine's own media::open, media::openVideo and media::openAudio do, and what each gives follows
// <media/streams.h>: a reader's tracks configured as MP4 and Matroska configure them, and a
// decoder's pictures and samples in its layouts. Each object an extension gives is used on a thread
// of its own, one call at a time, and objects of one Provider on several threads at once. A cursor
// is released before its container.
class Provider {
public:
  virtual ~Provider() = default;

  // A reader of the container `source` holds, `type` being the media type media::identify named,
  // one of kContainerTypes the manifest says it reads.
  virtual std::unique_ptr<Container> open(std::shared_ptr<Source> source, std::string_view type) {
    (void)source;
    (void)type;
    return nullptr;
  }

  // A decoder of `track`'s pictures, decoding with up to `threads` threads.
  virtual std::unique_ptr<VideoDecoder> openVideo(const Track &track, unsigned threads) {
    (void)track;
    (void)threads;
    return nullptr;
  }

  // A decoder of `track`'s sound, which says its rate, channels and delay once opened.
  virtual std::unique_ptr<AudioDecoder> openAudio(const Track &track) {
    (void)track;
    return nullptr;
  }
};

// Where the Media service gives an extension the channel serve() serves.
inline constexpr uint32_t kExtensionStartupHandle = 1;

// Serves Previewer for `provider` on the channel the Media service started this program with, until
// Previewer closes it. Answers what main() should return: 0 when it closed, and 2 when the program
// was not started as an extension.
Export int serve(Provider &provider);
} // namespace desktop::media::extension
