/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   TPM driver
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/firmware.h"
#include "interface.h"

#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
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

// A TPM 2.0, on whichever of the TCG's two interfaces it has (interface.h): the TPM a PC's ACPI
// tables describe as MSFT0101, and QEMU's tpm-tis-device on the virt board. It carries whole
// commands for its callers, one connection at a time, and itself starts the TPM, seeds the kernel's
// generator from it, and shuts it down before the machine stops or sleeps. It polls: neither QEMU
// board describes the TPM's interrupt. See drivers/tpm.md.
namespace desktop {
namespace {
using namespace std::chrono_literals;
using tpm::get16;
using tpm::get32;
using tpm::kHeader;
using tpm::kMaxMessage;

constexpr size_t kPageSize = 0x1000;

// How long a command the TPM asks to have sent again is sent again for.
constexpr auto kRetryFor = 10s;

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

// What the firmware says of a PC's TPM beyond its registers: the TPM2 table's start method, the
// interface the TPM is on and how a command is started, and the address of the CRB's control area.
// Zeros on a machine without ACPI or the table.
struct Table {
  uint32_t startMethod = 0;
  uint64_t controlArea = 0;
};

// The table's fields, little-endian, and the start methods this drives: the FIFO, and the CRB
// started by the device's _DSM, by its Start register, or by both.
constexpr size_t kTableControlArea = 40;
constexpr size_t kTableStartMethod = 48;
constexpr size_t kTableEnd = 52;
constexpr uint32_t kStartByAcpi = 2;
constexpr uint32_t kStartFifo = 6;
constexpr uint32_t kStartCrb = 7;
constexpr uint32_t kStartCrbByAcpi = 8;

base::Async<Table> readTable(rpc::Acpi::Client &acpi) {
  Table table;
  auto request = acpi.tableRequest();
  request.setSignature("TPM2");
  request.setInstance(1);
  auto answer = co_await request.send();
  if (!answer.ok() || (answer.results().getSize() < kTableEnd)) {
    co_return table;
  }
  base::Pageset pages(answer.handles.pages.release());
  auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
  auto *bytes = reinterpret_cast<const uint8_t *>(mapping.map(
      pages, kPageSize, MemoryPermissions::kRead, MemoryCache::kWriteBack, 0, mapping.start()));
  memcpy(&table.controlArea, bytes + kTableControlArea, sizeof(table.controlArea));
  memcpy(&table.startMethod, bytes + kTableStartMethod, sizeof(table.startMethod));
  co_return table;
}

class Tpm {
public:
  explicit Tpm(base::Executor &executor)
      : executor_(executor), exchanging_(executor), released_(executor), resumed_(executor) {}

  // Maps the registers and finds the TPM on its interface. False, having said why, for one this
  // does not drive.
  base::Async<bool> attach(std::string name, ::Device::Reader description, PagesetHandle pages) {
    name_ = name;
    pages_ = base::Pageset(pages);
    auto offset = static_cast<size_t>(description.getRegisterOffset());
    auto size =
        std::min<size_t>(description.getRegisterSize(), tpm::kLocalities * tpm::kLocalitySize);
    if (!pages_.valid() || (size < tpm::kLocalitySize)) {
      base::logWarning("Declining %s: it arrived without a locality's registers.", name.c_str());
      co_return false;
    }

    // Strongly uncacheable: every access must reach the TPM as it was made, a byte to the FIFO as a
    // byte, and a status read the driver is waiting on must not come from a cache.
    auto extent = (offset + size + kPageSize - 1) & ~(kPageSize - 1);
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
    tpm::Registers registers = {
        .base = reinterpret_cast<volatile uint8_t *>(
                    mapping_.map(pages_, extent, MemoryPermissions::kReadWrite,
                                 MemoryCache::kStrongUncacheable, 0, mapping_.start())) +
                offset,
        .address = description.getRegisterAddress(),
        .size = size,
    };

    // The table says which interface the TPM is on, as an idle TPM's TPM_INTERFACE_ID may not.
    // The register decides where there is no table.
    Table table;
    std::unique_ptr<base::rpc::Client> transport;
    if (auto channel = co_await drivers::openFirmware(executor_); channel.valid()) {
      transport = std::make_unique<base::rpc::Client>(executor_, std::move(channel),
                                                      rpc::Acpi::kInterfaceId);
      rpc::Acpi::Client acpi(*transport);
      transport->start();
      table = co_await readTable(acpi);
    }
    auto byAcpi = (table.startMethod == kStartByAcpi) || (table.startMethod == kStartCrbByAcpi);
    auto crb = byAcpi || (table.startMethod == kStartCrb) ||
               ((table.startMethod != kStartFifo) && tpm::saysCrb(registers));
    std::unique_ptr<tpm::FirmwareStart> firmware;
    if (byAcpi) {
      firmware = std::make_unique<tpm::FirmwareStart>(std::move(transport), name);
    } else if (transport) {
      transport->stop();
    }
    interface_ =
        crb ? tpm::makeCrb(executor_, name, registers, table.controlArea, std::move(firmware))
            : tpm::makeFifo(executor_, name, registers);
    if (!co_await interface_->open()) {
      base::logInfo("The firmware gives %s start method %u and a control area at %#llx.",
                    name.c_str(), table.startMethod,
                    static_cast<unsigned long long>(table.controlArea));
      co_return false;
    }
    co_return true;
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
                    interface_->identity().vendor);
      co_return false;
    }
    auto code = responseCode(response);
    if ((code != kSuccess) && (code != kInitialize)) {
      base::logWarning("Declining %s: TPM2_Startup failed with %#x.", name_.c_str(), code);
      co_return false;
    }

    co_await flush();
    co_await seed();
    auto &identity = interface_->identity();
    base::logInfo("Took %s: a TPM 2.0 from vendor %04x, device %04x, revision %u%s (%s).",
                  name_.c_str(), identity.vendor, identity.device, identity.revision,
                  (code == kInitialize) ? ", started by the firmware" : "", interface_->kind());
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
      auto status = co_await interface_->exchange(command, response);
      auto code = responseCode(response);
      if ((status != SystemCallError::kSuccess) || ((code != kRetry) && (code != kTesting)) ||
          (base::MonotonicClock::now() >= until)) {
        co_return status;
      }
      if (!timer_.valid()) {
        timer_ = base::Timer::create();
      }
      timer_.setAfter(20ms);
      (void)co_await base::Awaitable(executor_, timer_.handle());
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
  std::unique_ptr<tpm::Interface> interface_;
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
      if (!co_await held->tpm.attach(name, description, context.paramHandles.registers.release())) {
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
