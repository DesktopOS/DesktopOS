/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The protocol of the Linux guest's agent
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include <string_view>
#include <vector>

// What the worker and `linux` say to the agent, the first process of the Linux guest, over vsock
// streams. See services/vms/agent.md, which is the protocol's description; the agent is in
// DesktopOS-Ports (linux/agent).
namespace desktop::vms::agent {

inline constexpr uint32_t kVersion = 19;

// The guest's and the host's vsock addresses.
inline constexpr uint64_t kGuestCid = 3;
inline constexpr uint64_t kHostCid = 2;

// The host port the agent connects to when it is ready, the guest port it takes commands on, the
// host port it connects to for each connection Linux makes elsewhere, the guest port the worker
// connects to for each connection to a server in Linux, the guest port the agent serves the user's
// files to the host on, the guest port the worker connects to for each connection to Docker, the
// one it connects to for each game controller, and the host port the agent connects to for each
// command of the host's a program in Linux runs.
inline constexpr uint32_t kControlPort = 1024;
inline constexpr uint32_t kCommandPort = 1024;
inline constexpr uint32_t kRelayPort = 1025;
inline constexpr uint32_t kForwardPort = 1025;
inline constexpr uint32_t kFilesPort = 1026;
inline constexpr uint32_t kDockerPort = 1027;
inline constexpr uint32_t kControllerPort = 1028;
inline constexpr uint32_t kDesktopPort = 1026;

// The most bytes a message carries after its header, so that a whole message fits in one channel
// message.
inline constexpr size_t kMostPayload = 65536 - 8;

enum class Type : uint32_t {
  kHello = 1,
  kTime = 2,
  kStart = 3,
  kInput = 4,
  kInputEnd = 5,
  kResize = 6,
  kOutput = 7,
  kExit = 8,
  kReclaim = 9,
  kReclaimed = 10,
  kProcesses = 11,
  kProcessList = 12,
  kUser = 13,
  kNetwork = 14,
  kResolve = 15,
  kResolved = 16,
  kResolveAddress = 17,
  kResolvedAddress = 18,
  kConnect = 19,
  kConnected = 20,
  kDatagram = 21,
  kListening = 22,
  kForward = 23,
  kChanges = 24,
  kReplayed = 25,
  kList = 26,
  kOpen = 27,
  kRead = 28,
  kWrite = 29,
  kClose = 30,
  kSync = 31,
  kMake = 32,
  kRemove = 33,
  kRename = 34,
  kChange = 35,
  kSpace = 36,
  kReadLink = 37,
  kWatch = 38,
  kUnwatch = 39,
  kAnswer = 40,
  kContainers = 41,
  kPressure = 42,
  kPrepare = 43,
  kSave = 44,
  kSaving = 45,
  kRandom = 46,
  kApplication = 47,
  kApplications = 48,
  kHome = 49,
  kOpenLink = 50,
  kLinkOpened = 51,
  kZone = 52,
  kController = 53,
  kControllerInput = 54,
  kControllerUse = 55,
  kGetReport = 56,
  kSetReport = 57,
  kReport = 58,
  kDesktop = 59,
  kDesktopAnswer = 60,
};

// Network's flags: what the guest may reach through the worker.
inline constexpr uint32_t kReachLocal = 1u << 0;
inline constexpr uint32_t kReachInternet = 1u << 1;

// Resolved's and ResolvedAddress's statuses.
inline constexpr uint32_t kResolveFound = 0;
inline constexpr uint32_t kResolveMissing = 1;
inline constexpr uint32_t kResolveRefused = 2;
inline constexpr uint32_t kResolveFailed = 3;

// Connect's protocols, as IP numbers them.
inline constexpr uint32_t kProtocolTcp = 6;
inline constexpr uint32_t kProtocolUdp = 17;

// Start's flags.
inline constexpr uint32_t kStartTerminal = 1u << 0;
inline constexpr uint32_t kStartInstall = 1u << 1;
inline constexpr uint32_t kStartApplication = 1u << 2;
inline constexpr uint32_t kStartPrepare = 1u << 3;

// Save's flags: a command on a terminal keeps it, for the Terminal it ran in to come back to.
inline constexpr uint32_t kSaveTerminals = 1u << 0;

// The environment commands run in where none is named, and the image's own userland, as Start names
// them.
inline constexpr char kDefaultEnvironment[] = "debian:13";
inline constexpr char kSystemEnvironment[] = "system";

// What Desktop has in place of a command's `allowed` for a program of an application, which no
// command started: what the person allows the guest's applications.
inline constexpr uint32_t kDesktopApplication = 0xffffffff;

// DesktopAnswer's statuses: the command goes on with Start, nothing allows one, and there are too
// many.
inline constexpr uint32_t kDesktopReady = 0;
inline constexpr uint32_t kDesktopRefused = 1;
inline constexpr uint32_t kDesktopBusy = 2;

// Exit's kinds.
inline constexpr uint32_t kExitCode = 0;
inline constexpr uint32_t kExitSignal = 1;

// Changes' kinds: what became of a name in a shared folder.
inline constexpr uint32_t kChangeAdded = 1;
inline constexpr uint32_t kChangeRemoved = 2;
inline constexpr uint32_t kChangeChanged = 3;

// The files requests' flags: Open's, Remove's, Rename's, Change's, and Answer's.
inline constexpr uint32_t kOpenWrite = 1u << 0;
inline constexpr uint32_t kRemoveDirectory = 1u << 0;
inline constexpr uint32_t kRemoveKeep = 1u << 1;
inline constexpr uint32_t kRenameReplace = 1u << 0;
inline constexpr uint32_t kChangeLength = 1u << 0;
inline constexpr uint32_t kChangeTime = 1u << 1;
inline constexpr uint32_t kChangeMode = 1u << 2;
inline constexpr uint32_t kAnswerMore = 1u << 0;

// SetReport's kinds of report.
inline constexpr uint32_t kOutputReport = 1;
inline constexpr uint32_t kFeatureReport = 2;

// The most bytes one Read is answered with, after Answer's own fields.
inline constexpr uint32_t kMostRead = static_cast<uint32_t>(kMostPayload) - 12;

// Output's streams.
inline constexpr uint32_t kStandardOut = 1;
inline constexpr uint32_t kStandardError = 2;

// A message's fields, written in order after its header.
class Writer {
public:
  explicit Writer(Type type) : type_(static_cast<uint32_t>(type)), bytes_(8, 0) {}

  Writer &u16(uint16_t value) { return add(&value, sizeof(value)); }
  Writer &u32(uint32_t value) { return add(&value, sizeof(value)); }
  Writer &i64(int64_t value) { return add(&value, sizeof(value)); }
  Writer &u64(uint64_t value) { return add(&value, sizeof(value)); }
  Writer &bytes(const void *data, size_t size) { return add(data, size); }
  Writer &text(std::string_view value) {
    u32(static_cast<uint32_t>(value.size()));
    return add(value.data(), value.size());
  }
  Writer &texts(const std::vector<std::string> &values) {
    u32(static_cast<uint32_t>(values.size()));
    for (auto &value : values) {
      text(value);
    }
    return *this;
  }

  // The whole message, its header's length filled in; empty if it is too long.
  std::string finish() {
    if (bytes_.size() - 8 > kMostPayload) {
      return {};
    }
    uint32_t header[2] = {type_, static_cast<uint32_t>(bytes_.size() - 8)};
    memcpy(bytes_.data(), header, sizeof(header));
    return std::move(bytes_);
  }

private:
  Writer &add(const void *data, size_t size) {
    bytes_.append(static_cast<const char *>(data), size);
    return *this;
  }
  uint32_t type_;
  std::string bytes_;
};

// A message's fields, read in order. The first that is not there makes it fail, and every later
// read returns zero.
class Reader {
public:
  Reader(const uint8_t *data, size_t size) : data_(data), size_(size) {}

  uint16_t u16() { return take<uint16_t>(); }
  uint32_t u32() { return take<uint32_t>(); }
  int64_t i64() { return take<int64_t>(); }
  uint64_t u64() { return take<uint64_t>(); }
  std::string_view text() {
    auto length = u32();
    if (failed_ || (size_ < length)) {
      failed_ = true;
      return {};
    }
    std::string_view value(reinterpret_cast<const char *>(data_), length);
    data_ += length;
    size_ -= length;
    return value;
  }

  // The next `count` bytes.
  std::string_view bytes(size_t count) {
    if (failed_ || (size_ < count)) {
      failed_ = true;
      return {};
    }
    std::string_view value(reinterpret_cast<const char *>(data_), count);
    data_ += count;
    size_ -= count;
    return value;
  }

  // What is left.
  std::string_view rest() {
    auto all = std::string_view(reinterpret_cast<const char *>(data_), size_);
    size_ = 0;
    return all;
  }

  bool failed() const { return failed_; }

private:
  template <typename T> T take() {
    T value = 0;
    if (failed_ || size_ < sizeof(T)) {
      failed_ = true;
      return value;
    }
    memcpy(&value, data_, sizeof(T));
    data_ += sizeof(T);
    size_ -= sizeof(T);
    return value;
  }

  const uint8_t *data_;
  size_t size_;
  bool failed_ = false;
};

// Takes whole messages from the front of a stream of bytes.
class Framer {
public:
  void add(const void *data, size_t size) { buffer_.append(static_cast<const char *>(data), size); }

  // The next whole message's type and payload, if one has arrived. False with `malformed` set for
  // one longer than kMostPayload, after which the stream is useless.
  bool next(Type &type, std::string &payload, bool &malformed) {
    malformed = false;
    if (buffer_.size() - start_ < 8) {
      return false;
    }
    uint32_t header[2];
    memcpy(header, buffer_.data() + start_, sizeof(header));
    if (header[1] > kMostPayload) {
      malformed = true;
      return false;
    }
    if (buffer_.size() - start_ - 8 < header[1]) {
      return false;
    }
    type = static_cast<Type>(header[0]);
    payload.assign(buffer_.data() + start_ + 8, header[1]);
    start_ += 8 + header[1];
    if (start_ == buffer_.size() || start_ > (64u << 10)) {
      buffer_.erase(0, start_);
      start_ = 0;
    }
    return true;
  }

private:
  std::string buffer_;
  size_t start_ = 0;
};
} // namespace desktop::vms::agent
