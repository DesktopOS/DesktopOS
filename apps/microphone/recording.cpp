/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A connection to the microphone service
 *   Desktop Microphone Command
 **********************************************************/
#include "recording.h"

#include <atomic>
#include <base/error.h>
#include <base/process.h>
#include <base/registry.h>
#include <exception>

namespace desktop::microphone {

Recording::~Recording() {
  if (transport_) {
    transport_->stop();
    transport_->close();
  }
}

base::Async<SystemCallError> Recording::open() {
  auto opened = co_await base::openService(executor_, "microphone");
  if (!opened.ok()) {
    co_return opened.status();
  }
  transport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                   rpc::Microphones::kInterfaceId);
  client_ = std::make_unique<rpc::Microphones::Client>(*transport_);
  transport_->start();
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError>
Recording::list(uint32_t &generation, std::vector<Microphone> &microphones, std::string &chosen) {
  auto request = client_->listRequest();
  request.setSince(generation);
  auto listed = co_await request.send();
  if (!listed.ok()) {
    co_return listed.status();
  }
  generation = listed.results().getGeneration();
  chosen = listed.results().getChosen().cStr();
  microphones.clear();
  for (auto entry : listed.results().getMicrophones()) {
    microphones.push_back({entry.getIdentity().cStr(), entry.getName().cStr()});
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Recording::start(const std::string &identity, const Format &format) {
  auto request = client_->startRequest();
  request.setIdentity(identity.c_str());
  request.setSampleRate(format.rate);
  request.setChannels(format.channels);
  request.setPeriodFrames(format.frames);
  auto started = co_await request.send();
  if (!started.ok()) {
    co_return started.status();
  }
  channels_ = format.channels;
  placeSize_ = started.results().getPlaceSize();
  places_ = started.results().getPlaces();
  auto status = SystemCallError::kUnexpected;
  try {
    pages_ = started.handles.pages.take();
    auto size = pages_.size();
    if (size_t{placeSize_} * places_ <= size) {
      mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
      memory_ =
          reinterpret_cast<const uint8_t *>(mapping_.map(pages_, size, MemoryPermissions::kRead));
      status = SystemCallError::kSuccess;
    }
  } catch (const std::exception &thrown) {
    status = base::errorOf(thrown);
  }
  if (status != SystemCallError::kSuccess) {
    (void)co_await stop();
  }
  co_return status;
}

base::Async<SystemCallError> Recording::next(Sound &sound) {
  auto taken = co_await client_->nextRequest().send();
  if (!taken.ok()) {
    co_return taken.status();
  }
  auto period = taken.results();
  auto samples = size_t{period.getFrames()} * channels_;
  if ((period.getPlace() >= places_) || (samples * sizeof(int16_t) > placeSize_)) {
    co_return SystemCallError::kUnexpected;
  }
  std::atomic_thread_fence(std::memory_order_acquire);
  sound = {{reinterpret_cast<const int16_t *>(memory_ + size_t{period.getPlace()} * placeSize_),
            samples},
           period.getTime(),
           period.getPosition(),
           period.getMuted()};
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Recording::stop() {
  auto stopped = co_await client_->stopRequest().send();
  memory_ = nullptr;
  mapping_ = {};
  pages_ = {};
  co_return stopped.status();
}

std::string why(SystemCallError status) {
  switch (status) {
  case SystemCallError::kAccessDenied:
    return "it is not allowed to use the microphone";
  case SystemCallError::kNotFound:
  case SystemCallError::kCanceled:
    return "there is no microphone";
  case SystemCallError::kNotReady:
    return "the microphone would not start";
  case SystemCallError::kTimedOut:
    return "the microphone stopped sending sound";
  case SystemCallError::kNoMemory:
    return "there is not enough memory";
  default:
    return "error " + std::to_string(static_cast<long>(status));
  }
}
} // namespace desktop::microphone
