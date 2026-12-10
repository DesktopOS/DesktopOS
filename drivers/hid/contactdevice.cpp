/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A touchpad's or touchscreen's HID function
 *   Desktop Drivers
 **********************************************************/
#include "contactdevice.h"

#include <base/log.h>
#include <base/system/time.h>
#include <utility>
#include <vector>

namespace desktop::hid {
namespace {
constexpr size_t kBufferedFrames = 512;
constexpr uint32_t kReportBatch = 64;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

base::Async<bool> setFeature(ContactDevice &device, uint8_t report, std::vector<uint8_t> body,
                             const char *what) {
  auto request = device.hid.setFeatureRequest();
  request.setReportId(report);
  request.setReport(capnp::Data::Reader(body.data(), body.size()));
  auto answer = co_await request.send();
  if (!answer.ok()) {
    base::logError("%s did not accept the %s.", device.name.c_str(), what);
  }
  co_return answer.ok();
}
} // namespace

ContactDevice::ContactDevice(base::Executor &executor, std::string name, base::Channel channel)
    : name(std::move(name)), transport(executor, std::move(channel), rpc::HidDevice::kInterfaceId),
      hid(this->transport), ready(executor) {
  this->transport.start();
}

base::Async<bool> describeContacts(ContactDevice &device, uint16_t usage) {
  auto described = co_await device.hid.describeRequest().send();
  if (!described.ok()) {
    co_return false;
  }

  auto bytes = described.results().getReportDescriptor();
  if (!device.reports.parse(bytes.begin(), bytes.size()) ||
      !device.layout.describe(device.reports, usage)) {
    co_return false;
  }

  if (auto capabilities = device.layout.capabilitiesReport()) {
    auto request = device.hid.getFeatureRequest();
    request.setReportId(*capabilities);
    auto answer = co_await request.send();
    if (answer.ok()) {
      auto body = answer.results().getReport();
      device.layout.readCapabilities(body.begin(), body.size());
    }
  }
  co_return true;
}

base::Async<bool> selectModes(ContactDevice &device, int32_t mode) {
  auto sent = true;
  if (auto report = device.layout.inputModeReport()) {
    sent = co_await setFeature(device, *report, device.layout.inputModeBody(mode), "input mode");
  }
  if (auto selective = device.layout.selectiveReportingReport()) {
    sent = co_await setFeature(device, *selective, device.layout.selectiveReportingBody(),
                               "selective reporting") &&
           sent;
  }
  co_return sent;
}

base::Task pumpContacts(ContactDevice &device) {
  ContactFrames assembler(device.layout.scanTimeUnit());
  auto identified = device.reports.identified();

  while (device.online) {
    auto request = device.hid.readRequest();
    request.setCount(kReportBatch);
    auto received = co_await request.send();
    if (!received.ok()) {
      base::logWarning("Reading %s stopped with %ld.", device.name.c_str(),
                       static_cast<long>(received.status()));
      break;
    }

    auto before = device.frames.size();
    for (auto incoming : received.results().getReports()) {
      auto bytes = incoming.getData();
      auto arrived = incoming.getTime() ? incoming.getTime() : now();
      const auto *body = bytes.begin();
      auto length = bytes.size();
      if (identified) {
        if (!length || (body[0] != device.layout.reportId())) {
          continue;
        }
        ++body;
        --length;
      }

      ContactReport report;
      if (!device.layout.decode(body, length, report)) {
        continue;
      }

      auto frame = assembler.add(report, arrived);
      if (!frame) {
        continue;
      }

      if (device.frames.size() == kBufferedFrames) {
        device.pop();
      }
      device.frames.push_back(std::move(*frame));
      device.arrivals.push_back(arrived);
    }

    if (device.frames.size() != before) {
      device.signal();
    }
  }

  device.online = false;
  device.signal();
}
} // namespace desktop::hid
