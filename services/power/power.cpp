/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Power
 *   Desktop Core Program
 **********************************************************/
#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/system.h>
#include <base/system/system.h>
#include <base/timer.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <memory>
#include <power.capnp.h>
#include <power.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <window.capnp.h>
#include <window.rpc.h>

// Stopping the machine, in the one order that is safe.
//
// The pieces this needs are in five places -- the compositor knows the windows, the Loader holds
// the process handles, the namespace holds the mount table, the firmware knows \_S5, and the kernel
// knows PSCI -- and the order they are asked in is the whole of a clean stop. That order is here,
// once, so that a caller asks for a stop rather than assembling one.
//
// See services/power.md.
namespace desktop::power {
namespace {

// How long a program is given to stop on its own before it is ended, and how long the firmware is
// given to act on a request that does not answer.
//
// **These are the only two bounds in the sequence.** Every other step waits for the service it
// asked, and a service that never answers stops the sequence where it is -- see services/power.md.
// The grace period is the one that matters, because a program refusing to exit is the likely case
// and a wedged file system is not.
constexpr uint32_t kProgramGraceMilliseconds = 5000;
constexpr uint64_t kStopMilliseconds = 3000;

// How long the shell is given to read a battery again after the firmware said one changed, and how
// often the batteries are read when nothing says they changed.
//
// The poll exists because a firmware that never notifies would otherwise leave a reading frozen at
// whatever it was when the machine booted. It runs only while something is parked in `watch`, so a
// machine nobody is watching costs nothing.
constexpr uint64_t kPollMilliseconds = 30000;

// Programs that are never ended, by the name their manifest declares. Each of them is something the
// steps after the ending still need: this service is what is running the sequence, the Acpi service
// is what performs the register write, the Logger is what the last step is written to, and the
// compositor is what keeps a screen to look at until then.
//
// A program launched by one of these names is not one of these programs -- the Loader matches the
// session it started, not a name somebody chose.
const char *const kKeep[] = {"Power", "Acpi", "Logger", "Compositor"};

::Power::Stage StageNow = ::Power::Stage::IDLE;

// How many events there have been and what the last one was. Both are written and read on the
// executor, unlike the Acpi service's, because nothing here runs on another thread.
uint64_t EventCount = 0;
::Power::Event LastEvent = ::Power::Event::NONE;

std::vector<std::coroutine_handle<>> Watchers;
base::Executor *Executor = nullptr;

void report(::Power::Event event) {
  LastEvent = event;
  ++EventCount;

  auto waiting = std::move(Watchers);
  Watchers.clear();
  for (auto handle : waiting) {
    Executor->ready(handle);
  }
}

void enterStage(::Power::Stage stage) {
  StageNow = stage;
  report(::Power::Event::STAGE_CHANGED);
}

// Parks until the event count passes what the caller has already seen.
class UntilEvent {
public:
  explicit UntilEvent(uint64_t seen) : seen_(seen) {}

  bool await_ready() const { return EventCount > seen_; }

  void await_suspend(std::coroutine_handle<> handle) const { Watchers.push_back(handle); }

  void await_resume() const {}

private:
  uint64_t seen_;
};

// Coroutines waiting to be told a stop did not work, and what to tell them.
std::vector<std::coroutine_handle<>> Refused;

// Parks a caller until the sequence gives up. A stop that works never resumes one of these, which
// is the whole shape of the interface: an answer is a failure.
class UntilRefused {
public:
  bool await_ready() const { return StageNow == ::Power::Stage::REFUSED; }

  void await_suspend(std::coroutine_handle<> handle) const { Refused.push_back(handle); }

  void await_resume() const {}
};

class PowerImplementation : public rpc::Power::Service {
public:
  PowerImplementation(base::Executor &executor, ChannelHandle bootstrap)
      : executor_(executor),
        registryTransport_(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId),
        registry_(registryTransport_) {
    registryTransport_.start();
    Executor = &executor;
  }

  base::rpc::Handled shutdown(ShutdownContext context) override {
    co_await ask(context, desktop::SystemPowerAction::kOff, context.params().getReason().cStr());
  }

  base::rpc::Handled restart(RestartContext context) override {
    co_await ask(context, desktop::SystemPowerAction::kReset, context.params().getReason().cStr());
  }

  base::rpc::Handled watch(WatchContext context) override {
    // Started here rather than in main, for two reasons. A machine nobody is watching should not be
    // asking the firmware about its batteries at all; and a service that reaches out before its own
    // first connection has been accepted is one whose request races the Loader's -- the Loader is
    // inside connect() waiting for this service to answer while this service waits for the Loader.
    watching();

    co_await UntilEvent(context.params().getSeen());

    context.results().setCount(EventCount);
    context.results().setEvent(LastEvent);
    context.results().setStage(StageNow);
    context.reply();
    co_return;
  }

  base::rpc::Handled status(StatusContext context) override {
    auto *firmware = co_await reachFirmware();

    bool present = false;
    bool online = false;

    if (firmware) {
      auto adapter = co_await firmware->acAdapterRequest().send();
      if (adapter.ok()) {
        present = adapter.results().getPresent();
        online = adapter.results().getOnline();
      }

      auto batteries = co_await firmware->batteriesRequest().send();
      if (batteries.ok()) {
        auto listed = batteries.results().getBatteries();
        auto answer = context.results().initBatteries(listed.size());
        for (unsigned index = 0; index < listed.size(); ++index) {
          answer.setWithCaveats(index, listed[index]);
        }
      }
    }

    context.results().setAcPresent(present);
    context.results().setAcOnline(online);
    context.results().setStage(StageNow);
    context.reply();
    co_return;
  }

  // Starts following the firmware, once, on the first call that would want to be told about it.
  void watching() {
    if (watching_) {
      return;
    }

    watching_ = true;
    executor_.spawn(follow());
    executor_.spawn(poll());
  }

private:
  // Watches the firmware for the buttons and the batteries, and says the same thing to whoever is
  // watching this service. Started once, and it never returns while the firmware is there.
  base::Task follow() {
    auto *firmware = co_await reachFirmware();
    if (!firmware) {
      // No ACPI on this machine, which is every aarch64 board here. There is nothing to watch, and
      // saying so once is better than a loop that asks a null client forever.
      base::logInfo("There is no firmware to watch, so no buttons and no batteries.");
      co_return;
    }

    uint64_t seen = 0;
    while (true) {
      auto request = firmware->watchRequest();
      request.setSeen(seen);

      auto answered = co_await request.send();
      if (!answered.ok()) {
        base::logError("Watching the firmware stopped with %ld.",
                       static_cast<long>(answered.status()));
        co_return;
      }

      seen = answered.results().getCount();
      switch (answered.results().getEvent()) {
      case ::Event::POWER_BUTTON:
        report(::Power::Event::POWER_BUTTON);
        break;
      case ::Event::SLEEP_BUTTON:
        report(::Power::Event::SLEEP_BUTTON);
        break;
      case ::Event::BATTERY_CHANGED:
        report(::Power::Event::BATTERY_CHANGED);
        break;
      case ::Event::NONE:
        break;
      }
    }
  }

  // Says the batteries may have changed, periodically, so that a firmware which never notifies does
  // not leave a reading frozen. Only while somebody is watching.
  base::Task poll() {
    auto timer = base::Timer::create();
    while (true) {
      timer.set(kSystemCallTimerRelative, kPollMilliseconds * 1000, kPollMilliseconds * 1000 / 4);
      if (co_await base::Awaitable(executor_, timer.handle()) != SystemCallError::kSuccess) {
        co_return;
      }

      if (!Watchers.empty() && (StageNow == ::Power::Stage::IDLE)) {
        report(::Power::Event::BATTERY_CHANGED);
      }
    }
  }

  // Takes a request for a stop, and answers only if there is one to answer.
  //
  // **The sequence does not run inside this handler.** It ends every app, and the program that
  // asked is usually one of them -- so the channel this reply would be written on goes while the
  // sequence is in the middle of it. Running the sequence as a task of this service's own is what
  // makes the caller's death an ordinary event rather than the end of the stop.
  template <typename Context>
  base::Async<bool> ask(Context &context, desktop::SystemPowerAction action, std::string reason) {
    if (StageNow == ::Power::Stage::IDLE) {
      action_ = action;
      executor_.spawn(sequence(action, std::move(reason)));
    } else if (action != action_) {
      // A second request for the same thing waits with the first, which is to say it is never
      // answered. A request for the other thing is refused rather than quietly ignored.
      context.fail(SystemCallError::kNotReady);
      co_return false;
    }

    co_await UntilRefused();

    // Only reached when the machine is still here, which is the only thing there is to report.
    context.fail(failure_);
    co_return false;
  }

  // The ordered stop. Every step is logged as it is entered and none of them can fail the sequence:
  // what a failure costs is that step, and stopping anyway is the whole point.
  base::Task sequence(desktop::SystemPowerAction action, std::string reason) {
    auto restarting = action == desktop::SystemPowerAction::kReset;
    base::logInfo("The machine is %s: %s", restarting ? "restarting" : "stopping",
                  reason.empty() ? "no reason was given" : reason.c_str());

    co_await closeWindows();
    co_await endPrograms(kProgramGraceMilliseconds);
    co_await flushVolumes();

    enterStage(::Power::Stage::STOPPING);
    failure_ = co_await stopMachine(action);

    // Only reached when it did not work, because nothing comes back from one that did.
    base::logError("The machine will not %s (%ld).", restarting ? "restart" : "stop",
                   static_cast<long>(failure_));
    enterStage(::Power::Stage::REFUSED);

    auto waiting = std::move(Refused);
    Refused.clear();
    for (auto handle : waiting) {
      executor_.ready(handle);
    }

    StageNow = ::Power::Stage::IDLE;
    action_ = desktop::SystemPowerAction::kOff;
  }

  base::Async<bool> closeWindows() {
    enterStage(::Power::Stage::CLOSING_WINDOWS);

    auto *compositor = co_await reachCompositor();
    if (!compositor) {
      co_return false;
    }

    // Advisory. What a client does about a close is the client's, and the step after this is what
    // makes it stop regardless -- so what is waited for here is the compositor saying it asked,
    // which it does without waiting for any of them.
    auto asked = co_await compositor->closeAllRequest().send();
    if (!asked.ok()) {
      base::logError("Asking the windows to close failed with %ld.",
                     static_cast<long>(asked.status()));
      co_return false;
    }

    co_return true;
  }

  // **The apps, and only the apps.** What protects a volume is that nothing is still writing to it
  // when it is flushed, and the things writing to a volume are programs. The services are what the
  // writing goes through, and ending them would take the file systems the remaining processes are
  // demand-paged out of -- a kept process then faults on its own code. They are stopped by the
  // machine stopping, which is what stops them anyway.
  base::Async<bool> endPrograms(uint32_t grace) {
    enterStage(::Power::Stage::ENDING_PROGRAMS);

    auto *loader = co_await reachLoader();
    if (!loader) {
      co_return false;
    }

    auto request = loader->endProgramsRequest();
    request.setScope(::ProgramScope::APPS);
    request.setGraceMilliseconds(grace);

    auto kept = request.initKeep(sizeof(kKeep) / sizeof(kKeep[0]));
    for (unsigned index = 0; index < kept.size(); ++index) {
      kept.set(index, kKeep[index]);
    }

    auto answered = co_await request.send();
    if (!answered.ok()) {
      base::logError("Ending the programs failed with %ld.", static_cast<long>(answered.status()));
      co_return false;
    }

    co_return answered.results().getRemaining() == 0;
  }

  base::Async<bool> flushVolumes() {
    enterStage(::Power::Stage::FLUSHING);

    auto *namespaceTree = co_await reachNamespace();
    if (!namespaceTree) {
      co_return false;
    }

    auto answered = co_await namespaceTree->flushRequest().send();
    if (!answered.ok()) {
      base::logError("Flushing the volumes failed with %ld.", static_cast<long>(answered.status()));
      co_return false;
    }

    auto failed = answered.results().getFailed();
    base::logInfo("%u volume(s) are on their devices and %u would not go.",
                  answered.results().getFlushed(), failed);
    co_return failed == 0;
  }

  // The register write, and what it takes on each machine.
  //
  // The firmware first where there is one: turning a PC off is \_S5_ out of the DSDT, which needs
  // the interpreter and so is the Acpi service's. The kernel is what is left -- PSCI on the virt
  // board, and a reset ladder on a PC whose interpreter is gone.
  base::Async<SystemCallError> stopMachine(desktop::SystemPowerAction action) {
    auto restarting = action == desktop::SystemPowerAction::kReset;

    if (auto *firmware = co_await reachFirmware()) {
      if (restarting) {
        firmware->resetRequest().send();
      } else {
        firmware->powerOffRequest().send();
      }

      // Neither answers, so what this waits for is the machine going. A deadline rather than a wait
      // without one, because a firmware that took the request and did nothing has to be told apart
      // from one that is still working through it.
      auto timer = base::Timer::create();
      timer.set(kSystemCallTimerRelative, kStopMilliseconds * 1000);
      co_await base::Awaitable(executor_, timer.handle());
    }

    auto system = base::systemHandle();
    if (!system.isValid()) {
      // This service was started without the authority its manifest asks for, which is a broken
      // install rather than a machine that cannot stop.
      base::logError("This service holds no power authority, so it cannot stop the machine.");
      co_return SystemCallError::kAccess;
    }

    auto error = base::systemPower(system, action);
    co_return (error == SystemCallError::kSuccess) ? SystemCallError::kUnexpected : error;
  }

  base::Async<rpc::Compositor::Client *> reachCompositor() {
    if (!compositorReached_) {
      compositorReached_ = true;
      co_await open("windows", rpc::Compositor::kInterfaceId, compositorTransport_,
                    compositorClient_);
    }

    co_return compositorClient_.get();
  }

  base::Async<rpc::Loader::Client *> reachLoader() {
    if (!loaderReached_) {
      loaderReached_ = true;
      co_await open("loader", rpc::Loader::kInterfaceId, loaderTransport_, loaderClient_);
    }

    co_return loaderClient_.get();
  }

  base::Async<rpc::Vfs::Client *> reachNamespace() {
    if (!namespaceReached_) {
      namespaceReached_ = true;
      co_await open("vfs", rpc::Vfs::kInterfaceId, namespaceTransport_, namespaceClient_);
    }

    co_return namespaceClient_.get();
  }

  // The firmware, which is a device rather than a service: the ACPI service registers under the
  // class `firmware`, so what is opened is firmware/0 through the Device Manager. Absent on a
  // machine with no ACPI, which is every aarch64 board here, and that is not a failure.
  base::Async<rpc::Acpi::Client *> reachFirmware() {
    if (firmwareReached_) {
      co_return firmwareClient_.get();
    }

    firmwareReached_ = true;

    std::unique_ptr<base::rpc::Client> devicesTransport;
    std::unique_ptr<rpc::DeviceRegistry::Client> devices;
    if (!co_await open("devices", rpc::DeviceRegistry::kInterfaceId, devicesTransport, devices)) {
      co_return nullptr;
    }

    auto request = devices->openRequest();
    request.setName("firmware/0");

    auto opened = co_await request.send();
    devicesTransport->stop();
    if (!opened.ok()) {
      base::logInfo("This machine publishes no firmware device (%ld).",
                    static_cast<long>(opened.status()));
      co_return nullptr;
    }

    firmwareTransport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.device,
                                                             rpc::Acpi::kInterfaceId);
    firmwareClient_ = std::make_unique<rpc::Acpi::Client>(*firmwareTransport_);
    firmwareTransport_->start();
    co_return firmwareClient_.get();
  }

  template <typename Client>
  base::Async<bool> open(const char *name, uint64_t interface,
                         std::unique_ptr<base::rpc::Client> &transport,
                         std::unique_ptr<Client> &client) {
    auto request = registry_.openRequest();
    request.setName(name);

    auto opened = co_await request.send();
    if (!opened.ok()) {
      base::logError("Could not reach \"%s\": %ld.", name, static_cast<long>(opened.status()));
      co_return false;
    }

    transport = std::make_unique<base::rpc::Client>(executor_, opened.handles.service, interface);
    client = std::make_unique<Client>(*transport);
    transport->start();
    co_return true;
  }

  base::Executor &executor_;
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;
  bool watching_ = false;
  desktop::SystemPowerAction action_ = desktop::SystemPowerAction::kOff;
  SystemCallError failure_ = SystemCallError::kUnexpected;

  bool compositorReached_ = false;
  std::unique_ptr<base::rpc::Client> compositorTransport_;
  std::unique_ptr<rpc::Compositor::Client> compositorClient_;

  bool loaderReached_ = false;
  std::unique_ptr<base::rpc::Client> loaderTransport_;
  std::unique_ptr<rpc::Loader::Client> loaderClient_;

  bool namespaceReached_ = false;
  std::unique_ptr<base::rpc::Client> namespaceTransport_;
  std::unique_ptr<rpc::Vfs::Client> namespaceClient_;

  bool firmwareReached_ = false;
  std::unique_ptr<base::rpc::Client> firmwareTransport_;
  std::unique_ptr<rpc::Acpi::Client> firmwareClient_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, PowerImplementation &service)
      : executor_(executor), service_(service) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server =
        std::make_unique<rpc::Power::Server>(executor_, context.paramHandles.client, service_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  PowerImplementation &service_;
  std::vector<std::unique_ptr<rpc::Power::Server>> callers_;
};
} // namespace
} // namespace desktop::power

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();

  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  try {
    desktop::power::PowerImplementation service(executor, bootstrap);
    desktop::power::ProviderImplementation provided(executor, service);
    desktop::rpc::Provider::Server server(executor, provider, provided);
    server.start();

    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The power service stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Stopped answering, which should not have happened.");
  return 1;
}
