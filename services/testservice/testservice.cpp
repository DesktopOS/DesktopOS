/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Test service
 *   Desktop Core Program
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/ioport.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/system.h>
#include <base/system/time.h>
#include <base/thread.h>
#include <ctime>
#include <exception>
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
    desktop::PagesetHandle contiguousPages;
    uintptr_t address = 0;
    auto contiguous =
        desktop::base::pagesetCreateContiguous(system_, 4096, 0, 0, &contiguousPages, &address);
    if (contiguous == desktop::SystemCallError::kSuccess) {
      desktop::base::handleClose(contiguousPages);
    }

    // Zero size ensures an accidentally overpowered handle stops at ordinary argument validation
    // rather than naming physical memory. The intended weaker handle is refused before that check.
    desktop::PagesetHandle physicalPages;
    auto physical = desktop::base::pagesetCreatePhysical(system_, 0, 0, 0, &physicalPages);

    desktop::SystemHandle duplicateHandle;
    constexpr auto kGranted =
        desktop::SystemRights::kTransfer | desktop::SystemRights::kCreateContiguousPageset |
        desktop::SystemRights::kCreateInterrupt | desktop::SystemRights::kGrantIoPorts |
        desktop::SystemRights::kProcessorPower | desktop::SystemRights::kSetClock;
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

    context.results().setIoPorts(static_cast<int64_t>(ioPorts));
    context.results().setIoPortsInvalid(static_cast<int64_t>(ioPortsInvalid));
    context.results().setInterruptInvalid(static_cast<int64_t>(interruptInvalid));
    context.results().setRights(static_cast<uint64_t>(kGranted));
    context.results().setContiguous(static_cast<int64_t>(contiguous));
    context.results().setPhysical(static_cast<int64_t>(physical));
    context.results().setDuplicate(static_cast<int64_t>(duplicate));
    context.reply();
    co_return;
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

private:
  // The POST code port, which every PC has and reading which has no effect.
  static constexpr uint32_t kPostPort = 0x80;

  // How often processor 0 has entered an idle state past the first.
  static uint64_t deepEntries() {
    desktop::SystemProcessorInfo processors[desktop::kMaxProcessorInfoCount] = {};
    uint64_t up = 0;
    size_t reported = 0;
    if ((desktop::base::systemProcessorInfo(processors, desktop::kMaxProcessorInfoCount, &up,
                                            &reported) != desktop::SystemCallError::kSuccess) ||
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
      desktop::SystemRights::kTransfer | desktop::SystemRights::kCreateContiguousPageset |
      desktop::SystemRights::kCreateInterrupt | desktop::SystemRights::kGrantIoPorts |
      desktop::SystemRights::kProcessorPower | desktop::SystemRights::kSetClock;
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
