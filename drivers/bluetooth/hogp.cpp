/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID over GATT
 *   Desktop Drivers
 **********************************************************/
#include "hogp.h"

#include "answer.h"

#include "../hid/report.h"

#include <algorithm>
#include <base/log.h>
#include <base/system/time.h>
#include <optional>
#include <utility>

namespace desktop::bluetooth {
namespace {
const bt::UUID kHidService(uint16_t{0x1812});
const bt::UUID kDeviceInformation(uint16_t{0x180a});
const bt::UUID kPnpId(uint16_t{0x2a50});
const bt::UUID kReportMap(uint16_t{0x2a4b});
const bt::UUID kReport(uint16_t{0x2a4d});
const bt::UUID kReportReference(uint16_t{0x2908});
const bt::UUID kBatteryService(uint16_t{0x180f});
const bt::UUID kBatteryLevel(uint16_t{0x2a19});

// The Report Reference's report types (HOGP 1.0, 3.3.2.1).
constexpr uint8_t kInputReport = 1;
constexpr uint8_t kOutputReport = 2;

// HOGP limits a report map to 512 bytes.
constexpr size_t kLongestReportMap = 512;

// Reports held for a class driver that is not reading, as the other HID transports hold.
constexpr size_t kBufferedReports = 256;
constexpr uint32_t kReadBatch = 64;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

using Characteristics = std::optional<bt::gatt::CharacteristicMap>;
using Value = std::optional<std::vector<uint8_t>>;

base::Async<Characteristics> discover(base::Executor &executor,
                                      bt::gatt::RemoteService::WeakPtr service) {
  auto answer = std::make_shared<Answer<Characteristics>>(executor);
  service->DiscoverCharacteristics(
      [answer](bt::att::Result<> status, const bt::gatt::CharacteristicMap &found) {
        answer->set(status.is_ok() ? Characteristics(found) : std::nullopt);
      });
  co_return co_await answer->wait();
}

auto valueTo(std::shared_ptr<Answer<Value>> answer) {
  return [answer](bt::att::Result<> status, const bt::ByteBuffer &value, bool) {
    answer->set(status.is_ok() ? Value(std::vector<uint8_t>(value.begin(), value.end()))
                               : std::nullopt);
  };
}
} // namespace

HidPeer::HidPeer(base::Executor &executor, bt::gatt::GATT &gatt, bt::PeerId peer, std::string name,
                 std::function<void()> changed)
    : executor_(executor), gatt_(gatt), peer_(peer), name_(std::move(name)), ready_(executor),
      changed_(std::move(changed)) {}

base::Async<bool> HidPeer::attach() {
  auto generation = ++generation_;
  auto listed = std::make_shared<Answer<std::optional<bt::gatt::ServiceList>>>(executor_);
  gatt_.ListServices(peer_, {kHidService, kDeviceInformation, kBatteryService},
                     [listed](bt::att::Result<> status, bt::gatt::ServiceList services) {
                       listed->set(status.is_ok() ? std::optional(std::move(services))
                                                  : std::nullopt);
                     });
  auto services = co_await listed->wait();
  if (!services) {
    base::logWarning("Listing %s's services failed.", name_.c_str());
    co_return false;
  }

  bt::gatt::RemoteService::WeakPtr hid;
  bt::gatt::RemoteService::WeakPtr information;
  bt::gatt::RemoteService::WeakPtr battery;
  for (auto &service : *services) {
    if (!service.is_alive()) {
      continue;
    }
    if (service->uuid() == kHidService) {
      hid = service;
    } else if (service->uuid() == kDeviceInformation) {
      information = service;
    } else if ((service->uuid() == kBatteryService) && !battery.is_alive()) {
      // A peer with more than one battery, such as a split keyboard, shows its first.
      battery = service;
    }
  }
  if (!hid.is_alive()) {
    base::logWarning("%s has no HID service.", name_.c_str());
    co_return false;
  }

  // Who it is, once. Without a PnP ID, the identity stays zero, which the class drivers accept.
  if (!identified_ && information.is_alive()) {
    if (auto characteristics = co_await discover(executor_, information)) {
      for (const auto &[handle, entry] : *characteristics) {
        if (entry.first.type != kPnpId) {
          continue;
        }
        auto answer = std::make_shared<Answer<Value>>(executor_);
        information->ReadCharacteristic(handle, valueTo(answer));
        auto value = co_await answer->wait();
        if (value && value->size() >= 7) {
          vendor_ = static_cast<uint16_t>((*value)[1] | ((*value)[2] << 8));
          product_ = static_cast<uint16_t>((*value)[3] | ((*value)[4] << 8));
          version_ = static_cast<uint16_t>((*value)[5] | ((*value)[6] << 8));
        }
      }
    }
    identified_ = true;
  }

  auto characteristics = co_await discover(executor_, hid);
  if (!characteristics || !hid.is_alive()) {
    base::logWarning("Discovering %s's HID service failed.", name_.c_str());
    co_return false;
  }

  if (reportMap_.empty()) {
    for (const auto &[handle, entry] : *characteristics) {
      if (entry.first.type != kReportMap) {
        continue;
      }
      auto answer = std::make_shared<Answer<Value>>(executor_);
      hid->ReadLongCharacteristic(handle, 0, kLongestReportMap, valueTo(answer));
      if (auto value = co_await answer->wait()) {
        reportMap_ = std::move(*value);
      }
    }
    if (reportMap_.empty()) {
      base::logWarning("%s gave no report map.", name_.c_str());
      co_return false;
    }
  }

  if (functions_.empty()) {
    if (!reports_.parse(reportMap_.data(), reportMap_.size())) {
      base::logWarning("%s's report map does not parse.", name_.c_str());
      co_return false;
    }
    functions_ = hid::deviceFunctions(vendor_, product_, reports_);
    queued_.resize(functions_.size());
  }
  auto identified = reports_.identified();

  // Each input report it can notify, and each output report it can be written, by the ID its
  // Report Reference gives.
  unsigned subscribed = 0;
  service_ = hid;
  outputs_.clear();
  for (const auto &[handle, entry] : *characteristics) {
    const auto &[data, descriptors] = entry;
    auto writable =
        data.properties & (bt::gatt::Property::kWrite | bt::gatt::Property::kWriteWithoutResponse);
    if ((data.type != kReport) || (!(data.properties & bt::gatt::Property::kNotify) && !writable)) {
      continue;
    }

    std::optional<std::pair<uint8_t, uint8_t>> reference;
    for (const auto &[descriptor, about] : descriptors) {
      if (about.type != kReportReference) {
        continue;
      }
      auto answer = std::make_shared<Answer<Value>>(executor_);
      hid->ReadDescriptor(descriptor, valueTo(answer));
      if (auto value = co_await answer->wait(); value && value->size() >= 2) {
        reference.emplace((*value)[0], (*value)[1]);
      }
    }
    if (reference && (reference->second == kOutputReport) && writable) {
      outputs_.insert_or_assign(
          reference->first, std::pair{handle, (data.properties & bt::gatt::Property::kWrite) != 0});
      continue;
    }
    if (!reference || (reference->second != kInputReport) ||
        !(data.properties & bt::gatt::Property::kNotify)) {
      continue;
    }

    auto id = reference->first;
    auto enabled = std::make_shared<Answer<bool>>(executor_);
    hid->EnableNotifications(
        handle,
        [this, generation, id, identified](const bt::ByteBuffer &value, bool) {
          if (generation != generation_) {
            return;
          }
          Report report;
          report.time = now();
          if (identified) {
            report.data.push_back(id);
          }
          report.data.insert(report.data.end(), value.begin(), value.end());
          ++received_;
          auto function =
              hid::functionOf(functions_, reports_, report.data.data(), report.data.size());
          if (function == functions_.size()) {
            return;
          }
          auto &queued = queued_[function];
          if (queued.size() == kBufferedReports) {
            queued.pop_front();
          }
          queued.push_back(std::move(report));
          ready_.notify();
        },
        [enabled](bt::att::Result<> status, bt::gatt::IdType) { enabled->set(status.is_ok()); });
    if (co_await enabled->wait()) {
      ++subscribed;
    }
  }

  if (!subscribed) {
    base::logWarning("%s has no input report this could subscribe to.", name_.c_str());
    co_return false;
  }
  connected_ = true;

  // The lights it lost while away.
  for (const auto &[id, body] : sent_) {
    (void)co_await write(id, body);
  }

  // The battery after the reports, which the peer sends from the moment of encryption.
  if (battery.is_alive()) {
    co_await followBattery(battery, generation);
  }
  base::logInfo("%s: HID over GATT, %04x:%04x version %04x, %u input report(s), battery %d%%.",
                name_.c_str(), vendor_, product_, version_, subscribed, battery_);
  co_return true;
}

// Battery Level is one byte, a percentage; larger values are reserved, and leave the charge as it
// was.
void HidPeer::charged(const uint8_t *value, size_t size) {
  if (!size || (value[0] > 100) || (value[0] == battery_)) {
    return;
  }
  battery_ = value[0];
  if (changed_) {
    changed_();
  }
}

base::Async<bool> HidPeer::followBattery(bt::gatt::RemoteService::WeakPtr service,
                                         uint64_t generation) {
  auto characteristics = co_await discover(executor_, service);
  if (!characteristics || !service.is_alive() || (generation != generation_)) {
    co_return false;
  }
  for (const auto &[handle, entry] : *characteristics) {
    const auto &data = entry.first;
    if (data.type != kBatteryLevel) {
      continue;
    }
    if (data.properties & bt::gatt::Property::kRead) {
      auto answer = std::make_shared<Answer<Value>>(executor_);
      service->ReadCharacteristic(handle, valueTo(answer));
      auto value = co_await answer->wait();
      if (!service.is_alive() || (generation != generation_)) {
        co_return false;
      }
      if (value) {
        charged(value->data(), value->size());
      }
    }
    if (data.properties & bt::gatt::Property::kNotify) {
      auto enabled = std::make_shared<Answer<bool>>(executor_);
      service->EnableNotifications(
          handle,
          [this, generation](const bt::ByteBuffer &value, bool) {
            if (generation == generation_) {
              charged(value.data(), value.size());
            }
          },
          [enabled](bt::att::Result<> status, bt::gatt::IdType) { enabled->set(status.is_ok()); });
      (void)co_await enabled->wait();
    }
    co_return true;
  }
  co_return false;
}

base::Async<bool> HidPeer::output(uint8_t reportId, std::vector<uint8_t> body) {
  sent_[reportId] = body;
  if (!connected_) {
    co_return true;
  }
  co_return co_await write(reportId, body);
}

base::Async<bool> HidPeer::write(uint8_t reportId, const std::vector<uint8_t> &body) {
  auto found = outputs_.find(reportId);
  if ((found == outputs_.end()) || !service_.is_alive()) {
    co_return false;
  }
  auto [handle, request] = found->second;
  auto written = std::make_shared<Answer<bool>>(executor_);
  auto done = [written](bt::att::Result<> status) { written->set(status.is_ok()); };
  if (request) {
    service_->WriteCharacteristic(handle, body, std::move(done));
  } else {
    service_->WriteCharacteristicWithoutResponse(handle, body, std::move(done));
  }
  auto ok = co_await written->wait();
  if (!ok) {
    base::logWarning("%s would not take output report %u.", name_.c_str(), reportId);
  }
  co_return ok;
}

void HidPeer::detach() {
  connected_ = false;
  battery_ = -1;
  ++generation_;
}

void HidPeer::end() {
  gone_ = true;
  detach();
  ready_.notify();
  connection.reset();
  for (auto &server : servers) {
    server->close();
  }
}

base::rpc::Handled HidPeerService::describe(DescribeContext context) {
  context.results().setVendor(peer_.vendor());
  context.results().setProduct(peer_.product());
  context.results().setVersion(peer_.version());
  const auto &map = peer_.reportMap();
  context.results().setReportDescriptor(capnp::Data::Reader(map.data(), map.size()));
  context.results().setName(peer_.name().c_str());
  context.reply();
  co_return;
}

// Reads wait while the peer is disconnected rather than failing, since it comes back under the same
// device, and fail once it is gone.
base::rpc::Handled HidPeerService::read(ReadContext context) {
  auto wanted = std::min(context.params().getCount(), kReadBatch);
  auto &queued = peer_.queued(function_);
  while (wanted && queued.empty() && !peer_.gone()) {
    co_await peer_.ready();
  }
  if (peer_.gone()) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  auto count = std::min<size_t>(wanted, queued.size());
  auto reports = context.results().initReports(static_cast<unsigned>(count));
  for (unsigned i = 0; i < count; ++i) {
    const auto &report = queued.front();
    reports[i].setData(capnp::Data::Reader(report.data.data(), report.data.size()));
    reports[i].setTime(report.time);
    queued.pop_front();
  }
  context.reply();
  co_return;
}

// Feature reports are characteristics of the same service; no device this serves has one yet.
base::rpc::Handled HidPeerService::getFeature(GetFeatureContext context) {
  context.fail(SystemCallError::kUnexpected);
  co_return;
}

base::rpc::Handled HidPeerService::setFeature(SetFeatureContext context) {
  context.fail(SystemCallError::kUnexpected);
  co_return;
}

base::rpc::Handled HidPeerService::setOutput(SetOutputContext context) {
  if (peer_.gone()) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }
  auto body = context.params().getReport();
  if (!(co_await peer_.output(context.params().getReportId(),
                              std::vector<uint8_t>(body.begin(), body.end())))) {
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }
  context.reply();
  co_return;
}
} // namespace desktop::bluetooth
