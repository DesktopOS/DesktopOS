/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Test service
 *   Desktop Core Program
 **********************************************************/
#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/ioport.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/device.h>
#include <base/system/guest.h>
#include <base/system/system.h>
#include <base/system/time.h>
#include <base/thread.h>
#include <ctime>
#include <exception>
#include <iterator>
#include <memory>
#include <service_registry.rpc.h>
#include <testservice.capnp.h>
#include <testservice.rpc.h>
#include <vector>

// A test service: a program declared by a manifest rather than launched directly.
//
// It is started on demand: when someone opens "testservice", the Loader, having read
// testservice.json at boot, starts this program and hands it the channel its callers arrive on. It
// does not know who asked.
//
// It handles callers as the Loader does: a server per caller channel, all on one thread, since the
// channel a message arrives on is the only identification of its sender.
namespace {

// Granting a range changes process permissions without accessing the ports.
constexpr uint32_t kPortBase = 0x3f8;
constexpr uint32_t kPortCount = 8;

struct Authority {
  desktop::SystemHandle handle;
  desktop::HandleRights rights;
  desktop::ObjectType type = desktop::ObjectType::kNone;
};

// A handle's kind and rights are reported when it arrives over a channel. Moving the startup handle
// through a private channel once lets this test verify the manifest supplied exactly what it
// declared; the received handle is the one used below.
Authority inspectAuthority() {
  auto system = desktop::base::systemHandle();
  if (!system.isValid()) {
    return {};
  }

  auto pair = desktop::base::Channel::create();
  desktop::Handle sent = system;
  pair.first.write(nullptr, 0, &sent, 1);

  desktop::HandleInfo arrived{};
  size_t bytes = 0;
  size_t handles = 1;
  pair.second.read(nullptr, &bytes, &arrived, &handles);
  if (bytes || (handles != 1)) {
    return {};
  }

  return {desktop::SystemHandle(static_cast<uint64_t>(arrived.handle)), arrived.rights,
          arrived.type};
}

// Exercises the authority supplied by the service manifest after activation through the registry.
class TestServiceImplementation : public desktop::rpc::TestService::Service {
public:
  explicit TestServiceImplementation(desktop::SystemHandle system) : system_(system) {}

  desktop::base::rpc::Handled authority(AuthorityContext context) override {
    // Zero size ensures an accidentally overpowered handle stops at ordinary argument validation
    // rather than naming physical memory. The intended weaker handle is refused before that check.
    desktop::PagesetHandle physicalPages;
    auto physical = desktop::base::pagesetCreatePhysical(system_, 0, 0, 0, &physicalPages);

    desktop::SystemHandle duplicateHandle;
    constexpr auto kGranted =
        desktop::SystemRights::kTransfer | desktop::SystemRights::kCreateInterrupt |
        desktop::SystemRights::kGrantIoPorts | desktop::SystemRights::kProcessorPower |
        desktop::SystemRights::kSetClock | desktop::SystemRights::kCreateDevice;
    auto duplicate = desktop::base::handleDuplicate(system_, kGranted, &duplicateHandle);
    if (duplicate == desktop::SystemCallError::kSuccess) {
      desktop::base::handleClose(duplicateHandle);
    }

    // Rights are checked before flags. Invalid flags exercise authority without claiming a
    // physical interrupt that may belong to a device.
    desktop::InterruptHandle line;
    auto interruptInvalid = desktop::base::interruptCreate(system_, 0, UINT32_MAX, &line);

    auto ioPorts = desktop::base::ioPortsGrant(system_, kPortBase, kPortCount);

    // One past the last port, which fails the argument check rather than the rights check.
    auto ioPortsInvalid = desktop::base::ioPortsGrant(system_, 0xffff, 2);

    exerciseDevice(context.results());

    context.results().setIoPorts(static_cast<int64_t>(ioPorts));
    context.results().setIoPortsInvalid(static_cast<int64_t>(ioPortsInvalid));
    context.results().setInterruptInvalid(static_cast<int64_t>(interruptInvalid));
    context.results().setRights(static_cast<uint64_t>(kGranted));
    context.results().setPhysical(static_cast<int64_t>(physical));
    context.results().setDuplicate(static_cast<int64_t>(duplicate));
    context.reply();
    co_return;
  }

  // Has a second device, which like `device` no IOMMU translates, reach memory of `device`'s.
  desktop::SystemCallError exerciseDeviceMap(desktop::DeviceHandle device) {
    using desktop::SystemCallError;
    constexpr size_t kPages = 2;
    desktop::DeviceDescription description{};
    description.requester = desktop::kNoRequester;
    desktop::DeviceHandle second;
    desktop::PagesetHandle lent, plain;
    uint64_t addresses[kPages] = {}, mapped[kPages] = {};
    auto error = desktop::base::deviceCreate(system_, &description, &second);
    if (error != SystemCallError::kSuccess) {
      return error;
    }
    error = desktop::base::deviceAllocate(device, kPages * 4096, 0, 0, &lent, addresses);
    if (error == SystemCallError::kSuccess) {
      auto right =
          desktop::base::deviceMap(second, lent, 0, mapped) == SystemCallError::kSuccess &&
          std::equal(std::begin(addresses), std::end(addresses), std::begin(mapped)) &&
          desktop::base::deviceMap(second, lent, 0, mapped) == SystemCallError::kExists &&
          desktop::base::deviceMap(device, lent, 0, mapped) == SystemCallError::kExists &&
          desktop::base::deviceUnmap(device, lent) == SystemCallError::kSuccess &&
          desktop::base::deviceUnmap(second, lent) == SystemCallError::kSuccess &&
          desktop::base::deviceUnmap(second, lent) == SystemCallError::kNotFound &&
          desktop::base::deviceMap(second, lent, 4096, mapped) == SystemCallError::kOutOfBounds &&
          // Left to the second device's end.
          desktop::base::deviceMap(second, lent, 0, mapped) == SystemCallError::kSuccess;
      desktop::base::handleClose(lent);
      error = desktop::base::pagesetCreate(kPages * 4096, 0, &plain);
      if (error == SystemCallError::kSuccess) {
        right = right &&
                desktop::base::deviceMap(second, plain, 0, mapped) == SystemCallError::kInvalid;
        desktop::base::handleClose(plain);
        error = right ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
      }
    }
    desktop::base::handleClose(second);
    return error;
  }

  // A device decoding the test's ports, as the Device Manager would describe one. Nothing here
  // reaches hardware: the memory is only allocated, and the ports only opened.
  void exerciseDevice(::TestService::AuthorityResults::Builder results) {
    auto unrun = static_cast<int64_t>(desktop::SystemCallError::kCanceled);
    results.setDeviceMemory(unrun);
    results.setDeviceUnmap(unrun);
    results.setDeviceUnmapAgain(unrun);
    results.setDevicePorts(unrun);
    results.setDevicePortsOutside(unrun);
    results.setDeviceInvalidate(unrun);
    results.setDeviceMap(unrun);

    desktop::DeviceDescription description{};
    description.requester = desktop::kNoRequester;
    description.portCount = 1;
    description.ports[0] = {kPortBase, kPortCount};

    desktop::DeviceHandle device;
    auto created = desktop::base::deviceCreate(system_, &description, &device);
    results.setDevice(static_cast<int64_t>(created));
    if (created != desktop::SystemCallError::kSuccess) {
      return;
    }

    desktop::PagesetHandle pages;
    uint64_t addresses[2] = {};
    auto memory = desktop::base::deviceAllocate(
        device, sizeof(addresses) / sizeof(addresses[0]) * 4096, 0, 0, &pages, addresses);
    if (memory == desktop::SystemCallError::kSuccess) {
      if (!addresses[0] || (addresses[0] % 4096) || (addresses[1] <= addresses[0]) ||
          (addresses[1] % 4096)) {
        memory = desktop::SystemCallError::kUnexpected;
      }

      results.setDeviceUnmap(static_cast<int64_t>(desktop::base::deviceUnmap(device, pages)));
      results.setDeviceUnmapAgain(static_cast<int64_t>(desktop::base::deviceUnmap(device, pages)));
      desktop::base::handleClose(pages);
    }
    results.setDeviceMemory(static_cast<int64_t>(memory));

    results.setDeviceMap(static_cast<int64_t>(exerciseDeviceMap(device)));
    results.setDeviceInvalidate(
        static_cast<int64_t>(desktop::base::deviceInvalidate(device, 0, 0, 0)));

    results.setDevicePorts(
        static_cast<int64_t>(desktop::base::deviceGrantPorts(device, kPortBase, kPortCount)));
    results.setDevicePortsOutside(
        static_cast<int64_t>(desktop::base::deviceGrantPorts(device, kPortBase + kPortCount, 1)));

    desktop::base::handleClose(device);
  }

  desktop::base::rpc::Handled idleStates(IdleStatesContext context) override {
    auto results = context.results();

    const desktop::IdleState portFirst[] = {{desktop::IdleEntry::kIoRead, kPostPort, 1}};
    results.setInvalid(
        static_cast<int64_t>(desktop::base::systemIdleStates(system_, 0, portFirst, 1)));

    const desktop::IdleState halt[] = {{desktop::IdleEntry::kHalt, 0, 0}};
    results.setUnknown(
        static_cast<int64_t>(desktop::base::systemIdleStates(system_, 0xfffffff0, halt, 1)));

    if (deepEntries() != 0) {
      results.setInstalled(static_cast<int64_t>(desktop::SystemCallError::kCanceled));
      context.reply();
      co_return;
    }

    const desktop::IdleState table[] = {{desktop::IdleEntry::kHalt, 0, 0},
                                        {desktop::IdleEntry::kIoRead, kPostPort, 1}};
    auto installed = desktop::base::systemIdleStates(system_, 0, table, 2);
    results.setInstalled(static_cast<int64_t>(installed));
    if (installed == desktop::SystemCallError::kSuccess) {
      timespec pause = {0, 100 * 1000 * 1000};
      nanosleep(&pause, nullptr);
      results.setEntered(deepEntries());
      results.setRestored(
          static_cast<int64_t>(desktop::base::systemIdleStates(system_, 0, nullptr, 0)));
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled performanceStates(PerformanceStatesContext context) override {
    const desktop::PerformanceState states[] = {{2000, 0, 0}, {1000, 0, 1}};
    constexpr uint32_t kTimeStampCounter = 0x10;
    context.results().setInvalidRegister(static_cast<int64_t>(
        desktop::base::systemPerformanceStates(system_, 0, kTimeStampCounter, states, 2, 0)));
    context.results().setUnknown(static_cast<int64_t>(desktop::base::systemPerformanceStates(
        system_, 0xfffffff0, kTimeStampCounter, states, 2, 0)));
    context.results().setUnknownPreference(
        static_cast<int64_t>(desktop::base::systemPerformancePreference(
            system_, static_cast<desktop::PerformancePreference>(99))));
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled shiftClock(ShiftClockContext context) override {
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    auto target = now.tv_sec + context.params().getSeconds();
    auto status =
        (target < 0) ? desktop::SystemCallError::kInvalid
                     : desktop::base::clockSet(system_, static_cast<uint64_t>(target) * 1000000000 +
                                                            static_cast<uint64_t>(now.tv_nsec));
    context.results().setStatus(static_cast<int64_t>(status));
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled echo(EchoContext context) override {
    context.results().setData(context.params().getData());
    context.reply();
    co_return;
  }

  // This service runs on one thread, so the handler's thread is the one serving every caller.
  desktop::base::rpc::Handled systemCalls(SystemCallsContext context) override {
    context.results().setCount(desktop::base::threadSystemCalls());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled allocateForDevice(AllocateForDeviceContext context) override {
    desktop::DeviceDescription description{};
    description.requester = desktop::kNoRequester;
    desktop::DeviceHandle device;
    desktop::PagesetHandle pages;
    auto size = context.params().getSize();
    std::vector<uint64_t> addresses(size / 4096 + 1);
    auto error = desktop::base::deviceCreate(system_, &description, &device);
    if (error == desktop::SystemCallError::kSuccess) {
      error = desktop::base::deviceAllocate(device, size, 0, 0, &pages, addresses.data());
      desktop::base::handleClose(device);
    }
    if (error == desktop::SystemCallError::kSuccess) {
      context.handles.pages = desktop::base::Pageset(pages);
      context.reply();
    } else {
      context.fail(error);
    }
    co_return;
  }

  desktop::base::rpc::Handled fail(FailContext context) override {
    desktop::base::logInfo("Ending with code %lld, as asked.",
                           static_cast<long long>(context.params().getCode()));
    desktop::base::processExit(context.params().getCode());
  }

private:
  // The POST code port, which every PC has and reading which has no effect.
  static constexpr uint32_t kPostPort = 0x80;

  // How often processor 0 has entered an idle state past the first.
  static uint64_t deepEntries() {
    desktop::SystemProcessorInfo processors[desktop::kMaxProcessorInfoCount] = {};
    uint64_t up = 0;
    size_t reported = desktop::kMaxProcessorInfoCount;
    if ((desktop::base::systemProcessorInfo(processors, &reported, &up) !=
         desktop::SystemCallError::kSuccess) ||
        !reported) {
      return 0;
    }
    uint64_t entries = 0;
    for (size_t state = 1; state < desktop::kMaxIdleStates; ++state) {
      entries += processors[0].idleStateEntries[state];
    }
    return entries;
  }

  desktop::SystemHandle system_;
};

// The Provider implementation: what the Loader calls when someone opens this service's name.
//
// Each connect carries only one caller's channel. The channel is the caller's identity, so nothing
// else is needed.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, TestServiceImplementation &service)
      : executor_(executor), service_(service) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto channel = context.paramHandles.client.take();
    desktop::base::logDebug(
        "New caller on channel %llu.",
        static_cast<unsigned long long>(static_cast<uint64_t>(channel.handle())));

    // Callers that have gone, swept here since a connection is the next thing to happen in a
    // service driven by its callers. Each takes its channel with it. A finished server can still
    // have calls in flight, so it waits for those too.
    std::erase_if(callers_,
                  [](const auto &caller) { return caller->finished() && caller->idle(); });

    // Kept, since the server reads the channel from a coroutine that outlives this call.
    auto server = std::make_unique<desktop::rpc::TestService::Server>(executor_, std::move(channel),
                                                                      service_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  TestServiceImplementation &service_;
  std::vector<std::unique_ptr<desktop::rpc::TestService::Server>> callers_;
};
} // namespace

int main(int, char *argv[], char *[]) {
  // The channel to serve on. A program without one was launched directly rather than declared, and
  // has no callers.
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  Authority authority;
  try {
    authority = inspectAuthority();
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not inspect the System handle: %s.", thrown.what());
    return 1;
  }

  constexpr auto kExpectedRights =
      desktop::SystemRights::kTransfer | desktop::SystemRights::kCreateInterrupt |
      desktop::SystemRights::kGrantIoPorts | desktop::SystemRights::kProcessorPower |
      desktop::SystemRights::kSetClock | desktop::SystemRights::kCreateDevice;
  if (!authority.handle.isValid() || (authority.type != desktop::ObjectType::kSystem) ||
      (static_cast<uint64_t>(authority.rights) != static_cast<uint64_t>(kExpectedRights))) {
    desktop::base::logError("Received the wrong System authority.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::base::logDebug("Serving on channel %llu.",
                          static_cast<unsigned long long>(static_cast<uint64_t>(provider)));

  TestServiceImplementation service(authority.handle);
  ProviderImplementation provided(executor, service);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
  server.start();

  // Never returns. A service has no point at which its last caller has called; the Loader
  // terminates the process rather than asking it to stop.
  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
