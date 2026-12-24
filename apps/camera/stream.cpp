/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A connection to the camera service
 *   Desktop Camera Application
 **********************************************************/
#include "stream.h"

#include <base/process.h>
#include <base/registry.h>

namespace desktop::camera {
namespace {
constexpr size_t kPageSize = 0x1000;

Encoding encodingOf(::CameraEncoding encoding) {
  switch (encoding) {
  case ::CameraEncoding::YUYV:
    return Encoding::kYuyv;
  case ::CameraEncoding::NV12:
    return Encoding::kNv12;
  case ::CameraEncoding::GRAY:
    return Encoding::kGray;
  case ::CameraEncoding::MJPEG:
    break;
  }
  return Encoding::kMjpeg;
}
} // namespace

Stream::~Stream() { close(); }

void Stream::close() {
  if (transport_) {
    transport_->stop();
    transport_->close();
  }
}

bool Stream::lost() const { return !transport_ || base::connectionLost(*transport_); }

base::Async<SystemCallError> Stream::open() {
  auto opened = co_await base::openService(executor_, "camera");
  if (!opened.ok()) {
    co_return opened.status();
  }
  transport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                   rpc::Cameras::kInterfaceId);
  client_ = std::make_unique<rpc::Cameras::Client>(*transport_);
  transport_->start();
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Stream::list(uint32_t &generation, std::vector<Camera> &cameras) {
  auto request = client_->listRequest();
  request.setSince(generation);
  auto listed = co_await request.send();
  if (!listed.ok()) {
    co_return listed.status();
  }
  generation = listed.results().getGeneration();
  cameras.clear();
  for (auto entry : listed.results().getCameras()) {
    Camera camera{entry.getIdentity().cStr(), entry.getName().cStr(), entry.getInfrared(), {}};
    for (auto format : entry.getFormats()) {
      Format one{encodingOf(format.getEncoding()),
                 format.getWidth(),
                 format.getHeight(),
                 {},
                 format.getBt709(),
                 format.getFullRange()};
      for (auto interval : format.getIntervals()) {
        one.intervals.push_back(interval);
      }
      camera.formats.push_back(std::move(one));
    }
    cameras.push_back(std::move(camera));
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Stream::start(const Camera &camera, size_t format) {
  // The service answers by number, in the list this was chosen from.
  auto formats = camera.formats;
  if (format >= formats.size()) {
    co_return SystemCallError::kNotFound;
  }
  auto request = client_->startRequest();
  request.setIdentity(camera.identity.c_str());
  request.setFormat(static_cast<uint16_t>(format));
  request.setInterval(formats[format].intervals.empty() ? 0 : formats[format].intervals.front());
  auto started = co_await request.send();
  if (!started.ok()) {
    co_return started.status();
  }
  auto results = started.results();
  if (results.getFormat() >= formats.size()) {
    co_return SystemCallError::kUnexpected;
  }
  format_ = formats[results.getFormat()];
  frameSize_ = results.getFrameSize();
  frames_ = results.getFrames();
  pages_ = started.handles.pages.take();
  auto size = (size_t{frameSize_} * frames_ + kPageSize - 1) & ~(kPageSize - 1);
  mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
  memory_ = reinterpret_cast<const uint8_t *>(mapping_.map(pages_, size, MemoryPermissions::kRead));
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Stream::next(Picture &picture) {
  auto taken = co_await client_->nextFrameRequest().send();
  if (!taken.ok()) {
    co_return taken.status();
  }
  auto results = taken.results();
  if ((results.getFrame() >= frames_) || (results.getLength() > frameSize_)) {
    co_return SystemCallError::kUnexpected;
  }
  picture = {{memory_ + size_t{results.getFrame()} * frameSize_, results.getLength()},
             results.getTime(),
             results.getSequence()};
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Stream::stop() {
  co_return (co_await client_->stopRequest().send()).status();
}

std::string why(SystemCallError status) {
  switch (status) {
  case SystemCallError::kAccessDenied:
    return "it is not allowed to use the camera";
  case SystemCallError::kNotFound:
  case SystemCallError::kCanceled:
    return "the camera is gone";
  case SystemCallError::kNotReady:
    return "the camera would not start";
  case SystemCallError::kTimedOut:
    return "the camera stopped sending pictures";
  case SystemCallError::kNoMemory:
    return "there is not enough memory";
  default:
    return "error " + std::to_string(static_cast<long>(status));
  }
}
} // namespace desktop::camera
