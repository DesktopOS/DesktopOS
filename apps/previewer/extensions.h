/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The media extensions a preview reads and decodes with
 *   Desktop Applications
 **********************************************************/
#pragma once
#include <media/streams.h>
#include <memory>
#include <string_view>

// What a media extension reads or decodes where the engine does not, through the Media service
// (services/media.md), for a preview of a film or recording, whose launcher may pass `media` on to
// Previewer. Each answers null where no extension does, or Previewer was not given `media`. The
// first ask reaches the service, and each extension is one process for the life of this one,
// whatever is opened from it. See library/media/extensions.md.
namespace desktop::ui::files::previewer {

// A reader of the container `source` holds, of the type media::identify named.
std::unique_ptr<media::Container> openExtensionContainer(std::shared_ptr<media::Source> source,
                                                         std::string_view type);

std::unique_ptr<media::VideoDecoder> openExtensionVideo(const media::Track &track,
                                                        unsigned threads);
std::unique_ptr<media::AudioDecoder> openExtensionAudio(const media::Track &track);
} // namespace desktop::ui::files::previewer
