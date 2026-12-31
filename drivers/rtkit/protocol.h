/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Apple's coprocessors say
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

// The protocol every coprocessor running Apple's RTKit speaks over its mailbox, without the
// mailbox: what arrives goes in and what to answer comes out. See drivers/rtkit/README.md.
namespace desktop::rtkit {
// One message, to or from an endpoint of the coprocessor.
struct Message {
  uint64_t data = 0;
  uint32_t endpoint = 0;

  bool operator==(const Message &) const = default;
};

// The endpoints from this one on are the coprocessor's own work. Those below are every
// coprocessor's: its power, its logs and its crash report.
constexpr uint32_t kFirstApplicationEndpoint = 32;

// What the driver does for the protocol.
struct Host {
  // Memory the coprocessor may write: `size` zeroed bytes, for as long as it runs. Returns the
  // address it uses, or none if there is no more.
  std::function<std::optional<uint64_t>(size_t size)> allocate;

  // Where the driver reads memory the coprocessor names, which allocate gave it or which is its
  // own, or null if the driver cannot.
  std::function<const volatile uint8_t *(uint64_t address, size_t size)> find;

  // A line of the coprocessor's log.
  std::function<void(const std::string &line)> log;
};

class Protocol {
public:
  explicit Protocol(Host host) : host_(std::move(host)) {}

  // Forgets everything, for a coprocessor about to be started.
  void reset();

  // What wakes a coprocessor, whether it has just been started or was left asleep, and once it is
  // awake says that this side is too.
  Message wake() const;
  Message join() const;

  // The same two the other way around, before it is stopped.
  Message leave() const;
  Message sleep() const;

  // What starts one of its own endpoints, once it is awake.
  static Message start(uint32_t endpoint);

  // Takes a message for one of the endpoints every coprocessor has, and returns what to send back,
  // in order.
  std::vector<Message> take(const Message &message);

  // Where the last messages left it.
  bool awake() const { return coprocessor_ == Power::kOn; }
  bool joined() const { return awake() && (processor_ == Power::kOn); }
  bool left() const { return processor_ == Power::kQuiet; }
  bool asleep() const { return coprocessor_ == Power::kAsleep; }

  // Whether it has the endpoint. It lists them as it wakes.
  bool has(uint32_t endpoint) const;

  // Why it cannot be used, once something has gone wrong, and what it wrote as it crashed.
  const std::string &failure() const { return failure_; }
  const std::vector<std::string> &report() const { return report_; }

private:
  enum class Power : uint16_t { kAsleep = 0x01, kQuiet = 0x10, kOn = 0x20 };

  std::vector<Message> takeManagement(uint64_t data);
  std::vector<Message> takeBuffer(uint32_t endpoint, uint64_t data);
  std::vector<Message> takeSystemLog(uint64_t data);
  std::vector<Message> takeLog(uint64_t data);
  void fail(std::string why);
  void readReport(const volatile uint8_t *report, size_t size);
  std::string text(const volatile uint8_t *from, size_t most) const;

  // The memory an endpoint writes to.
  struct Buffer {
    uint64_t address = 0;
    size_t size = 0;
  };

  Host host_;
  Power coprocessor_ = Power::kAsleep;
  Power processor_ = Power::kQuiet;
  std::vector<uint32_t> endpoints_;
  std::map<uint32_t, Buffer> buffers_;

  // How its system log is laid out: so many entries, each of a header and this much text.
  uint32_t logEntries_ = 0;
  uint32_t logText_ = 0;

  std::string failure_;
  std::vector<std::string> report_;
};
} // namespace desktop::rtkit
