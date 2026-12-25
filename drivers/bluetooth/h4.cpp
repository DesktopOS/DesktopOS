/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HCI over a byte stream (H4)
 *   Desktop Drivers
 **********************************************************/
#include "h4.h"

#include <base/log.h>

namespace desktop::bluetooth {
namespace {
// What one read asks the port for. An LE ACL packet is at most 251 bytes and an event 257, so this
// takes several at once.
constexpr uint32_t kReadSize = 4096;
} // namespace

H4Controller::H4Controller(base::Executor &executor, std::string name, base::Channel port)
    : executor_(executor), name_(std::move(name)),
      transport_(executor, std::move(port), rpc::SerialPort::kInterfaceId), port_(transport_),
      queued_(executor) {
  transport_.start();
}

// The tasks hold `alive_`, so one finishing after this sees it gone and stops.
H4Controller::~H4Controller() {
  *alive_ = false;
  queued_.notify();
  transport_.stop();
}

void H4Controller::Initialize(pw::Callback<void(pw::Status)> complete,
                              pw::Callback<void(pw::Status)> error) {
  if (failed_) {
    complete(pw::Status::Unavailable());
    return;
  }
  error_ = std::move(error);
  running_ = true;
  if (!started_) {
    started_ = true;
    executor_.spawn(read());
    executor_.spawn(write());
  }
  complete(pw::OkStatus());
}

// The transport closing goes away after this, so nothing it gave is called again.
void H4Controller::Close(pw::Callback<void(pw::Status)> callback) {
  running_ = false;
  event_ = nullptr;
  acl_ = nullptr;
  sco_ = nullptr;
  iso_ = nullptr;
  error_ = nullptr;
  received_.clear();
  outgoing_.clear();
  callback(pw::OkStatus());
}

// Voice needs nothing set up here: its packets go the way the others do.
void H4Controller::ConfigureSco(ScoCodingFormat, ScoEncoding, ScoSampleRate,
                                pw::Callback<void(pw::Status)> callback) {
  callback(pw::OkStatus());
}

void H4Controller::ResetSco(pw::Callback<void(pw::Status)> callback) { callback(pw::OkStatus()); }

void H4Controller::GetFeatures(pw::Callback<void(FeaturesBits)> callback) {
  callback(FeaturesBits::kHciSco);
}

void H4Controller::EncodeVendorCommand(
    pw::bluetooth::VendorCommandParameters,
    pw::Callback<void(pw::Result<pw::span<const std::byte>>)> callback) {
  callback(pw::Status::Unimplemented());
}

void H4Controller::send(uint8_t kind, pw::span<const std::byte> packet) {
  if (!running_ || failed_) {
    return;
  }
  outgoing_.push_back(kind);
  auto *bytes = reinterpret_cast<const uint8_t *>(packet.data());
  outgoing_.insert(outgoing_.end(), bytes, bytes + packet.size());
  queued_.notify();
}

void H4Controller::fail(const char *why) {
  if (failed_) {
    return;
  }
  failed_ = true;
  base::logError("%s: %s", name_.c_str(), why);
  if (error_) {
    error_(pw::Status::Unavailable());
  }
}

bool H4Controller::deliver() {
  size_t at = 0;
  while (at < received_.size()) {
    const auto *packet = received_.data() + at;
    auto available = received_.size() - at;
    size_t header = 0;
    size_t length = 0;
    switch (packet[0]) {
    case kEvent:
      header = 2;
      if (available >= 1 + header) {
        length = packet[2];
      }
      break;
    case kAcl:
      header = 4;
      if (available >= 1 + header) {
        length = packet[3] | (size_t{packet[4]} << 8);
      }
      break;
    case kSco:
      header = 3;
      if (available >= 1 + header) {
        length = packet[3];
      }
      break;
    case kIso:
      header = 4;
      if (available >= 1 + header) {
        length = (packet[3] | (size_t{packet[4]} << 8)) & 0x3fff;
      }
      break;
    default:
      return false;
    }
    if (available < 1 + header || available < 1 + header + length) {
      break;
    }

    pw::span<const std::byte> body(reinterpret_cast<const std::byte *>(packet + 1),
                                   header + length);
    auto &function = (packet[0] == kEvent) ? event_
                     : (packet[0] == kAcl) ? acl_
                     : (packet[0] == kSco) ? sco_
                                           : iso_;
    if (function) {
      function(body);
    }
    at += 1 + header + length;
  }
  received_.erase(received_.begin(), received_.begin() + at);
  return true;
}

base::Task H4Controller::read() {
  auto alive = alive_;
  while (*alive && !failed_) {
    auto request = port_.readRequest();
    request.setMaximum(kReadSize);
    auto response = co_await request.send();
    if (!*alive) {
      co_return;
    }
    if (!response.ok()) {
      fail("its port closed");
      co_return;
    }
    if (!running_) {
      continue;
    }
    auto data = response.results().getData();
    received_.insert(received_.end(), data.begin(), data.end());
    if (!deliver()) {
      fail("it sent bytes that are not H4");
      co_return;
    }
  }
}

base::Task H4Controller::write() {
  auto alive = alive_;
  while (*alive && !failed_) {
    if (outgoing_.empty()) {
      co_await queued_;
      continue;
    }
    auto sending = std::exchange(outgoing_, {});
    auto request = port_.writeRequest();
    request.setData(capnp::Data::Reader(sending.data(), sending.size()));
    auto response = co_await request.send();
    if (!*alive) {
      co_return;
    }
    if (!response.ok()) {
      fail("its port refused a write");
      co_return;
    }
  }
}
} // namespace desktop::bluetooth
