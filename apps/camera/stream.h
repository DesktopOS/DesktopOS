/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A connection to the camera service
 *   Desktop Camera Application
 **********************************************************/
#pragma once
#include "format.h"
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <cameras.capnp.h>
#include <cameras.rpc.h>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

// The camera service (services/cameras/cameras.capnp) as plain values, for the Camera application
// and `cam`.
namespace desktop::camera {

struct Camera {
  std::string identity;
  std::string name;
  bool infrared = false;
  std::vector<Format> formats;

  bool operator==(const Camera &other) const { return identity == other.identity; }
};

struct Picture {
  std::span<const uint8_t> bytes;
  // When it began to arrive, in microseconds on the monotonic clock, and its number of all the
  // camera sent.
  uint64_t time = 0;
  uint64_t sequence = 0;
};

class Stream {
public:
  explicit Stream(base::Executor &executor) : executor_(executor) {}
  ~Stream();
  Stream(const Stream &) = delete;
  Stream &operator=(const Stream &) = delete;

  base::Async<SystemCallError> open();
  bool lost() const;

  // Ends every call made here.
  void close();

  // The cameras, once they differ from `generation`, which is brought up to date; zero reads now.
  base::Async<SystemCallError> list(uint32_t &generation, std::vector<Camera> &cameras);

  // Starts `camera`. Another program may have it in another format, so format() says which it is.
  base::Async<SystemCallError> start(const Camera &camera, size_t format);
  const Format &format() const { return format_; }

  // Waits for a picture, whose bytes last until the next call.
  base::Async<SystemCallError> next(Picture &picture);
  base::Async<SystemCallError> stop();

private:
  base::Executor &executor_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Cameras::Client> client_;
  base::Pageset pages_;
  base::Vmar mapping_;
  const uint8_t *memory_ = nullptr;
  uint32_t frameSize_ = 0;
  uint32_t frames_ = 0;
  Format format_;
};

// Why a camera would not start or stopped, as an end of a sentence.
std::string why(SystemCallError status);
} // namespace desktop::camera
