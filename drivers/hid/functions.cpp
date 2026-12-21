/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A HID device's published functions
 *   Desktop Drivers
 **********************************************************/
#include "functions.h"

#include <algorithm>
#include <base/log.h>
#include <base/rpc/client.h>
#include <utility>

namespace desktop::hid {
namespace {
// Reports held for a reader that is not reading.
constexpr size_t kBufferedReports = 256;
constexpr uint32_t kReadBatch = 64;

bool contains(const std::vector<uint8_t> &ids, uint8_t id) {
  return std::find(ids.begin(), ids.end(), id) != ids.end();
}
} // namespace

// One connection's end. A class driver's reaches every report of the device but input of other
// functions, since a feature in one collection can govern another's input; a program's reaches
// only its function's own, and none of its input or output where those are withheld.
class Functions::Served : public rpc::HidDevice::Service {
public:
  Served(Functions &functions, Connection &connection)
      : functions_(functions), connection_(connection) {}

  base::rpc::Handled describe(DescribeContext context) override {
    const auto &identity = functions_.identity_;
    const auto &function = functions_.functions_[connection_.function];
    auto results = context.results();
    results.setVendor(identity.vendor);
    results.setProduct(identity.product);
    results.setVersion(identity.version);
    const auto &bytes = functions_.descriptor_;
    results.setReportDescriptor(capnp::Data::Reader(bytes.data(), bytes.size()));
    results.setName(identity.name.c_str());
    results.setSerial(identity.serial.c_str());
    results.setBus(identity.bus);
    results.setDevice(functions_.device_.c_str());
    auto collections = results.initCollections(static_cast<unsigned>(function.applications.size()));
    for (unsigned i = 0; i < function.applications.size(); ++i) {
      collections.set(i, function.applications[i]);
    }
    results.setWithheld(withheld());
    results.setBoot(identity.boot);
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    if (withheld()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto wanted = std::min(context.params().getCount(), kReadBatch);
    auto &queued = connection_.queued;
    while (wanted && queued.empty()) {
      if (functions_.transport_.gone() || connection_.ended) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }
      co_await functions_.ready_;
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

  base::rpc::Handled getFeature(GetFeatureContext context) override {
    auto id = context.params().getReportId();
    if (!reaches(functions_.functions_[connection_.function].featureIds, id)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto report = co_await functions_.transport_.getFeature(id);
    if (!report) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.results().setReport(capnp::Data::Reader(report->data(), report->size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled setFeature(SetFeatureContext context) override {
    auto id = context.params().getReportId();
    if (!reaches(functions_.functions_[connection_.function].featureIds, id)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto body = context.params().getReport();
    if (!(co_await functions_.transport_.setFeature(
            id, std::vector<uint8_t>(body.begin(), body.end())))) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled setOutput(SetOutputContext context) override {
    auto id = context.params().getReportId();
    if (withheld() || !reaches(functions_.functions_[connection_.function].outputIds, id)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    if (functions_.transport_.gone()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto body = context.params().getReport();
    if (!(co_await functions_.transport_.setOutput(
            id, std::vector<uint8_t>(body.begin(), body.end()), !connection_.program))) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

private:
  bool withheld() const {
    return connection_.program && functions_.functions_[connection_.function].withheld;
  }

  // Whether this connection reaches report `id` of a kind the function has `ids` of.
  bool reaches(const std::vector<uint8_t> &ids, uint8_t id) const {
    return !connection_.program || contains(ids, id);
  }

  Functions &functions_;
  Connection &connection_;
};

Functions::Functions(base::Executor &executor, Transport &transport)
    : executor_(executor), transport_(transport), ready_(executor) {}

Functions::~Functions() = default;

void Functions::start(Identity identity, std::vector<uint8_t> descriptor, ReportMap reports) {
  identity_ = std::move(identity);
  descriptor_ = std::move(descriptor);
  reports_ = std::move(reports);
  functions_ = deviceFunctions(identity_.vendor, identity_.product, reports_);
  started_ = true;
}

base::Async<bool> Functions::publish(rpc::DeviceManager::Client &manager, uint32_t parent,
                                     const std::string &name) {
  device_ = name;
  for (size_t index = published_.size(); index < functions_.size(); ++index) {
    const auto &function = functions_[index];
    auto pair = base::Channel::create();
    auto &connection = serve(index, std::move(pair.first), false);

    auto childName = function.suffix.empty() ? name : name + "/" + function.suffix;
    auto request = manager.publishRequest();
    request.setParent(parent);
    request.setName(childName.c_str());
    const auto &identifiers = function.identifiers;
    auto names = request.initIdentifiers(static_cast<unsigned>(identifiers.size()));
    for (unsigned i = 0; i < identifiers.size(); ++i) {
      names.set(i, identifiers[i].c_str());
    }
    request.initRegisters(0);
    request.setInterruptNumber(0);
    request.setInterruptFlags(0);
    request.setMessageRequester(0xffffffffu);
    request.initPresents(1).set(0, "hid");
    request.handles.transport = std::move(pair.second);

    auto response = co_await request.send();
    if (!response.ok()) {
      base::logError("Publishing %s failed with %ld.", childName.c_str(),
                     static_cast<long>(response.status()));
      connection.server->close();
      co_return false;
    }
    published_.push_back(response.results().getDeviceId());
  }
  co_return true;
}

bool Functions::publishedAs(uint64_t child) const {
  return child && (std::find(published_.begin(), published_.end(), child) != published_.end());
}

bool Functions::connect(uint64_t child, base::Channel client) {
  auto found = std::find(published_.begin(), published_.end(), child);
  if (!child || (found == published_.end())) {
    return false;
  }
  reap();
  serve(static_cast<size_t>(found - published_.begin()), std::move(client), true);
  return true;
}

Functions::Connection &Functions::serve(size_t function, base::Channel channel, bool program) {
  auto &connection = connections_.emplace_back();
  connection.owner = this;
  connection.function = function;
  connection.program = program;
  connection.service = std::make_unique<Served>(*this, connection);
  connection.server =
      std::make_unique<rpc::HidDevice::Server>(executor_, std::move(channel), *connection.service);
  connection.server->onEnded(&Functions::ended, &connection);
  connection.server->start();
  return connection;
}

void Functions::ended(void *state) {
  auto &connection = *static_cast<Connection *>(state);
  connection.ended = true;
  connection.queued.clear();
  connection.owner->ready_.notify();
}

void Functions::reap() {
  connections_.remove_if([](const Connection &connection) {
    return connection.server->finished() && connection.server->idle();
  });
}

void Functions::deliver(const uint8_t *data, size_t length, uint64_t time) {
  auto function = functionOf(functions_, reports_, data, length);
  if (function == functions_.size()) {
    return;
  }
  auto delivered = false;
  for (auto &connection : connections_) {
    if ((connection.function != function) || connection.ended ||
        (connection.program && functions_[function].withheld)) {
      continue;
    }
    auto &queued = connection.queued;
    if (queued.size() == kBufferedReports) {
      queued.pop_front();
    }
    queued.push_back({std::vector<uint8_t>(data, data + length), time});
    delivered = true;
  }
  if (delivered) {
    ready_.notify();
  }
}

void Functions::left() {
  for (auto &connection : connections_) {
    if (connection.program && !connection.ended) {
      connection.ended = true;
      connection.server->close();
    }
  }
  ready_.notify();
}

void Functions::close() {
  for (auto &connection : connections_) {
    connection.ended = true;
    connection.server->close();
  }
  ready_.notify();
}

bool Functions::finished() const {
  return std::all_of(connections_.begin(), connections_.end(), [](const Connection &connection) {
    return connection.server->finished() && connection.server->idle();
  });
}

size_t Functions::programs() const {
  return static_cast<size_t>(
      std::count_if(connections_.begin(), connections_.end(), [](const Connection &connection) {
        return connection.program && !connection.ended;
      }));
}
} // namespace desktop::hid
