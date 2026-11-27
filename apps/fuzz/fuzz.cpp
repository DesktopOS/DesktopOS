/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The service fuzzer
 *   Desktop Fuzzer
 **********************************************************/
#include "calls.h"
#include "fuzzsource.h"

#include <base/clock.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/envelope.h>
#include <base/system/channel.h>
#include <base/system/event.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/pageset.h>
#include <base/system/port.h>
#include <base/system/timer.h>
#include <base/system/vmar.h>
#include <capnp/serialize.h>
#include <deque>
#include <map>
#include <set>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string_view>

#include <device.fuzz.h>
#include <filesystem.fuzz.h>
#include <gpu.fuzz.h>
#include <keys.fuzz.h>
#include <loader.fuzz.h>
#include <logger.fuzz.h>
#include <network.fuzz.h>
#include <open.fuzz.h>
#include <playback.fuzz.h>
#include <power.fuzz.h>
#include <service_registry.fuzz.h>
#include <stats.fuzz.h>
#include <time.fuzz.h>
#include <vfs.fuzz.h>
#include <window.fuzz.h>
#include <wirelessnetworks.fuzz.h>

// Random calls to every interface a bundle reaches, as a bundle: the services it may open, and
// every channel their results return whose schema says what it speaks. See
// fuzzing.md#service-interfaces. With `calls` first, random system calls instead, from calls.cpp
// (fuzzing.md#system-calls).
//
//   Fuzz [--seed N] [--calls N] [--services NAME,...] [--deadline MILLISECONDS] [--verbose]
//   Fuzz calls [--seed N] [--calls N] [--threads N] [--verbose]
//
// Call k draws everything from a generator seeded with the run's seed and k, and the run is logged
// every 256 calls, or every call with --verbose, before it goes out. It ends with how the calls
// went. Whether a service broke is for whoever started it to find, from the crash reporter.
using namespace desktop;
using namespace desktop::fuzz;

namespace {

constexpr uint32_t kTextLimit = 4096;
constexpr size_t kMessageLimit = 64 * 1024;
constexpr size_t kMaximumEndpoints = 48;
constexpr size_t kMaximumKept = 64;

// Strings a service may act on, which random text would rarely hit.
using namespace std::string_view_literals;
constexpr std::string_view kWords[] = {
    ""sv,
    "."sv,
    ".."sv,
    "/"sv,
    "a"sv,
    "../.."sv,
    "/User"sv,
    "/Desktop"sv,
    "vfs"sv,
    "loader"sv,
    "logger"sv,
    "windows"sv,
    "open"sv,
    "network"sv,
    "stats"sv,
    "keys"sv,
    "devices"sv,
    "audio"sv,
    "time"sv,
    "gpu"sv,
    "power"sv,
    "volumes"sv,
    "crashreporter"sv,
    "%s%n%s"sv,
    "Fuzz"sv,
    "a/b"sv,
    "file"sv,
    "\xff\xfe"sv,
    "a\0b"sv,
    "COM1"sv,
    "settings.json"sv,
};

// The services a bundle may use, and what each speaks.
struct Service {
  const char *name;
  const Interface &(*interface)();
};

const Service kServices[] = {
    {"logger", LoggerInterface},
    {"vfs", VfsInterface},
    {"loader", LoaderInterface},
    {"time", TimeInterface},
    {"windows", CompositorInterface},
    {"audio", AudioInterface},
    {"network", NetworkInterface},
    {"stats", StatsInterface},
    {"open", OpenInterface},
    {"keys", KeysInterface},
    {"devices", DeviceRegistryInterface},
    {"wireless", WirelessNetworksInterface},
    {"power.hold", PowerHoldInterface},
};

// Every interface a returned or given channel may speak, by its schema's name.
const Interface &(*const kInterfaces[])() = {
    ServiceRegistryInterface,
    LoggerInterface,
    VfsInterface,
    DirectoryInterface,
    FileInterface,
    FileLocksInterface,
    LoaderInterface,
    TimeInterface,
    CompositorInterface,
    WindowInterface,
    AudioInterface,
    NetworkInterface,
    SocketInterface,
    StatsInterface,
    OpenInterface,
    KeysInterface,
    DeviceRegistryInterface,
    GpuInterface,
    GpuContextInterface,
    GpuResourceInterface,
    WirelessNetworksInterface,
    PowerHoldInterface,
};

const Interface *interfaceNamed(const char *name) {
  if (!name) {
    return nullptr;
  }
  for (auto interface : kInterfaces) {
    if (!strcmp(interface().name, name)) {
      return &interface();
    }
  }
  return nullptr;
}

uint64_t monotonic() {
  return static_cast<uint64_t>(base::MonotonicClock::now().time_since_epoch().count());
}

// SplitMix64, so call k's seed depends only on the run's seed and k.
uint64_t mix(uint64_t seed, uint64_t index) {
  auto value = seed + 0x9e3779b97f4a7c15ull * (index + 1);
  value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
  value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
  return value ^ (value >> 31);
}

void close(Handle handle) {
  if (static_cast<uint64_t>(handle)) {
    (void)base::handleClose(handle);
  }
}

struct Options {
  uint64_t seed = 1;
  uint64_t calls = 1000;
  uint64_t deadline = 1000;
  std::vector<std::string> services;
  bool verbose = false;
};

// A channel the fuzzer calls, and what it speaks. A service's own is opened again if it closes.
struct Endpoint {
  ChannelHandle channel;
  const Interface *interface = nullptr;
  const char *service = nullptr;
};

class Fuzzer : public Source::Handles {
public:
  explicit Fuzzer(const Options &options) : options_(options) {}

  int run();

  Handle attach(ObjectType kind, const char *speaks, Source &source) override;

private:
  // A handle of `kind` the fuzzer makes, or invalid for a kind it cannot.
  Handle make(ObjectType kind, const char *speaks, Source &source);

  // Weakens a handle to some of its rights, keeping kTransfer so it can still be given.
  Handle weaken(Handle handle, Source &source);

  // Keeps an end the fuzzer made a pair of, or a handle a reply gave, closing the oldest past a
  // bound.
  void keep(Handle handle);

  bool open(Endpoint &endpoint);
  void add(ChannelHandle channel, const Interface *interface);
  void call(uint64_t index);

  const Options &options_;
  std::vector<Endpoint> endpoints_;
  std::deque<Handle> kept_;
  uint32_t txid_ = 1;

  // How the calls went: answered, failed with a status, unanswered by the deadline, unanswered with
  // a header a server drops, refused as the channel closed, and not written at all.
  uint64_t answered_ = 0;
  uint64_t failed_ = 0;
  uint64_t unanswered_ = 0;
  uint64_t dropped_ = 0;
  uint64_t closed_ = 0;
  uint64_t unwritten_ = 0;
  std::set<std::string> reached_;
};

Handle Fuzzer::weaken(Handle handle, Source &source) {
  ObjectInfo info = {};
  if (base::objectInfo(handle, &info) != SystemCallError::kSuccess) {
    return handle;
  }
  auto rights = static_cast<uint64_t>(info.rights);
  auto kept = (rights & source.next()) | static_cast<uint64_t>(CommonRights::kTransfer);
  Handle weaker;
  if (base::handleReplace(handle, HandleRights(kept), &weaker) != SystemCallError::kSuccess) {
    return handle;
  }
  return weaker;
}

void Fuzzer::keep(Handle handle) {
  kept_.push_back(handle);
  while (kept_.size() > kMaximumKept) {
    close(kept_.front());
    kept_.pop_front();
  }
}

Handle Fuzzer::make(ObjectType kind, const char *speaks, Source &source) {
  Handle made;
  switch (kind) {
  case ObjectType::kChannel: {
    // Another handle to a channel the fuzzer calls that speaks what the field asks, or one end of a
    // new pair, whose other end the fuzzer keeps and never reads.
    std::vector<size_t> speaking;
    for (size_t index = 0; index < endpoints_.size(); ++index) {
      if (speaks && endpoints_[index].interface &&
          !strcmp(endpoints_[index].interface->name, speaks)) {
        speaking.push_back(index);
      }
    }
    if (!speaking.empty() && !source.oneIn(4)) {
      auto &endpoint = endpoints_[speaking[source.below(speaking.size())]];
      if (base::handleDuplicate(endpoint.channel, kSameRights, &made) ==
          SystemCallError::kSuccess) {
        return made;
      }
    }
    ChannelHandle one, other;
    if (base::channelCreate(&one, &other) != SystemCallError::kSuccess) {
      return {};
    }
    keep(other);
    return one;
  }
  case ObjectType::kPageset: {
    static constexpr size_t kSizes[] = {4096, 65536, 1 << 20};
    PagesetHandle pageset;
    if (base::pagesetCreate(kSizes[source.below(3)], 0, &pageset) == SystemCallError::kSuccess) {
      return pageset;
    }
    return {};
  }
  case ObjectType::kPort: {
    PortHandle port;
    return base::portCreate(&port) == SystemCallError::kSuccess ? port : PortHandle();
  }
  case ObjectType::kTimer: {
    TimerHandle timer;
    return base::timerCreate(&timer) == SystemCallError::kSuccess ? timer : TimerHandle();
  }
  case ObjectType::kEvent: {
    EventHandle one, other;
    if (base::eventCreate(&one, &other) != SystemCallError::kSuccess) {
      return {};
    }
    keep(other);
    return one;
  }
  case ObjectType::kVmar: {
    uintptr_t start = 0;
    VmarHandle vmar;
    return base::vmarReserve(kCurrentAddressSpace, 16 * 4096, 0, &start, &vmar) ==
                   SystemCallError::kSuccess
               ? vmar
               : VmarHandle();
  }
  // The fuzzer's own process, thread and address space, without the rights to end, change or
  // write them, which would only end the run.
  case ObjectType::kProcess: {
    auto rights = static_cast<uint64_t>(ProcessRights::kTransfer | ProcessRights::kDuplicate |
                                        ProcessRights::kObserve | ProcessRights::kCharge |
                                        ProcessRights::kInspect);
    return base::handleDuplicate(kCurrentProcess, HandleRights(rights), &made) ==
                   SystemCallError::kSuccess
               ? made
               : Handle();
  }
  case ObjectType::kThread: {
    auto rights = static_cast<uint64_t>(ThreadRights::kTransfer | ThreadRights::kObserve);
    return base::handleDuplicate(kCurrentThread, HandleRights(rights), &made) ==
                   SystemCallError::kSuccess
               ? made
               : Handle();
  }
  case ObjectType::kAddressSpace: {
    auto rights = static_cast<uint64_t>(AddressSpaceRights::kTransfer |
                                        AddressSpaceRights::kObserve | AddressSpaceRights::kRead);
    return base::handleDuplicate(kCurrentAddressSpace, HandleRights(rights), &made) ==
                   SystemCallError::kSuccess
               ? made
               : Handle();
  }
  default:
    return {};
  }
}

Handle Fuzzer::attach(ObjectType kind, const char *speaks, Source &source) {
  static constexpr ObjectType kMade[] = {
      ObjectType::kChannel, ObjectType::kPageset, ObjectType::kPort,
      ObjectType::kTimer,   ObjectType::kEvent,   ObjectType::kVmar,
      ObjectType::kProcess, ObjectType::kThread,  ObjectType::kAddressSpace};

  // One in eight of another kind, and every field of a kind the fuzzer cannot make, or of any.
  auto chosen = kind;
  if ((kind == ObjectType::kNone) || source.oneIn(8) ||
      std::find(std::begin(kMade), std::end(kMade), kind) == std::end(kMade)) {
    chosen = kMade[source.below(std::size(kMade))];
  }
  auto handle = make(chosen, speaks, source);
  if (static_cast<uint64_t>(handle) && source.oneIn(4)) {
    handle = weaken(handle, source);
  }
  return handle;
}

bool Fuzzer::open(Endpoint &endpoint) {
  close(endpoint.channel);
  endpoint.channel = {};
  auto opened = base::openService(endpoint.service);
  if (!opened.ok()) {
    return false;
  }
  endpoint.channel = opened.handles.service.release();
  return true;
}

void Fuzzer::add(ChannelHandle channel, const Interface *interface) {
  reached_.insert(interface->name);
  if (endpoints_.size() < kMaximumEndpoints) {
    endpoints_.push_back(Endpoint{channel, interface, nullptr});
    return;
  }

  // Full: a channel a result returned gives way, never a service's own.
  for (size_t tries = 0; tries < endpoints_.size(); ++tries) {
    auto &endpoint = endpoints_[mix(static_cast<uint64_t>(channel), tries) % endpoints_.size()];
    if (!endpoint.service) {
      close(endpoint.channel);
      endpoint = Endpoint{channel, interface, nullptr};
      return;
    }
  }
  close(channel);
}

void Fuzzer::call(uint64_t index) {
  Source source(mix(options_.seed, index), *this);
  auto at = source.below(endpoints_.size());
  auto &endpoint = endpoints_[at];
  if (!static_cast<uint64_t>(endpoint.channel) && (!endpoint.service || !open(endpoint))) {
    return;
  }

  // One call in 64 to an ordinal past the interface's last.
  const auto &interface = *endpoint.interface;
  auto ordinal = static_cast<uint16_t>(source.below(interface.count + (source.oneIn(64) ? 2 : 0)));
  const Method *method = ordinal < interface.count ? &interface.methods[ordinal] : nullptr;

  capnp::MallocMessageBuilder message;
  try {
    if (method) {
      method->build(message, source);
    } else {
      message.initRoot<capnp::AnyPointer>();
    }
  } catch (const kj::Exception &) {
    // Drawn values the builder refused, such as a list too long for a segment.
  }

  if (options_.verbose) {
    base::logInfo("Fuzz: call %llu: %s.%s (%u) with %zu handle(s)",
                  static_cast<unsigned long long>(index), interface.name,
                  method ? method->name : "?", ordinal, source.attached().size());
  }

  // The header as a generated client writes it, now and then wrong in one way: another interface,
  // a one-way call answered as a call or the reverse, unknown flags.
  base::rpc::MessageHeader header = {};
  header.txid = txid_++;
  header.magic = base::rpc::kMagic;
  header.interfaceId = interface.id;
  header.ordinal = ordinal;
  // A header a server drops rather than answers, which is no hang if the call goes unanswered.
  auto oneWay = method && method->oneWay;
  auto intact = true;
  if (source.oneIn(64)) {
    header.interfaceId = kInterfaces[source.below(std::size(kInterfaces))]().id;
    intact = header.interfaceId == interface.id;
  }
  if (source.oneIn(64)) {
    oneWay = !oneWay;
    intact = false;
  }
  if (source.oneIn(128)) {
    header.flags = static_cast<base::rpc::MessageFlags>(source.next() & 0xff);
    intact = intact && (header.flags == base::rpc::MessageFlags::kNone);
  }
  header.kind = oneWay ? base::rpc::MessageKind::kOneWay : base::rpc::MessageKind::kCall;
  if (oneWay) {
    header.txid = 0;
  }

  auto words = capnp::messageToFlatArray(message);
  std::vector<uint8_t> bytes(sizeof(header) + words.asBytes().size());
  memcpy(bytes.data(), &header, sizeof(header));
  memcpy(bytes.data() + sizeof(header), words.asBytes().begin(), words.asBytes().size());

  // One message in 32 cut short, padded or with a byte changed.
  if (source.oneIn(32) && bytes.size() > sizeof(header)) {
    switch (source.below(3)) {
    case 0:
      bytes.resize(sizeof(header) + source.below(bytes.size() - sizeof(header)));
      break;
    case 1:
      bytes.resize(bytes.size() + 8 * (1 + source.below(16)), 0xa5);
      break;
    default:
      bytes[sizeof(header) + source.below(bytes.size() - sizeof(header))] ^=
          static_cast<uint8_t>(1 + source.below(255));
      break;
    }
  }

  auto &handles = source.attached();
  if (source.oneIn(32)) {
    if (auto extra = make(ObjectType::kEvent, nullptr, source); static_cast<uint64_t>(extra)) {
      handles.push_back(extra);
    }
  }
  if (bytes.size() > kMessageLimit && !source.oneIn(8)) {
    bytes.resize(kMessageLimit);
  }

  if (oneWay) {
    auto status = base::channelWrite(endpoint.channel, bytes.data(), bytes.size(), handles.data(),
                                     handles.size());
    if (status != SystemCallError::kSuccess) {
      for (auto handle : handles) {
        close(handle);
      }
      if (status == SystemCallError::kPeerClosed) {
        ++closed_;
        close(endpoint.channel);
        endpoint.channel = {};
      } else {
        ++unwritten_;
      }
      return;
    }
    ++answered_;
    return;
  }

  std::vector<uint8_t> reply(kMessageLimit);
  HandleInfo replied[base::rpc::kMaxMessageHandles] = {};
  ChannelCallArguments arguments = {};
  arguments.bytes = bytes.data();
  arguments.size = bytes.size();
  arguments.handles = handles.data();
  arguments.handleCount = handles.size();
  arguments.replyBytes = reply.data();
  arguments.replySize = reply.size();
  arguments.replyHandles = replied;
  arguments.replyHandleCount = std::size(replied);
  auto status =
      base::channelCall(endpoint.channel, &arguments, monotonic() + options_.deadline * 1000000);
  if (!arguments.written) {
    for (auto handle : handles) {
      close(handle);
    }
  }

  if (status == SystemCallError::kTimedOut) {
    // A call some services hold until something happens, or one that never ends, or one whose
    // header the server dropped. The channel is let go, so a late answer reaches nobody.
    if (intact) {
      ++unanswered_;
      base::logInfo("Fuzz: call %llu, %s.%s, was not answered within %llu ms.",
                    static_cast<unsigned long long>(index), interface.name,
                    method ? method->name : "?",
                    static_cast<unsigned long long>(options_.deadline));
    } else {
      ++dropped_;
    }
    close(endpoint.channel);
    endpoint.channel = {};
    if (!endpoint.service) {
      endpoints_.erase(endpoints_.begin() + static_cast<ptrdiff_t>(at));
    }
    return;
  }
  if (status == SystemCallError::kPeerClosed) {
    ++closed_;
    close(endpoint.channel);
    endpoint.channel = {};
    if (!endpoint.service) {
      endpoints_.erase(endpoints_.begin() + static_cast<ptrdiff_t>(at));
    }
    return;
  }
  if (status != SystemCallError::kSuccess) {
    ++unwritten_;
    return;
  }

  base::rpc::MessageHeader answer = {};
  auto handled = std::min(arguments.replyHandleCount, std::size(replied));
  std::vector<const char *> speaks;
  if (arguments.replySize >= sizeof(answer)) {
    memcpy(&answer, reply.data(), sizeof(answer));
  }
  auto ok =
      (arguments.replySize >= sizeof(answer)) &&
      !(static_cast<uint8_t>(answer.flags) & static_cast<uint8_t>(base::rpc::MessageFlags::kError));
  ok ? ++answered_ : ++failed_;
  if (ok && method && ((arguments.replySize - sizeof(answer)) % sizeof(capnp::word) == 0)) {
    try {
      kj::ArrayPtr<const capnp::word> payload(
          reinterpret_cast<const capnp::word *>(reply.data() + sizeof(answer)),
          (arguments.replySize - sizeof(answer)) / sizeof(capnp::word));
      capnp::FlatArrayMessageReader reader(payload);
      method->results(reader, speaks);
    } catch (const kj::Exception &) {
      speaks.clear();
    }
  }

  // Channels a result says what they speak join the calls; everything else is kept to be given
  // back to some service later.
  for (size_t index = 0; index < handled; ++index) {
    const auto &info = replied[index];
    const auto *speaking = (index < speaks.size()) ? interfaceNamed(speaks[index]) : nullptr;
    if ((info.type == ObjectType::kChannel) && speaking) {
      add(ChannelHandle(static_cast<uint64_t>(info.handle)), speaking);
    } else {
      keep(info.handle);
    }
  }
}

int Fuzzer::run() {
  for (const auto &service : kServices) {
    auto wanted = options_.services.empty() ||
                  std::find(options_.services.begin(), options_.services.end(), service.name) !=
                      options_.services.end();
    if (!wanted) {
      continue;
    }
    Endpoint endpoint{ChannelHandle(), &service.interface(), service.name};
    if (open(endpoint)) {
      reached_.insert(endpoint.interface->name);
      endpoints_.push_back(endpoint);
    }
  }
  if (endpoints_.empty()) {
    base::logError("Fuzz: no service could be opened.");
    return 1;
  }

  base::logInfo("Fuzz: seed %llu, %llu call(s) over %zu service(s).",
                static_cast<unsigned long long>(options_.seed),
                static_cast<unsigned long long>(options_.calls), endpoints_.size());
  for (uint64_t index = 0; index < options_.calls; ++index) {
    if (!options_.verbose && !(index % 256)) {
      base::logInfo("Fuzz: calls %llu to %llu.", static_cast<unsigned long long>(index),
                    static_cast<unsigned long long>(std::min(index + 256, options_.calls) - 1));
    }
    if (endpoints_.empty()) {
      break;
    }
    call(index);
  }

  std::string reached;
  for (const auto &name : reached_) {
    reached += (reached.empty() ? "" : ", ") + name;
  }
  base::logInfo("Fuzz: %llu answered, %llu failed, %llu unanswered, %llu dropped, %llu closed, "
                "%llu not written. Reached %s.",
                static_cast<unsigned long long>(answered_),
                static_cast<unsigned long long>(failed_),
                static_cast<unsigned long long>(unanswered_),
                static_cast<unsigned long long>(dropped_), static_cast<unsigned long long>(closed_),
                static_cast<unsigned long long>(unwritten_), reached.c_str());
  return 0;
}

bool parse(int argc, char **argv, Options &options) {
  for (int at = 1; at < argc; ++at) {
    std::string argument = argv[at];
    auto value = [&](uint64_t &into) {
      if (at + 1 >= argc) {
        return false;
      }
      into = strtoull(argv[++at], nullptr, 0);
      return true;
    };
    if (argument == "--seed") {
      if (!value(options.seed)) {
        return false;
      }
    } else if (argument == "--calls") {
      if (!value(options.calls)) {
        return false;
      }
    } else if (argument == "--deadline") {
      if (!value(options.deadline)) {
        return false;
      }
    } else if (argument == "--services") {
      if (at + 1 >= argc) {
        return false;
      }
      std::string list = argv[++at];
      for (size_t start = 0; start <= list.size();) {
        auto end = list.find(',', start);
        end = (end == std::string::npos) ? list.size() : end;
        if (end > start) {
          options.services.push_back(list.substr(start, end - start));
        }
        start = end + 1;
      }
    } else if (argument == "--verbose") {
      options.verbose = true;
    } else {
      return false;
    }
  }
  return true;
}
} // namespace

namespace desktop::fuzz {

std::string Source::text() {
  std::string text;
  switch (below(8)) {
  case 0:
  case 1:
    text = kWords[below(std::size(kWords))];
    break;
  case 2:
    for (auto count = below(4) + 1; count; --count) {
      text += kWords[below(std::size(kWords))];
      text += '/';
    }
    break;
  case 3:
    text.assign(drawn_ < kMessageLimit / 2 ? 255 + below(kTextLimit) : 1, 'a');
    break;
  case 4:
    for (auto count = below(32); count; --count) {
      text += static_cast<char>(next());
    }
    break;
  default:
    for (auto count = below(12) + 1; count; --count) {
      text += static_cast<char>('a' + below(26));
    }
    break;
  }
  drawn_ += text.size();
  return text;
}

std::vector<uint8_t> Source::data() {
  std::vector<uint8_t> bytes(oneIn(8) && drawn_ < kMessageLimit / 2 ? 4096 + below(4096)
                                                                    : below(64));
  for (auto &byte : bytes) {
    byte = static_cast<uint8_t>(next());
  }
  drawn_ += bytes.size();
  return bytes;
}

uint32_t Source::count(unsigned depth) {
  if (drawn_ >= kMessageLimit / 2 || depth > 4) {
    return static_cast<uint32_t>(below(2));
  }
  auto count = oneIn(16) ? static_cast<uint32_t>(below(1024)) : static_cast<uint32_t>(below(5));
  drawn_ += count * 8;
  return count;
}

uint32_t Source::handle(ObjectType kind, const char *speaks) {
  if (oneIn(16)) {
    return base::rpc::kHandleAbsent;
  }
  if (oneIn(128)) {
    return static_cast<uint32_t>(next());
  }
  auto handle = handles_.attach(kind, speaks, *this);
  if (!static_cast<uint64_t>(handle)) {
    return base::rpc::kHandleAbsent;
  }
  attached_.push_back(handle);
  return base::rpc::kHandlePresent;
}
} // namespace desktop::fuzz

int main(int argc, char **argv) {
  if ((argc > 1) && !strcmp(argv[1], "calls")) {
    uint64_t seed = 1, calls = 1000, threads = 2;
    auto verbose = false;
    for (int at = 2; at < argc; ++at) {
      std::string argument = argv[at];
      auto *into = (argument == "--seed")      ? &seed
                   : (argument == "--calls")   ? &calls
                   : (argument == "--threads") ? &threads
                                               : nullptr;
      if (into && (at + 1 < argc)) {
        *into = strtoull(argv[++at], nullptr, 0);
      } else if (argument == "--verbose") {
        verbose = true;
      } else {
        fprintf(stderr, "usage: Fuzz calls [--seed N] [--calls N] [--threads N] [--verbose]\n");
        return 2;
      }
    }
    return fuzzCalls(seed, calls, static_cast<unsigned>(threads), verbose);
  }

  Options options;
  if (!parse(argc, argv, options)) {
    fprintf(stderr, "usage: Fuzz [--seed N] [--calls N] [--services NAME,...] "
                    "[--deadline MILLISECONDS] [--verbose]\n");
    return 2;
  }
  Fuzzer fuzzer(options);
  return fuzzer.run();
}
