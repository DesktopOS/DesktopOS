/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The media extensions a preview reads and decodes with
 *   Desktop Applications
 **********************************************************/
#include "extensions.h"
#include <base/registry.h>
#include <base/rpc/client.h>
#include <client.h>
#include <map>
#include <media.rpc.h>
#include <mutex>
#include <string>

namespace desktop::ui::files::previewer {
namespace {

// The Media service, reached the first time something is asked of it, and the extensions it
// gave, by their programs' paths, each started once for this process.
class Extensions {
public:
  std::shared_ptr<media::extension::Connection> connect(bool reading, std::string_view name) {
    std::lock_guard held(lock_);
    if (!reached_) {
      reached_ = true;
      // Only a preview of a film or recording is offered `media`, and its launcher may not have had
      // it to give; either way the engine's own readers and decoders are then all there are, and
      // the refusal is expected rather than the Loader's to log.
      auto opened = base::openService("media", "", true);
      if (opened.ok()) {
        transport_ = std::make_unique<base::rpc::Client>(opened.handles.service.take(),
                                                         rpc::MediaExtensions::kInterfaceId);
      }
    }
    if (!transport_ || name.empty()) {
      return nullptr;
    }
    rpc::MediaExtensions::Client service(*transport_);
    std::string program;
    base::Channel channel;
    if (reading) {
      auto request = service.readerRequest();
      request.setType(capnp::Text::Reader(name.data(), name.size()));
      auto answered = request.send().wait();
      if (!answered.ok()) {
        return nullptr;
      }
      program = answered.results().getProgram().cStr();
      channel = answered.handles.extension.take();
    } else {
      auto request = service.decoderRequest();
      request.setCodec(capnp::Text::Reader(name.data(), name.size()));
      auto answered = request.send().wait();
      if (!answered.ok()) {
        return nullptr;
      }
      program = answered.results().getProgram().cStr();
      channel = answered.handles.extension.take();
    }
    if (program.empty()) {
      return nullptr;
    }
    auto &connection = connections_[program];
    if (channel.valid()) {
      connection = std::make_shared<media::extension::Connection>(std::move(channel));
    }
    return connection;
  }

private:
  std::mutex lock_;
  bool reached_ = false;
  std::unique_ptr<base::rpc::Client> transport_;
  std::map<std::string, std::shared_ptr<media::extension::Connection>> connections_;
};

Extensions &extensions() {
  static Extensions made;
  return made;
}
} // namespace

std::unique_ptr<media::Container> openExtensionContainer(std::shared_ptr<media::Source> source,
                                                         std::string_view type) {
  auto connection = extensions().connect(true, type);
  return connection ? connection->open(std::move(source), type) : nullptr;
}

std::unique_ptr<media::VideoDecoder> openExtensionVideo(const media::Track &track,
                                                        unsigned threads) {
  auto connection = extensions().connect(false, media::manifestNameOf(track.codec));
  return connection ? connection->openVideo(track, threads) : nullptr;
}

std::unique_ptr<media::AudioDecoder> openExtensionAudio(const media::Track &track) {
  auto connection = extensions().connect(false, media::manifestNameOf(track.codec));
  return connection ? connection->openAudio(track) : nullptr;
}
} // namespace desktop::ui::files::previewer
