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
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <exception>
#include <memory>
#include <service_registry.rpc.h>
#include <testservice.capnp.h>
#include <testservice.rpc.h>
#include <vector>

// A service, which is a program a manifest declared rather than a program somebody launched.
//
// Nothing started this because it was asked for by name. Somebody opened "testservice", the Loader
// read testservice.json at boot and knew that this program answers to it, and so this was built and
// handed the channel its callers arrive on. It never asked to exist and does not know who wanted
// it.
//
// What it does with a caller is the same thing the Loader does with one: build a server on the
// channel and go back to waiting. That is the whole of what a service is here -- one connection per
// caller, all of them on one thread, because the channel a message arrived on is the only thing
// that says who sent it.
namespace {

// A line nothing on either machine is wired to. The virt board's controller has ninety-six and the
// top one is past every device the devicetree describes; a PC has sixteen legacy lines and this is
// the one no part of a PC claims.
#ifdef __aarch64__
constexpr uint32_t kSpareLine = 95;
#else
constexpr uint32_t kSpareLine = 5;
#endif

struct Authority {
  desktop::SystemHandle handle;
  desktop::HandleRights rights;
  desktop::ObjectType type = desktop::ObjectType::kNone;
};

// A handle's kind and rights are reported when it arrives over a channel, which is the one point a
// receiver needs both. Move the startup handle through a private channel once so this test can
// prove the manifest supplied exactly what it declared; the arrived handle is the one used below.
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

// What this actually answers, which is deliberately the interface apps/test already exercises. The
// point being demonstrated is the reaching, not the talking.
class TestServiceImplementation : public desktop::rpc::TestService::Service {
public:
  explicit TestServiceImplementation(desktop::SystemHandle system) : system_(system) {}

  desktop::base::rpc::Handled describe(DescribeContext context) override {
    auto detail = context.params().getDetail();
    desktop::base::logInfo("Asked to describe \"%s\".", detail.cStr());

    auto sample = context.results().initSample();
    sample.setCount(static_cast<uint32_t>(detail.size()));
    sample.setName(detail);
    sample.setKind(Sample::Kind::LOUD);

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled authority(AuthorityContext context) override {
    desktop::PagesetHandle contiguousPages;
    uintptr_t address = 0;
    auto contiguous =
        desktop::base::pagesetCreateContiguous(system_, 4096, 0, &contiguousPages, &address);
    if (contiguous == desktop::SystemCallError::kSuccess) {
      desktop::base::handleClose(contiguousPages);
    }

    // Zero size ensures an accidentally overpowered handle stops at ordinary argument validation
    // rather than naming physical memory. The intended weaker handle is refused before that check.
    desktop::PagesetHandle physicalPages;
    auto physical = desktop::base::pagesetCreatePhysical(system_, 0, 0, &physicalPages);

    desktop::SystemHandle duplicateHandle;
    constexpr auto kGranted = desktop::SystemRights::kTransfer |
                              desktop::SystemRights::kCreateContiguousPageset |
                              desktop::SystemRights::kCreateInterrupt;
    auto duplicate = desktop::base::handleDuplicate(system_, kGranted, &duplicateHandle);
    if (duplicate == desktop::SystemCallError::kSuccess) {
      desktop::base::handleClose(duplicateHandle);
    }

    // A line no device on either machine is wired to, taken and given straight back. This is the
    // half of the interrupt work that only a program can prove: that a service holding nothing but
    // what its manifest granted can own a device's interrupt line.
    desktop::InterruptHandle line;
    auto interrupt = desktop::base::interruptCreate(system_, kSpareLine, 0, &line);
    auto acknowledge = desktop::SystemCallError::kBadFile;
    if (interrupt == desktop::SystemCallError::kSuccess) {
      acknowledge = desktop::base::interruptAck(line);
      desktop::base::handleClose(line);
    }

    context.results().setInterrupt(static_cast<int64_t>(interrupt));
    context.results().setAcknowledge(static_cast<int64_t>(acknowledge));
    context.results().setRights(static_cast<uint64_t>(kGranted));
    context.results().setContiguous(static_cast<int64_t>(contiguous));
    context.results().setPhysical(static_cast<int64_t>(physical));
    context.results().setDuplicate(static_cast<int64_t>(duplicate));
    context.reply();
    co_return;
  }

private:
  desktop::SystemHandle system_;
};

// The other half: what the Loader says to this process when somebody opened its name.
//
// Each connect carries one caller's channel and nothing else -- not who they are, not what they
// want. There is nothing else to carry: the channel is the identity, so having it is the whole of
// knowing who is asking.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, TestServiceImplementation &service)
      : executor_(executor), service_(service) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto channel = context.paramHandles.client;
    desktop::base::logInfo("Given a caller on channel %llu.",
                           static_cast<unsigned long long>(static_cast<uint64_t>(channel)));

    // Kept, because the server reads the channel from a coroutine that outlives this call. Nothing
    // collects them: this process ends when the machine has no further use for it, and what it
    // holds goes with it.
    auto server = std::make_unique<desktop::rpc::TestService::Server>(executor_, channel, service_);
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
  desktop::base::logInfo("Running.");

  // The channel this was started to answer on. A program that finds nothing here was launched
  // rather than declared, and has nobody to serve.
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  Authority authority;
  try {
    authority = inspectAuthority();
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not inspect the System handle: %s.", thrown.what());
    return 1;
  }

  constexpr auto kExpectedRights = desktop::SystemRights::kTransfer |
                                   desktop::SystemRights::kCreateContiguousPageset |
                                   desktop::SystemRights::kCreateInterrupt;
  if (!authority.handle.isValid() || (authority.type != desktop::ObjectType::kSystem) ||
      (static_cast<uint64_t>(authority.rights) != static_cast<uint64_t>(kExpectedRights))) {
    desktop::base::logError("Received the wrong System authority.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  desktop::base::logInfo("Answering on channel %llu.",
                         static_cast<unsigned long long>(static_cast<uint64_t>(provider)));

  TestServiceImplementation service(authority.handle);
  ProviderImplementation provided(executor, service);
  desktop::rpc::Provider::Server server(executor, provider, provided);
  server.start();

  // And never comes back. A service is there to be there; there is no moment at which the last
  // caller has called. The Loader ends this process by ending it, not by asking it to stop.
  executor.run();

  desktop::base::logError("Stopped answering, which should not have happened.");
  return 1;
}
