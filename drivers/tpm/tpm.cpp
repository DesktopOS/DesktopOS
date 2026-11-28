/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   TPM driver
 *   Desktop Drivers
 **********************************************************/
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/random.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <chrono>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string.h>
#include <string>
#include <tpm.capnp.h>
#include <tpm.rpc.h>
#include <vector>

// A TPM 2.0 on the FIFO interface of the TCG PC Client Platform TPM Profile (PTP) specification:
// the discrete TPM a PC describes as MSFT0101 at 0xFED40000, QEMU's tpm-tis on the PC, and its
// tpm-tis-device on the virt board. It carries whole commands for its callers, one connection at a
// time, and itself starts the TPM, seeds the kernel's generator from it, and shuts it down before
// the machine stops or sleeps. It polls: neither QEMU board describes the TPM's interrupt. See
// drivers/tpm.md.
namespace desktop {
namespace {
using namespace std::chrono_literals;

constexpr size_t kPageSize = 0x1000;

// Locality 0's registers, the only locality software after the firmware uses. Each locality has a
// page of its own, five in all.
constexpr size_t kLocalitySize = 0x1000;
constexpr size_t kAccess = 0x00;
constexpr size_t kStatus = 0x18;
constexpr size_t kDataFifo = 0x24;
constexpr size_t kInterfaceId = 0x30;
constexpr size_t kVendorDevice = 0xf00;
constexpr size_t kRevision = 0xf04;

// TPM_ACCESS.
constexpr uint8_t kAccessValid = 0x80;
constexpr uint8_t kAccessActive = 0x20;
constexpr uint8_t kAccessRequest = 0x02;

// TPM_STS: its low byte, then the burst count in the next two.
constexpr uint32_t kStatusValid = 0x80;
constexpr uint32_t kCommandReady = 0x40;
constexpr uint32_t kGo = 0x20;
constexpr uint32_t kDataAvailable = 0x10;
constexpr uint32_t kExpect = 0x08;

// TPM_INTERFACE_ID's low four bits. The FIFO interface is 0 as the PTP defines it and 15 as TIS
// 1.3 did; a TPM that answers on the Command Response Buffer interface instead is 1.
constexpr uint32_t kInterfaceTypeMask = 0xf;
constexpr uint32_t kInterfaceCrb = 1;

// How long each step may take, from the PTP's TIMEOUT_A for the locality and TIMEOUT_B for
// commandReady, with its 200 ms TIMEOUT_C for stsValid raised to TIMEOUT_A's, as Linux allows slow
// parts. A command itself may take up to kCommandTimeout: the specification gives no bound, and a
// discrete TPM making an RSA key can take most of a minute.
constexpr auto kLocalityTimeout = 750ms;
constexpr auto kReadyTimeout = 2s;
constexpr auto kValidTimeout = 750ms;
constexpr auto kCommandTimeout = 120s;

// How long a command the TPM asks to have sent again is sent again for.
constexpr auto kRetryFor = 10s;

// The longest command or response carried, the usual TPM_PT_MAX_COMMAND_SIZE and RESPONSE_SIZE.
constexpr size_t kMaxMessage = 4096;
constexpr size_t kHeader = 10;

// What the driver itself sends: TPM2_Startup and TPM2_Shutdown with their two kinds,
// TPM2_GetRandom, and TPM2_GetCapability and TPM2_FlushContext to empty the TPM of what a
// connection left.
constexpr uint16_t kNoSessions = 0x8001;
constexpr uint32_t kStartup = 0x144;
constexpr uint32_t kShutdown = 0x145;
constexpr uint32_t kFlushContext = 0x165;
constexpr uint32_t kGetCapability = 0x17a;
constexpr uint32_t kGetRandom = 0x17b;
constexpr uint16_t kClear = 0;
constexpr uint16_t kState = 1;
constexpr uint32_t kCapabilityHandles = 1;
constexpr uint32_t kTransientFirst = 0x80000000;
constexpr uint32_t kLoadedSessionFirst = 0x02000000;

// Response codes: TPM_RC_INITIALIZE, which Startup answers when the firmware started the TPM
// already, and TPM_RC_TESTING and TPM_RC_RETRY, which ask for the command again.
constexpr uint32_t kSuccess = 0;
constexpr uint32_t kInitialize = 0x100;
constexpr uint32_t kTesting = 0x90a;
constexpr uint32_t kRetry = 0x922;

// Bytes given to the kernel's generator at bind: the most one TPM2_GetRandom gives with SHA-256 as
// the TPM's largest digest. See kernel/random.md.
constexpr uint16_t kSeedBytes = 32;

uint16_t get16(const uint8_t *at) { return static_cast<uint16_t>((at[0] << 8) | at[1]); }

uint32_t get32(const uint8_t *at) {
  return (static_cast<uint32_t>(at[0]) << 24) | (static_cast<uint32_t>(at[1]) << 16) |
         (static_cast<uint32_t>(at[2]) << 8) | at[3];
}

void put16(std::vector<uint8_t> &into, uint16_t value) {
  into.push_back(static_cast<uint8_t>(value >> 8));
  into.push_back(static_cast<uint8_t>(value));
}

void put32(std::vector<uint8_t> &into, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    into.push_back(static_cast<uint8_t>(value >> shift));
  }
}

// A command without sessions: its header, its code and then what `parameters` appended, with the
// size filled in.
template <typename Parameters> std::vector<uint8_t> command(uint32_t code, Parameters parameters) {
  std::vector<uint8_t> built;
  put16(built, kNoSessions);
  put32(built, 0);
  put32(built, code);
  parameters(built);
  auto size = static_cast<uint32_t>(built.size());
  for (int at = 0; at < 4; ++at) {
    built[2 + at] = static_cast<uint8_t>(size >> (24 - 8 * at));
  }
  return built;
}

uint32_t responseCode(const std::vector<uint8_t> &response) {
  return (response.size() >= kHeader) ? get32(response.data() + 6) : ~0u;
}

class Tpm {
public:
  explicit Tpm(base::Executor &executor)
      : executor_(executor), exchanging_(executor), released_(executor), resumed_(executor) {}

  // Maps locality 0 and reads what the TPM says it is. False, having said why, for one this does
  // not drive.
  bool attach(const std::string &name, ::Device::Reader description, PagesetHandle pages) {
    name_ = name;
    pages_ = base::Pageset(pages);
    auto offset = static_cast<size_t>(description.getRegisterOffset());
    auto size = static_cast<size_t>(description.getRegisterSize());
    if (!pages_.valid() || (size < kLocalitySize)) {
      base::logWarning("Declining %s: it arrived without a locality's registers.", name.c_str());
      return false;
    }

    // Strongly uncacheable: every access must reach the TPM as it was made, a byte to the FIFO as a
    // byte, and a status read the driver is waiting on must not come from a cache.
    auto extent = (offset + kLocalitySize + kPageSize - 1) & ~(kPageSize - 1);
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
    registers_ = reinterpret_cast<volatile uint8_t *>(
                     mapping_.map(pages_, extent, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, mapping_.start())) +
                 offset;

    auto identity = read32(kVendorDevice);
    if (!identity || (identity == ~0u)) {
      base::logInfo("Declining %s: no TPM answers there.", name.c_str());
      return false;
    }
    vendor_ = static_cast<uint16_t>(identity);
    device_ = static_cast<uint16_t>(identity >> 16);
    revision_ = read8(kRevision);

    if ((read32(kInterfaceId) & kInterfaceTypeMask) == kInterfaceCrb) {
      base::logInfo("Declining %s: the TPM from vendor %04x speaks the Command Response Buffer "
                    "interface, which this driver does not.",
                    name.c_str(), vendor_);
      return false;
    }
    return true;
  }

  // Starts the TPM if the firmware has not, flushes what a driver before this one left loaded, and
  // seeds the kernel's generator. False for a TPM that does not answer as a TPM 2.0.
  base::Async<bool> start() {
    std::vector<uint8_t> response;
    auto sent = co_await submit(
        command(kStartup, [](std::vector<uint8_t> &into) { put16(into, kClear); }), response);
    if (sent != SystemCallError::kSuccess) {
      base::logWarning("Declining %s: the TPM did not answer (%ld).", name_.c_str(),
                       static_cast<long>(sent));
      co_return false;
    }

    // A TPM 1.2 answers a TPM 2.0 command with its own tag, 0x00c4.
    if (get16(response.data()) != kNoSessions) {
      base::logInfo("Declining %s: the TPM from vendor %04x is not a TPM 2.0.", name_.c_str(),
                    vendor_);
      co_return false;
    }
    auto code = responseCode(response);
    if ((code != kSuccess) && (code != kInitialize)) {
      base::logWarning("Declining %s: TPM2_Startup failed with %#x.", name_.c_str(), code);
      co_return false;
    }

    co_await flush();
    co_await seed();
    base::logInfo("Took %s: a TPM 2.0 from vendor %04x, device %04x, revision %u%s.", name_.c_str(),
                  vendor_, device_, revision_,
                  (code == kInitialize) ? ", started by the firmware" : "");
    co_return true;
  }

  // One command and its response, sent again while the TPM asks for that. One at a time, and none
  // while the machine sleeps.
  base::Async<SystemCallError> submit(const std::vector<uint8_t> &command,
                                      std::vector<uint8_t> &response) {
    while (suspended_) {
      co_await resumed_;
    }
    auto held = co_await exchanging_.lock();
    auto until = base::MonotonicClock::now() + kRetryFor;
    for (;;) {
      auto status = co_await exchange(command, response);
      auto code = responseCode(response);
      if ((status != SystemCallError::kSuccess) || ((code != kRetry) && (code != kTesting)) ||
          (base::MonotonicClock::now() >= until)) {
        co_return status;
      }
      co_await sleep(20ms);
    }
  }

  // Waits until no other connection holds the TPM, and takes it for `owner`.
  base::Async<bool> take(const void *owner) {
    while (owner_ && (owner_ != owner)) {
      co_await released_;
    }
    owner_ = owner;
    co_return true;
  }

  // Flushes what `owner` left loaded, if it held the TPM, and lets the next connection take it.
  base::Task release(const void *owner) {
    if (owner_ != owner) {
      co_return;
    }
    co_await flush();
    owner_ = nullptr;
    released_.notify();
  }

  // Before the machine stops: TPM2_Shutdown(CLEAR), so the TPM records an orderly shutdown and does
  // not count it as an attack on whatever was authorized since it started. A later command still
  // runs, which costs only that.
  base::Async<bool> prepareToStop() { co_return co_await shutdown(kClear); }

  // Before it sleeps: TPM2_Shutdown(STATE), which the firmware's TPM2_Startup(STATE) on waking
  // resumes from. Commands wait from here until resume.
  base::Async<bool> suspend() {
    auto done = co_await shutdown(kState);
    suspended_ = true;
    co_return done;
  }

  // Once awake: TPM2_Startup(CLEAR) for a TPM the firmware did not start, which answers
  // TPM_RC_INITIALIZE to one it did.
  base::Async<bool> resume() {
    suspended_ = false;
    resumed_.notify();
    std::vector<uint8_t> response;
    auto sent = co_await submit(
        command(kStartup, [](std::vector<uint8_t> &into) { put16(into, kClear); }), response);
    auto code = responseCode(response);
    if ((sent != SystemCallError::kSuccess) || ((code != kSuccess) && (code != kInitialize))) {
      base::logWarning("%s did not start again after waking (%ld, %#x).", name_.c_str(),
                       static_cast<long>(sent), code);
      co_return false;
    }
    co_return true;
  }

private:
  uint8_t read8(size_t offset) const { return registers_[offset]; }
  void write8(size_t offset, uint8_t value) { registers_[offset] = value; }
  uint32_t read32(size_t offset) const {
    return *reinterpret_cast<volatile const uint32_t *>(registers_ + offset);
  }
  uint32_t burstCount() const { return (read32(kStatus) >> 8) & 0xffff; }

  base::Async<bool> sleep(std::chrono::nanoseconds delay) {
    if (!timer_.valid()) {
      timer_ = base::Timer::create();
    }
    timer_.setAfter(delay, delay / 4);
    co_return co_await base::Awaitable(executor_, timer_.handle()) == SystemCallError::kSuccess;
  }

  // Polls `done` until it holds or `limit` has passed, sleeping a tenth of the time so far between
  // reads, from 50 µs up to 20 ms.
  template <typename Done> base::Async<bool> poll(Done done, std::chrono::nanoseconds limit) {
    auto start = base::MonotonicClock::now();
    for (;;) {
      if (done()) {
        co_return true;
      }
      auto elapsed = base::MonotonicClock::now() - start;
      if (elapsed >= limit) {
        co_return done();
      }
      std::chrono::nanoseconds delay =
          std::clamp<std::chrono::nanoseconds>(elapsed / 10, 50us, 20ms);
      if (!co_await sleep(delay)) {
        co_return false;
      }
    }
  }

  base::Async<bool> waitStatus(uint32_t mask, uint32_t wanted, std::chrono::nanoseconds limit) {
    co_return co_await poll([this, mask, wanted] { return (read32(kStatus) & mask) == wanted; },
                            limit);
  }

  // One exchange over the FIFO, in the PTP's order: the locality, commandReady, the command in
  // bursts with Expect checked before and after its last byte, tpmGo, then the response once
  // dataAvail says it is there, and commandReady again, which ends the command, and the locality
  // given back.
  base::Async<SystemCallError> exchange(const std::vector<uint8_t> &command,
                                        std::vector<uint8_t> &response) {
    response.clear();
    write8(kAccess, kAccessRequest);
    if (!co_await poll(
            [this] {
              return (read8(kAccess) & (kAccessValid | kAccessActive)) ==
                     (kAccessValid | kAccessActive);
            },
            kLocalityTimeout)) {
      base::logWarning("%s did not give locality 0.", name_.c_str());
      co_return SystemCallError::kTimedOut;
    }

    auto status = co_await send(command);
    if (status == SystemCallError::kSuccess) {
      status = co_await receive(response);
    }
    write8(kStatus, kCommandReady);
    write8(kAccess, kAccessActive);
    co_return status;
  }

  base::Async<SystemCallError> send(const std::vector<uint8_t> &command) {
    write8(kStatus, kCommandReady);
    if (!co_await waitStatus(kCommandReady, kCommandReady, kReadyTimeout)) {
      base::logWarning("%s did not become ready for a command.", name_.c_str());
      co_return SystemCallError::kTimedOut;
    }

    size_t at = 0;
    while (at + 1 < command.size()) {
      auto burst = burstCount();
      if (!burst) {
        if (!co_await poll([this] { return burstCount() != 0; }, kValidTimeout)) {
          co_return SystemCallError::kTimedOut;
        }
        continue;
      }
      auto count = std::min<size_t>(burst, command.size() - 1 - at);
      for (size_t i = 0; i < count; ++i) {
        write8(kDataFifo, command[at++]);
      }
    }
    if (!co_await waitStatus(kStatusValid | kExpect, kStatusValid | kExpect, kValidTimeout)) {
      base::logWarning("%s stopped expecting a command before its last byte.", name_.c_str());
      co_return SystemCallError::kTimedOut;
    }
    write8(kDataFifo, command.back());
    if (!co_await waitStatus(kStatusValid | kExpect, kStatusValid, kValidTimeout)) {
      base::logWarning("%s expected more of a command than was sent.", name_.c_str());
      co_return SystemCallError::kTimedOut;
    }
    write8(kStatus, kGo);
    co_return SystemCallError::kSuccess;
  }

  // Reads `count` more bytes of the response in bursts.
  base::Async<bool> read(std::vector<uint8_t> &into, size_t count) {
    while (count) {
      auto burst = burstCount();
      if (!burst) {
        if (!co_await poll([this] { return burstCount() != 0; }, kValidTimeout)) {
          co_return false;
        }
        continue;
      }
      auto taken = std::min<size_t>(burst, count);
      for (size_t i = 0; i < taken; ++i) {
        into.push_back(read8(kDataFifo));
      }
      count -= taken;
    }
    co_return true;
  }

  base::Async<SystemCallError> receive(std::vector<uint8_t> &response) {
    if (!co_await waitStatus(kStatusValid | kDataAvailable, kStatusValid | kDataAvailable,
                             kCommandTimeout)) {
      base::logWarning("%s did not answer a command in time.", name_.c_str());
      co_return SystemCallError::kTimedOut;
    }
    if (!co_await read(response, kHeader)) {
      co_return SystemCallError::kTimedOut;
    }
    auto size = get32(response.data() + 2);
    if ((size < kHeader) || (size > kMaxMessage)) {
      base::logWarning("%s answered with a response of %u bytes.", name_.c_str(), size);
      co_return SystemCallError::kUnexpected;
    }
    if (!co_await read(response, size - kHeader)) {
      co_return SystemCallError::kTimedOut;
    }
    if (!co_await waitStatus(kStatusValid, kStatusValid, kValidTimeout) ||
        (read32(kStatus) & kDataAvailable)) {
      base::logWarning("%s had more to say than its response's size.", name_.c_str());
      co_return SystemCallError::kUnexpected;
    }
    co_return SystemCallError::kSuccess;
  }

  // Flushes every transient object and loaded session, which only the connection holding the TPM
  // or a driver before this one can have left. No caller keeps anything in the TPM across
  // connections; the storage root key Lock uses is made again each time (services/lock.md).
  base::Async<bool> flush() {
    for (auto first : {kTransientFirst, kLoadedSessionFirst}) {
      std::vector<uint8_t> response;
      auto sent = co_await submit(command(kGetCapability,
                                          [first](std::vector<uint8_t> &into) {
                                            put32(into, kCapabilityHandles);
                                            put32(into, first);
                                            put32(into, 64);
                                          }),
                                  response);

      // The header, moreData, the capability and a TPML_HANDLE's count, then the handles.
      if ((sent != SystemCallError::kSuccess) || (responseCode(response) != kSuccess) ||
          (response.size() < kHeader + 9)) {
        continue;
      }
      auto count = get32(response.data() + kHeader + 5);
      for (uint32_t at = 0; (at < count) && (kHeader + 9 + 4 * (at + 1) <= response.size()); ++at) {
        auto handle = get32(response.data() + kHeader + 9 + 4 * at);
        if ((handle >> 24) != (first >> 24)) {
          break;
        }
        std::vector<uint8_t> flushed;
        (void)co_await submit(
            command(kFlushContext, [handle](std::vector<uint8_t> &into) { put32(into, handle); }),
            flushed);
      }
    }
    co_return true;
  }

  // Adds kSeedBytes of the TPM's to the kernel's generator.
  base::Async<bool> seed() {
    std::vector<uint8_t> response;
    auto sent = co_await submit(
        command(kGetRandom, [](std::vector<uint8_t> &into) { put16(into, kSeedBytes); }), response);
    if ((sent != SystemCallError::kSuccess) || (responseCode(response) != kSuccess) ||
        (response.size() < kHeader + 2)) {
      base::logWarning("%s gave no random numbers.", name_.c_str());
      co_return false;
    }
    auto length = std::min<size_t>(get16(response.data() + kHeader), response.size() - kHeader - 2);
    auto added = base::randomAdd(base::systemHandle(), response.data() + kHeader + 2, length);
    memset(response.data(), 0, response.size());
    if (added != SystemCallError::kSuccess) {
      base::logError("The kernel rejected %s's random numbers (%ld).", name_.c_str(),
                     static_cast<long>(added));
    }
    co_return added == SystemCallError::kSuccess;
  }

  base::Async<bool> shutdown(uint16_t kind) {
    std::vector<uint8_t> response;
    auto sent = co_await submit(
        command(kShutdown, [kind](std::vector<uint8_t> &into) { put16(into, kind); }), response);
    auto code = responseCode(response);
    if ((sent != SystemCallError::kSuccess) || (code != kSuccess)) {
      base::logWarning("%s did not shut down (%ld, %#x).", name_.c_str(), static_cast<long>(sent),
                       code);
      co_return false;
    }
    co_return true;
  }

  base::Executor &executor_;
  std::string name_;
  base::Pageset pages_;
  base::Vmar mapping_;
  volatile uint8_t *registers_ = nullptr;
  uint16_t vendor_ = 0;
  uint16_t device_ = 0;
  uint8_t revision_ = 0;
  base::Timer timer_;

  // One exchange at a time, the driver's own included.
  base::AsyncMutex exchanging_;

  // The connection holding the TPM, and those waiting for it.
  const void *owner_ = nullptr;
  base::Waiters released_;

  bool suspended_ = false;
  base::Waiters resumed_;
};

// One caller's connection, which holds the TPM from its first command until it closes.
class Connection : public rpc::Tpm::Service {
public:
  Connection(base::Executor &executor, Tpm &tpm) : executor_(executor), tpm_(tpm) {}

  base::rpc::Handled submit(SubmitContext context) override {
    auto given = context.params().getCommand();
    if ((given.size() < kHeader) || (given.size() > kMaxMessage) ||
        (get32(given.begin() + 2) != given.size())) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    std::vector<uint8_t> command(given.begin(), given.end());
    co_await tpm_.take(this);
    std::vector<uint8_t> response;
    auto status = co_await tpm_.submit(command, response);
    std::fill(command.begin(), command.end(), 0);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setResponse(capnp::Data::Reader(response.data(), response.size()));
    std::fill(response.begin(), response.end(), 0);
    context.reply();
  }

  // The connection closed: what it left in the TPM goes, and the next may take it.
  static void ended(void *state) {
    auto *connection = static_cast<Connection *>(state);
    connection->executor_.spawn(connection->tpm_.release(connection));
  }

private:
  base::Executor &executor_;
  Tpm &tpm_;
};

class Callers : public rpc::DeviceProvider::Service {
public:
  Callers(base::Executor &executor, Tpm &tpm) : executor_(executor), tpm_(tpm) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::erase_if(callers_, [](const Caller &caller) {
      return caller.server->finished() && caller.server->idle();
    });
    Caller caller;
    caller.connection = std::make_unique<Connection>(executor_, tpm_);
    caller.server = std::make_unique<rpc::Tpm::Server>(
        executor_, context.paramHandles.client.take(), *caller.connection);
    caller.server->onEnded(&Connection::ended, caller.connection.get());
    caller.server->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  base::rpc::Handled prepareToStop(PrepareToStopContext context) override {
    (void)co_await tpm_.prepareToStop();
    context.reply();
  }

  base::rpc::Handled suspend(SuspendContext context) override {
    (void)co_await tpm_.suspend();
    context.results().setWake(::Wake::INDIFFERENT);
    context.reply();
  }

  base::rpc::Handled resume(ResumeContext context) override {
    (void)co_await tpm_.resume();
    context.reply();
  }

private:
  // The server is declared after what it answers through, so it is destroyed first.
  struct Caller {
    std::unique_ptr<Connection> connection;
    std::unique_ptr<rpc::Tpm::Server> server;
  };

  base::Executor &executor_;
  Tpm &tpm_;
  std::vector<Caller> callers_;
};

class Driver : public rpc::DriverProvider::Service {
public:
  explicit Driver(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel manager = context.paramHandles.manager.take();

    auto held = std::make_unique<Held>(executor_);
    try {
      if (!held->tpm.attach(name, description, context.paramHandles.registers.release())) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not map %s: %s.", name.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!co_await held->tpm.start()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto pair = base::Channel::create();
    held->provider = std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first),
                                                                   held->callers);
    held->provider->start();
    held_.push_back(std::move(held));
    context.handles.provider = std::move(pair.second);
    context.reply();
  }

private:
  struct Held {
    explicit Held(base::Executor &executor) : tpm(executor), callers(executor, tpm) {}

    Tpm tpm;
    Callers callers;
    std::unique_ptr<rpc::DeviceProvider::Server> provider;
  };

  base::Executor &executor_;
  std::vector<std::unique_ptr<Held>> held_;
};

// Called by the Loader when the Device Manager opens the name this program declares.
class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, Driver &driver) : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Driver &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::Driver driver(executor);
  desktop::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
