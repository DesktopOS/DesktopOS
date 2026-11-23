/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Previewer's end of the media extension protocol
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <base/channel.h>
#include <desktop/export.h>
#include <media/streams.h>
#include <memory>
#include <string_view>

namespace desktop::base::rpc {
class Client;
}

// What an extension reads and decodes, as the engine's own interfaces, so that Previewer plays it
// as it plays what the engine does. See library/media/extensions.md#the-protocol.
namespace desktop::media::extension {

// One extension's process, on the channel the Media service gave for it. Calls go out from
// whichever threads use what it gives, each waiting on its own thread for its answer; the
// containers, cursors and decoders it gives hold it. When the extension ends, what it gave fails
// as the engine's own readers and decoders fail: no more packets, pictures or samples.
class Export Connection : public std::enable_shared_from_this<Connection> {
public:
  explicit Connection(base::Channel channel);
  ~Connection();
  Connection(const Connection &) = delete;
  Connection &operator=(const Connection &) = delete;

  // A reader of the container `source` holds, of `type`, or null where the extension reads none.
  // The extension reads `source` through a thread of this process's, which lasts as long as the
  // container.
  std::unique_ptr<Container> open(std::shared_ptr<Source> source, std::string_view type);
  std::unique_ptr<VideoDecoder> openVideo(const Track &track, unsigned threads);
  std::unique_ptr<AudioDecoder> openAudio(const Track &track);

  base::rpc::Client &transport() { return *transport_; }

private:
  std::unique_ptr<base::rpc::Client> transport_;
};
} // namespace desktop::media::extension
