/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Power
 *   Desktop Core Program
 **********************************************************/
#include "holds.h"
#include "item.h"
#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <algorithm>
#include <bar/publisher.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/delivery.h>
#include <base/error.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/system.h>
#include <base/system/system.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/trace.h>
#include <cmath>
#include <cstdio>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <lock.capnp.h>
#include <lock.rpc.h>
#include <map>
#include <memory>
#include <optional>
#include <power.capnp.h>
#include <power.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <text/utf8.h>
#include <utility>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <vms.rpc.h>
#include <window.capnp.h>
#include <window.rpc.h>

// Shuts down or restarts the machine: closes windows, ends apps, flushes volumes, then asks the
// firmware or kernel to power off. Suspends it too, decides what closing the lid, the buttons and a
// long enough time without input do, and keeps the holds that keep it or the screen awake. See
// services/power.md.
namespace desktop::power {
namespace {

// How long a program has to exit before it is ended, and how long the firmware has to act on a
// power-off request. These are the sequence's only timeouts; every other step waits indefinitely
// for the service it called.
constexpr uint32_t kProgramGraceMilliseconds = 5000;
constexpr uint64_t kStopMilliseconds = 3000;

// How often watchers are told to re-read the batteries, for firmware that never sends battery
// notifications. Only fires while something is waiting in `watch`.
constexpr uint64_t kPollMilliseconds = 30000;

// How late the idle check may run, which lets it share an interrupt with other timers.
constexpr uint64_t kIdleSlack = 1'000'000;

// How long input may stop before the machine sleeps, on battery, plugged in and while the session
// is locked, used when the settings are unavailable. They match the schema's defaults.
constexpr uint64_t kFallbackSleepOnBattery = 15 * 60'000'000ull;
constexpr uint64_t kFallbackSleepOnAC = 30 * 60'000'000ull;
constexpr uint64_t kFallbackSleepLocked = 60'000'000ull;

// Microseconds on the monotonic clock, which the compositor's idle time is also measured on.
uint64_t monotonicNow() {
  uint64_t nanoseconds = 0;
  if (base::clockGet(Clock::kMonotonic, &nanoseconds) != SystemCallError::kSuccess) {
    return 0;
  }
  return nanoseconds / 1000;
}

// The rights a hold's end is handed out with: enough to pass it on and to see the service end, not
// to signal the end the service watches.
constexpr EventRights kHoldRights = EventRights::kTransfer | EventRights::kObserve;

::Power::Stage StageNow = ::Power::Stage::IDLE;

// Event count and the most recent event. Only accessed on the executor thread.
uint64_t EventCount = 0;
::Power::Event LastEvent = ::Power::Event::NONE;

// What the most recent suspend that slept left behind; see Power.Woken.
struct Woken {
  uint32_t refused = 0;
  uint32_t failed = 0;
};
Woken LastWoken;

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

// Callers waiting to be told a shutdown or restart failed.
std::vector<std::coroutine_handle<>> Refused;

// Suspends a caller until the sequence fails. A successful stop never resumes it.
class UntilRefused {
public:
  bool await_ready() const { return StageNow == ::Power::Stage::REFUSED; }

  void await_suspend(std::coroutine_handle<> handle) const { Refused.push_back(handle); }

  void await_resume() const {}
};

class PowerImplementation : public rpc::Power::Service {
public:
  PowerImplementation(base::Executor &executor, base::Channel registry)
      : executor_(executor),
        registryTransport_(executor, std::move(registry), rpc::ServiceRegistry::kInterfaceId),
        registry_(registryTransport_), reachingCompositor_(executor) {
    registryTransport_.start();
    Executor = &executor;
  }

  base::rpc::Handled shutdown(ShutdownContext context) override {
    return request(std::move(context), desktop::SystemPowerAction::kOff, 0);
  }

  base::rpc::Handled restart(RestartContext context) override {
    return request(std::move(context), desktop::SystemPowerAction::kReset, 0);
  }

  template <typename Context>
  base::rpc::Handled request(Context context, desktop::SystemPowerAction action,
                             uint64_t initiator) {
    co_await ask(context, action, context.params().getReason().cStr(),
                 context.params().getReadyToStop() ? initiator : 0);
  }

  base::rpc::Handled suspend(SuspendContext context) override {
    auto slept =
        co_await suspendMachine(context.params().getReason().cStr(), context.params().getForce());
    if (slept.error != SystemCallError::kSuccess) {
      context.fail(slept.error);
      co_return;
    }

    auto woken = context.results().initWoken();
    woken.setRefused(slept.woken.refused);
    woken.setFailed(slept.woken.failed);
    context.reply();
    co_return;
  }

  base::rpc::Handled watch(WatchContext context) override { return watchInto(std::move(context)); }

  base::rpc::Handled status(StatusContext context) override {
    return statusInto(std::move(context));
  }

  // Power's watch and status, or PowerStatus's, which give the same answers.
  template <typename Context> base::rpc::Handled watchInto(Context context) {
    // Started on the first watch rather than in main: nothing needs battery polls until someone
    // watches, and contacting other services before this one has accepted its first connection
    // deadlocks with the Loader, which is waiting in connect() for this service.
    watching();

    co_await UntilEvent(context.params().getSeen());

    context.results().setCount(EventCount);
    context.results().setEvent(LastEvent);
    context.results().setStage(StageNow);
    auto woken = context.results().initWoken();
    woken.setRefused(LastWoken.refused);
    woken.setFailed(LastWoken.failed);
    context.reply();
    co_return;
  }

  template <typename Context> base::rpc::Handled statusInto(Context context) {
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

  // Power.hold or PowerHold.hold from `session`'s program, which the Loader names `application`.
  // The hold is an event pair: the caller gets one end, and the hold lasts until this end sees it
  // close, which the caller ending does too. See services/power.md#holding-the-machine-awake.
  template <typename Context>
  base::rpc::Handled holdInto(Context context, uint64_t session, std::string application,
                              const base::Process &payer) {
    auto kind = context.params().getKind();
    auto reason = context.params().getReason();
    std::string_view text(reason.cStr(), reason.size());
    if (((kind != ::HoldKind::MACHINE) && (kind != ::HoldKind::DISPLAY)) || text.empty() ||
        (text.size() > Holds::kLongestReason)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (!desktop::text::valid(text)) {
      context.fail(SystemCallError::kIllegalSequence);
      co_return;
    }
    if (!holds_.room(session)) {
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }

    base::Event kept;
    base::Event given;
    try {
      auto [first, second] = base::EventRef::create();
      kept = std::move(first);
      given = second.duplicate(kHoldRights);
    } catch (const std::exception &thrown) {
      context.fail(base::errorOf(thrown));
      co_return;
    }

    // Kept while the program holds anything, to rank it (rankHolders).
    if (payer.valid() && !holderPayers_.contains(session)) {
      try {
        holderPayers_.emplace(session, payer.duplicate());
      } catch (const std::exception &thrown) {
        base::logWarning("%s cannot be ranked as in use: %s.", application.c_str(), thrown.what());
      }
    }

    auto display = kind == ::HoldKind::DISPLAY;
    auto identifier = holds_.add(session, display ? HoldKind::kDisplay : HoldKind::kMachine,
                                 std::string(text), application, monotonicNow());
    base::logInfo("%s %s: %s.", application.c_str(),
                  display ? "keeps the screen on while it shows a window"
                          : "keeps the machine awake",
                  reason.cStr());
    executor_.spawn(release(identifier, std::move(kept)));

    context.handles.hold = std::move(given);
    context.reply();
    holdsChanged();
    co_return;
  }

  // Power.holders or PowerStatus.holders.
  template <typename Context> base::rpc::Handled holdersInto(Context context) {
    auto listed = holds_.holders();
    auto holders = context.results().initHolders(listed.size());
    for (unsigned index = 0; index < listed.size(); ++index) {
      const auto &holder = listed[index];
      auto built = holders[index];
      built.setKind(holder.kind == HoldKind::kDisplay ? ::HoldKind::DISPLAY : ::HoldKind::MACHINE);
      built.setReason(holder.reason);
      built.setApplication(holder.application);
      built.setSince(holder.since);
      built.setInEffect(holder.inEffect);
    }
    context.reply();
    co_return;
  }

  // Follows the firmware's buttons, lid and batteries from the first connection, which is the
  // Loader's at boot: the manifest starts this service then, so the lid is acted on whether or not
  // anything has opened it. Not before the first connection; see watch().
  void following() {
    if (following_) {
      return;
    }

    following_ = true;
    executor_.spawn(follow());
  }

  // Polls the batteries for watchers on the first watch.
  void watching() {
    following();
    if (watching_) {
      return;
    }

    watching_ = true;
    executor_.spawn(poll());
  }

  // Serves the bar's battery, which follows the batteries from its first connection, after this
  // service has answered it, for the reason watch() gives. See item.h.
  void connectBattery(base::Channel client) {
    battery_.connect(std::move(client));
    if (!batteryFollowed_) {
      batteryFollowed_ = true;
      executor_.spawn(followBattery());
    }
  }

  // How a suspend ended: kSuccess once the machine has woken, or why it did not sleep.
  struct Slept {
    SystemCallError error = SystemCallError::kUnexpected;
    Woken woken;
  };

  // Suspends the machine and returns once it is awake, or why it did not sleep. The volumes are
  // flushed first, so a battery that runs out while it sleeps loses nothing written. The rest is
  // the Device Manager's, which is in the boot archive and so never waits on a disk it suspended;
  // see DeviceRegistry.suspend.
  base::Async<Slept> suspendMachine(std::string reason, bool force) {
    Slept slept;
    if (StageNow != ::Power::Stage::IDLE) {
      slept.error = SystemCallError::kNotReady;
      co_return slept;
    }

    DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kApp, "Power.suspend");
    enterStage(::Power::Stage::SUSPENDING);
    base::logInfo("Suspending: %s", reason.empty() ? "no reason given" : reason.c_str());

    // Covered first, so nothing of the session shows on waking until Lock decides whether to ask
    // for the password. See services/lock.md#sleeping. Then guests pause, so that their clocks
    // leave the sleep out (services/vms.md#host-sleep).
    (void)co_await tellLock(true);
    (void)co_await tellVmManager(true);

    auto flushed = co_await flushVolumes(false);
    if (flushed) {
      base::logInfo("Flushed %u volume(s); %u failed.", flushed->count, flushed->failed);
    }

    auto &error = slept.error;
    if (devicesClient_ || co_await open("devices", rpc::DeviceRegistry::kInterfaceId,
                                        devicesTransport_, devicesClient_)) {
      // Realtime, which the kernel advances by what the machine's clock counted asleep; the
      // monotonic clock does not count it.
      uint64_t asleep = 0;
      (void)base::clockGet(Clock::kRealtime, &asleep);
      auto request = devicesClient_->suspendRequest();
      request.setForce(force);
      auto answered = co_await request.send();
      error = answered.status();

      if (answered.ok()) {
        uint64_t awake = 0;
        (void)base::clockGet(Clock::kRealtime, &awake);
        auto results = answered.results();
        slept.woken = {.refused = results.getRefused(), .failed = results.getFailed()};
        LastWoken = slept.woken;
        base::logInfo("Woke after %llu s; %u device(s) slept, %u left awake, %u did not resume.",
                      static_cast<unsigned long long>((awake - asleep) / 1000000000),
                      results.getSuspended(), slept.woken.refused, slept.woken.failed);
      } else if (error == SystemCallError::kNoCall) {
        base::logInfo("This machine cannot suspend.");
      } else {
        base::logError("Suspending failed with %ld.", static_cast<long>(error));
      }
    }

    // The lid as the suspend leaves it. The firmware's `resumed` event has the watch loop read it
    // too, but that reading may come before or after this one, and the event may be replaced by a
    // later one before the loop asks.
    if (firmwareClient_) {
      (void)co_await followLid(*firmwareClient_);
    }
    StageNow = ::Power::Stage::IDLE;

    // The idle countdown starts again from here whether or not the machine slept: the monotonic
    // clock did not count the sleep, so the compositor's idle time still includes everything before
    // it, and a machine that could not sleep should not try again at once.
    quietSince_ = monotonicNow();
    rethinkIdle();

    report(error == SystemCallError::kSuccess ? ::Power::Event::RESUMED
                                              : ::Power::Event::STAGE_CHANGED);
    (void)co_await tellVmManager(false);
    (void)co_await tellLock(false);

    // A lid closed while this ran, such as while the devices resumed, is acted on now that another
    // suspend can start.
    if (std::exchange(lidClosedWhileBusy_, false) && lidOpen_ && !*lidOpen_ &&
        (lidClose() == "sleep")) {
      executor_.spawn(suspendForLid());
    }
    co_return slept;
  }

private:
  // Ranks each program with a hold in effect as visible (processSetBand): one keeping the machine
  // awake, or the screen while it shows a window, is in use. Takes that back from the rest.
  void rankHolders() {
    auto sessions = holds_.effectSessions();
    auto rank = [this](uint64_t session, ProcessBand band) {
      auto payer = holderPayers_.find(session);
      if (payer == holderPayers_.end()) {
        return;
      }
      auto error = base::processSetBand(payer->second.handle(), ProcessBandSource::kHolds, band,
                                        base::systemHandle());
      if ((error != SystemCallError::kSuccess) && (error != SystemCallError::kPeerClosed)) {
        base::logWarning("A program holding the machine awake could not be ranked for memory: %ld.",
                         static_cast<long>(error));
      }
    };
    for (auto session : rankedHolders_) {
      if (!std::ranges::contains(sessions, session)) {
        rank(session, ProcessBand::kNone);
      }
    }
    for (auto session : sessions) {
      if (!std::ranges::contains(rankedHolders_, session)) {
        rank(session, ProcessBand::kVisible);
      }
    }
    rankedHolders_ = std::move(sessions);
    std::erase_if(holderPayers_, [this](const auto &entry) { return !holds_.holds(entry.first); });
  }

  // Ends a hold once its holder closes its end, or ends.
  base::Task release(uint64_t identifier, base::Event kept) {
    auto status = co_await base::Awaitable(executor_, kept.handle(), kSignalPeerClosed);
    if (status != SystemCallError::kSuccess) {
      // The hold would otherwise last for the rest of the service's run.
      base::logError("Watching a hold failed with %ld; it is released.", static_cast<long>(status));
    }
    if (holds_.remove(identifier)) {
      holdsChanged();
    }
  }

  // A hold was taken or released, or a display hold's effect changed: watchers and the bar's
  // battery hear of it, the compositor is told who holds the display, and idle sleep decides
  // again. The idle countdown starts over when the last hold in effect ends, as after a suspend,
  // so the machine does not sleep the moment a long video ends.
  void holdsChanged() {
    report(::Power::Event::HOLDERS_CHANGED);
    tellCompositor();
    rankHolders();

    auto awake = holds_.awake();
    if (awake != awake_) {
      awake_ = awake;
      if (!awake) {
        quietSince_ = monotonicNow();
      }
      rethinkIdle();
    }
  }

  // Sends the compositor the programs holding the display, one call at a time and in order, the
  // latest set last. The first starts following which of them show a window.
  void tellCompositor() {
    if (tellingCompositor_) {
      tellAgain_ = true;
      return;
    }
    if (holds_.displaySessions() == toldCompositor_) {
      return;
    }
    tellingCompositor_ = true;
    executor_.spawn(sendDisplayHolders());
  }

  base::Task sendDisplayHolders() {
    auto *compositor = co_await reachCompositor();
    if (compositor && !followingShowing_) {
      followingShowing_ = true;
      executor_.spawn(followShowing(*compositor));
    }
    do {
      tellAgain_ = false;
      auto sessions = holds_.displaySessions();
      if (!compositor || (sessions == toldCompositor_)) {
        continue;
      }
      auto request = compositor->holdDisplayRequest();
      auto listed = request.initSessions(sessions.size());
      for (unsigned index = 0; index < sessions.size(); ++index) {
        listed.set(index, sessions[index]);
      }
      auto answered = co_await request.send();
      if (!answered.ok()) {
        base::logError("Telling the compositor who holds the screen on failed with %ld.",
                       static_cast<long>(answered.status()));
      }
      toldCompositor_ = std::move(sessions);
    } while (tellAgain_);
    tellingCompositor_ = false;
  }

  // Follows which programs holding the display show a window, which decides whether their holds
  // apply. The compositor answers once when asked and then whenever that changes.
  base::Task followShowing(rpc::Compositor::Client &compositor) {
    uint64_t seen = 0;
    for (;;) {
      auto request = compositor.displayHoldersRequest();
      request.setSeen(seen);
      auto answered = co_await request.send();
      if (!answered.ok()) {
        base::logError("Following which display holders show a window failed with %ld; their "
                       "holds no longer change.",
                       static_cast<long>(answered.status()));
        co_return;
      }
      seen = answered.results().getCount();
      std::vector<uint64_t> showing;
      for (auto session : answered.results().getShowing()) {
        showing.push_back(session);
      }
      if (holds_.show(showing)) {
        holdsChanged();
      }
    }
  }

  // Tells Lock the machine is about to sleep, which covers the session, or has woken, whether or
  // not it slept. A Lock that cannot be reached leaves the session as it was.
  base::Async<bool> tellLock(bool sleeping) {
    if (!lockClient_ &&
        !co_await open("lock", rpc::Lock::kInterfaceId, lockTransport_, lockClient_)) {
      co_return false;
    }
    auto status = sleeping ? (co_await lockClient_->sleepingRequest().send()).status()
                           : (co_await lockClient_->wokeRequest().send()).status();
    if (status != SystemCallError::kSuccess) {
      base::logWarning("Lock refused %s with %ld.", sleeping ? "covering the session" : "the wake",
                       static_cast<long>(status));
    }
    co_return status == SystemCallError::kSuccess;
  }

  // Tells VmManager the machine is about to sleep, which pauses every guest, or has
  // woken, whether or not it slept, which resumes those that ran.
  base::Async<bool> tellVmManager(bool sleeping) {
    if (!vmManagerClient_ && !co_await open("vms", rpc::VmManager::kInterfaceId,
                                            vmManagerTransport_, vmManagerClient_)) {
      co_return false;
    }
    auto request = vmManagerClient_->sleepingRequest();
    request.setSleeping(sleeping);
    auto status = (co_await request.send()).status();
    if (status != SystemCallError::kSuccess) {
      base::logWarning("VmManager refused %s with %ld.",
                       sleeping ? "pausing its guests" : "resuming its guests",
                       static_cast<long>(status));
    }
    co_return status == SystemCallError::kSuccess;
  }

  // Has VmManager save every Linux guest as the machine is about to stop, and hold what
  // would start one until told, with `stopping` false, that the machine goes on.
  base::Async<bool> saveGuests(bool stopping) {
    DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kApp, "Power.saveGuests");
    if (stopping) {
      enterStage(::Power::Stage::SAVING_GUESTS);
    }
    if (!vmManagerClient_ && !co_await open("vms", rpc::VmManager::kInterfaceId,
                                            vmManagerTransport_, vmManagerClient_)) {
      co_return false;
    }
    auto request = vmManagerClient_->stoppingRequest();
    request.setStopping(stopping);
    auto status = (co_await request.send()).status();
    if (status != SystemCallError::kSuccess) {
      base::logWarning("VmManager refused %s with %ld.",
                       stopping ? "saving its guests" : "going on", static_cast<long>(status));
    }
    co_return status == SystemCallError::kSuccess;
  }

  // Forwards firmware button and battery events to this service's watchers.
  base::Task follow() {
    auto *firmware = co_await reachFirmware();
    if (!firmware) {
      // As on the virt board, so nothing to suspend with either.
      base::logInfo("No firmware device; power button and battery events are unavailable.");
      co_return;
    }

    executor_.spawn(sleepWhenIdle(*firmware));
    executor_.spawn(followLocked());
    executor_.spawn(choosePerformance());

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
        executor_.spawn(sleepForButton("the power button was pressed"));
        break;
      case ::Event::SLEEP_BUTTON:
        report(::Power::Event::SLEEP_BUTTON);
        executor_.spawn(sleepForButton("the sleep button was pressed"));
        break;
      case ::Event::BATTERY_CHANGED:
        report(::Power::Event::BATTERY_CHANGED);
        // The AC adapter may be what changed, which chooses the idle timeout and how balanced the
        // processors are.
        rethinkIdle();
        executor_.spawn(choosePerformance());
        break;
      case ::Event::BRIGHTNESS_UP:
      case ::Event::BRIGHTNESS_DOWN:
      case ::Event::MICROPHONE_MUTE:
        // The compositor watches the firmware for these itself.
      case ::Event::WIRELESS_BUTTON:
        // The wireless service watches the firmware for this itself.
      case ::Event::LID_CHANGED:
        // Read below.
      case ::Event::RESUMED:
        // This service asked for the suspend, reports its end itself, and rereads the lid below.
      case ::Event::NONE:
        break;
      }

      // Read after every event, since watch keeps only the latest and a lid change can be
      // replaced by another before this asks again. The compositor reads it too, for blanking.
      co_await followLid(*firmware);
    }
  }

  // Suspends on a transition to closed, if `system.power.lidClose` says to. Only a transition: the
  // first reading, and the first after each wake, only record the state, so a machine started or
  // woken with its lid shut stays up. A close seen while a suspend or a stop is under way is held
  // until it ends; see suspendMachine.
  base::Async<bool> followLid(rpc::Acpi::Client &firmware) {
    auto read = co_await firmware.lidRequest().send();
    if (!read.ok() || !read.results().getPresent()) {
      co_return false;
    }

    // Counted by the firmware service, so a reading requested before the machine slept and
    // answered after it woke counts as after.
    auto open = read.results().getOpen();
    auto wakes = read.results().getWakes();
    auto woke = lidWakes_ != wakes;
    auto closed = lidOpen_ && *lidOpen_ && !open && !woke;
    lidOpen_ = open;
    lidWakes_ = wakes;
    if (open || woke) {
      // A close held from before the sleep, or one the lid has since undone.
      lidClosedWhileBusy_ = false;
    }
    if (!closed || (lidClose() != "sleep")) {
      co_return true;
    }

    if (StageNow != ::Power::Stage::IDLE) {
      lidClosedWhileBusy_ = true;
      co_return true;
    }

    // In its own task, so this one goes on to hear the firmware's events while the machine
    // suspends; the lid opening is one of them.
    executor_.spawn(suspendForLid());
    co_return true;
  }

  // Suspends for the lid, unless the compositor shows workspaces on a display other than the
  // built-in one: closing the lid then takes only the built-in display away, and the machine goes
  // on as with the lid open (services/windows.md, Workspaces).
  base::Task suspendForLid() {
    if (co_await otherDisplayInUse()) {
      base::logInfo("The lid was closed with another display in use; the machine goes on.");
      co_return;
    }
    auto slept = co_await suspendMachine("the lid was closed", false);
    if (slept.error == SystemCallError::kNoCall) {
      base::logInfo("The lid was closed, and the screen is off instead.");
    }
  }

  // The power and sleep buttons both suspend. A press while a suspend is under way, such as the
  // one that woke the machine if the firmware reports it before the devices have resumed, finds the
  // stage not idle and is dropped.
  base::Task sleepForButton(const char *reason) {
    auto slept = co_await suspendMachine(reason, false);
    if (slept.error == SystemCallError::kNotReady) {
      base::logInfo("Ignoring a button pressed while the machine is stopping or suspending.");
    }
  }

  // The `system.power` settings, opened on first use and followed after that. Null if they cannot
  // be read, and then the schema's defaults apply.
  settings::Store *powerSettings() {
    if (settingsOpened_) {
      return settings_.get();
    }

    settingsOpened_ = true;
    settings::Diagnostic error;
    settings_ = settings::domain::open({}, "system.power", error);
    if (!settings_ || !error.message.empty()) {
      base::logWarning("The power settings could not be read: %s.", error.format().c_str());
    }
    if (!settings_) {
      return nullptr;
    }

    for (const auto *key : {"sleepOnBattery", "sleepOnAC", "idleWhileLocked"}) {
      settings_->subscribe(key, [this](std::string_view, const settings::Value *,
                                       const settings::Value *) { rethinkIdle(); });
    }
    settings_->subscribe("performance",
                         [this](std::string_view, const settings::Value *,
                                const settings::Value *) { executor_.spawn(choosePerformance()); });
    settingsWatcher_ = std::make_unique<settings::Watcher>(
        executor_, *settings_, settings::Roots{}, "system.power",
        [](const settings::Diagnostic &error) {
          base::logWarning("The power settings were not applied: %s.", error.format().c_str());
        });
    return settings_.get();
  }

  // `system.power.lidClose`. "sleep" if the settings cannot be read, which is the schema's default.
  std::string lidClose() {
    auto *store = powerSettings();
    auto *value = store ? store->get("lidClose") : nullptr;
    return (value && value->isString()) ? std::string(value->asString()) : "sleep";
  }

  // The minutes of `key` in the power settings, in microseconds.
  uint64_t savedMinutes(const char *key, uint64_t fallback) {
    auto *store = powerSettings();
    auto *minutes = store ? store->get(key) : nullptr;
    if (minutes == nullptr || !minutes->isNumber()) {
      return fallback;
    }
    // The schema bounds the minutes, so the product cannot overflow.
    return static_cast<uint64_t>(std::llround(std::max(minutes->asNumber(), 0.0) * 60'000'000.0));
  }

  // How long input may stop before the machine sleeps, in microseconds, on battery or plugged in,
  // and while the session is locked, where that is sooner. Zero never sleeps.
  uint64_t sleepAfter(bool onBattery) {
    auto after = onBattery ? savedMinutes("sleepOnBattery", kFallbackSleepOnBattery)
                           : savedMinutes("sleepOnAC", kFallbackSleepOnAC);
    if (locked_ && !lockedStayedUp_) {
      auto locked = savedMinutes("idleWhileLocked", kFallbackSleepLocked);
      after = (after && locked) ? std::min(after, locked) : std::max(after, locked);
    }
    return after;
  }

  // Follows whether the session is locked, for the timeout that applies while it is.
  base::Task followLocked() {
    auto *compositor = co_await reachCompositor();
    if (!compositor) {
      co_return;
    }
    uint32_t seen = 0;
    for (;;) {
      auto request = compositor->lockedRequest();
      request.setSince(seen);
      auto answered = co_await request.send();
      if (!answered.ok()) {
        base::logWarning("Following the session's lock failed with %ld.",
                         static_cast<long>(answered.status()));
        locked_ = false;
        co_return;
      }
      seen = answered.results().getGeneration();
      locked_ = answered.results().getLocked();
      lockedSince_ = monotonicNow();
      lockedStayedUp_ = false;
      rethinkIdle();
    }
  }

  // Suspends the machine once neither the compositor nor a suspend has seen input for
  // system.power's sleepOnBattery, sleepOnAC or idleWhileLocked minutes. Runs one check at a time,
  // each at the earliest moment the machine could be due, and a setting or the AC adapter changing
  // brings the next forward: see rethinkIdle. Started once the firmware is reached, since a machine
  // without it cannot suspend, and ends at once on one whose firmware says it cannot either.
  base::Task sleepWhenIdle(rpc::Acpi::Client &firmware) {
    auto sleeps = co_await firmware.sleepStateRequest().send();
    if (sleeps.ok() && !sleeps.results().getOffered()) {
      co_return;
    }

    try {
      idleTimer_ = base::Timer::create();
    } catch (const std::exception &thrown) {
      base::logWarning("Could not make the idle timer (%s); the machine will not sleep when idle.",
                       thrown.what());
      co_return;
    }

    quietSince_ = monotonicNow();
    idleTimer_.setAfter(std::chrono::microseconds(0));
    for (;;) {
      auto status = co_await base::Awaitable(executor_, idleTimer_.handle());
      if (status != SystemCallError::kSuccess) {
        base::logError("Waiting for the machine to go idle failed with %ld.",
                       static_cast<long>(status));
        co_return;
      }

      idleRethought_ = false;
      auto wait = co_await untilIdleSleep(firmware);
      if (idleRethought_) {
        // Something changed while that ran; it decides again with the new state.
        idleTimer_.setAfter(std::chrono::microseconds(0));
      } else if (wait) {
        idleTimer_.setAfter(std::chrono::microseconds(*wait),
                            std::chrono::microseconds(kIdleSlack));
      } else {
        // Arming unsignals the timer and cancelling leaves it unarmed, so the wait lasts until
        // rethinkIdle.
        idleTimer_.setAfter(std::chrono::microseconds(kIdleSlack));
        idleTimer_.cancel();
      }
    }
  }

  // Tells the kernel how the processors trade speed for power (kernel/performance.md): as
  // `system.power.performance` says, with balanced favoring speed plugged in and battery life on
  // battery, which counts as only when an adapter says it is offline, as for the idle timeouts.
  // Runs again for every firmware event, since the adapter may be what changed, and for a change
  // to the setting. One at a time: a request made meanwhile runs once the current one ends, so the
  // last word is the latest reading.
  base::Task choosePerformance() {
    if (choosingPerformance_) {
      chooseAgain_ = true;
      co_return;
    }
    choosingPerformance_ = true;
    do {
      chooseAgain_ = false;
      auto *firmware = co_await reachFirmware();
      if (!firmware) {
        break;
      }
      auto adapter = co_await firmware->acAdapterRequest().send();
      auto onBattery =
          adapter.ok() && adapter.results().getPresent() && !adapter.results().getOnline();

      auto *store = powerSettings();
      auto *value = store ? store->get("performance") : nullptr;
      auto chosen = (value && value->isString()) ? value->asString() : std::string_view("balanced");
      auto preference = (chosen == "performance")  ? PerformancePreference::kPerformance
                        : (chosen == "efficiency") ? PerformancePreference::kEfficiency
                        : onBattery                ? PerformancePreference::kBalancedEfficiency
                                                   : PerformancePreference::kBalancedPerformance;
      if (preference == performancePreference_) {
        continue;
      }

      auto error = base::systemPerformancePreference(base::systemHandle(), preference);
      if (error == SystemCallError::kSuccess) {
        static constexpr const char *kNames[] = {"speed", "speed with balance",
                                                 "battery life with balance", "battery life"};
        base::logInfo("The processors now favor %s.", kNames[static_cast<uint32_t>(preference)]);
        performancePreference_ = preference;
      } else if (error != SystemCallError::kNoCall) {
        base::logWarning("Setting the processors' performance preference failed: %ld.",
                         static_cast<long>(error));
      }
    } while (chooseAgain_);
    choosingPerformance_ = false;
  }

  // Has sleepWhenIdle decide again at once, because the timeout or what it is counted from may
  // have changed.
  void rethinkIdle() {
    if (!idleTimer_.valid()) {
      return;
    }
    idleRethought_ = true;
    idleTimer_.setAfter(std::chrono::microseconds(0));
  }

  // Suspends the machine if it has been idle long enough. Returns how long until it could next be,
  // or nothing if it never will until rethinkIdle: no timeout, or no compositor to ask.
  base::Async<std::optional<uint64_t>> untilIdleSleep(rpc::Acpi::Client &firmware) {
    // A hold in effect keeps the machine up until it ends, which starts the countdown over.
    if (holds_.awake()) {
      co_return std::nullopt;
    }

    // As the compositor decides which screen timeout applies: on battery only when an adapter says
    // it is offline, so a machine that cannot tell counts as plugged in.
    auto adapter = co_await firmware.acAdapterRequest().send();
    auto onBattery =
        adapter.ok() && adapter.results().getPresent() && !adapter.results().getOnline();
    auto after = sleepAfter(onBattery);
    if (!after) {
      co_return std::nullopt;
    }

    // Not idle for long enough since the last suspend, or since the session was locked, so the
    // compositor need not be asked.
    auto now = monotonicNow();
    auto since = locked_ ? std::max(quietSince_, lockedSince_) : quietSince_;
    auto quiet = now - std::min(since, now);
    if (quiet < after) {
      co_return after - quiet;
    }

    auto *compositor = co_await reachCompositor();
    if (!compositor) {
      co_return std::nullopt;
    }
    auto idle = co_await compositor->idleRequest().send();
    if (!idle.ok()) {
      base::logWarning("Asking the compositor how long it has been idle failed with %ld; the "
                       "machine will not sleep when idle.",
                       static_cast<long>(idle.status()));
      co_return std::nullopt;
    }

    quiet = std::min(quiet, idle.results().getMicroseconds());
    if (quiet < after) {
      co_return after - quiet;
    }
    // Taken while the compositor was asked.
    if (holds_.awake()) {
      co_return std::nullopt;
    }

    char reason[64];
    snprintf(reason, sizeof(reason), "no input for %g minute(s) %s%s",
             static_cast<double>(after) / 60'000'000.0, onBattery ? "on battery" : "plugged in",
             locked_ ? ", locked" : "");
    auto slept = co_await suspendMachine(reason, false);

    // Counted again from when the attempt ended, whether or not the machine slept. One that did not
    // is not asked again as often as a locked session would: each attempt covers the screen and
    // flushes the volumes.
    lockedStayedUp_ = locked_ && (slept.error != SystemCallError::kSuccess);
    after = sleepAfter(onBattery);
    co_return after ? std::optional(after) : std::nullopt;
  }

  // Shows the first installed battery on the bar, read again after every event, which the polls for
  // firmware that never notifies are among. Nothing on a machine without firmware to ask.
  base::Task followBattery() {
    watching();
    uint64_t seen = EventCount;
    while (co_await showBattery()) {
      co_await UntilEvent(seen);
      seen = EventCount;
    }
  }

  base::Async<bool> showBattery() {
    auto *firmware = co_await reachFirmware();
    if (!firmware) {
      co_return false;
    }
    auto adapter = co_await firmware->acAdapterRequest().send();
    auto present = adapter.ok() && adapter.results().getPresent();
    auto online = adapter.ok() && adapter.results().getOnline();
    auto batteries = co_await firmware->batteriesRequest().send();
    std::optional<Battery> first;
    if (batteries.ok()) {
      for (auto reading : batteries.results().getBatteries()) {
        if (!reading.getInstalled()) {
          continue;
        }
        first = Battery{
            .path = reading.getPath().cStr(),
            .model = reading.getModel().cStr(),
            .serial = reading.getSerial().cStr(),
            .remaining = reading.getRemaining(),
            .lastFull = reading.getLastFull(),
            .designCapacity = reading.getDesignCapacity(),
            .rate = reading.getRate(),
            .seconds = reading.getSeconds(),
            .voltage = reading.getVoltage(),
            .cycles = reading.getCycles(),
            .percent = reading.getPercent(),
            .installed = true,
            .milliwattHours = reading.getMilliwattHours(),
            .discharging = reading.getDischarging(),
            .charging = reading.getCharging(),
            .critical = reading.getCritical(),
        };
        break;
      }
    }
    const auto *battery = first ? &*first : nullptr;
    almostEmpty_ = almostEmpty(battery, online, almostEmpty_);
    battery_.publish(batteryItem(battery, online, present, holds_.holders(), almostEmpty_));
    co_return true;
  }

  // Periodically reports a battery change so watchers re-read firmware that never notifies.
  base::Task poll() {
    auto timer = base::Timer::create();
    while (true) {
      timer.setAfter(std::chrono::microseconds(kPollMilliseconds * 1000),
                     std::chrono::microseconds(kPollMilliseconds * 1000 / 4));
      if (co_await base::Awaitable(executor_, timer.handle()) != SystemCallError::kSuccess) {
        co_return;
      }

      if (!Watchers.empty() && (StageNow == ::Power::Stage::IDLE)) {
        report(::Power::Event::BATTERY_CHANGED);
      }
    }
  }

  // Starts the stop sequence and replies only if it fails.
  //
  // The sequence runs as a separate task because the caller is usually an app that the sequence
  // ends, which closes the channel this handler would reply on.
  template <typename Context>
  base::Async<bool> ask(Context &context, desktop::SystemPowerAction action, std::string reason,
                        uint64_t initiator) {
    if (StageNow == ::Power::Stage::IDLE) {
      action_ = action;
      executor_.spawn(sequence(action, std::move(reason), initiator));
    } else if ((StageNow == ::Power::Stage::SUSPENDING) || (action != action_)) {
      // A repeat of the running request waits with the first; a conflicting one is refused.
      context.fail(SystemCallError::kNotReady);
      co_return false;
    }

    co_await UntilRefused();

    context.fail(failure_);
    co_return false;
  }

  // Runs the stop sequence. A failed step is logged and skipped; the sequence always continues.
  base::Task sequence(desktop::SystemPowerAction action, std::string reason, uint64_t initiator) {
    auto restarting = action == desktop::SystemPowerAction::kReset;
    base::logInfo("%s: %s", restarting ? "Restarting" : "Shutting down",
                  reason.empty() ? "no reason given" : reason.c_str());

    co_await closeWindows();
    co_await saveGuests(true);
    co_await endPrograms(kProgramGraceMilliseconds, initiator);
    auto flushed = co_await flushVolumes(true);

    if (flushed) {
      base::logInfo("Flushed %u volume(s); %u failed.", flushed->count, flushed->failed);
    }

    // Reached before the devices are told, so nothing is opened through the Device Manager once
    // they have been.
    (void)co_await reachFirmware();
    co_await prepareDevices(true);

    // The machine may stop in the next call, so publish this thread's stage timings now.
    base::traceFlush();

    enterStage(::Power::Stage::STOPPING);
    failure_ = co_await stopMachine(action);

    base::logError("%s failed (%ld).", restarting ? "Restart" : "Shutdown",
                   static_cast<long>(failure_));
    enterStage(::Power::Stage::REFUSED);
    co_await saveGuests(false);

    auto waiting = std::move(Refused);
    Refused.clear();
    for (auto handle : waiting) {
      executor_.ready(handle);
    }

    StageNow = ::Power::Stage::IDLE;
    action_ = desktop::SystemPowerAction::kOff;
  }

  base::Async<bool> closeWindows() {
    DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kApp, "Power.closeWindows");
    enterStage(::Power::Stage::CLOSING_WINDOWS);

    auto *compositor = co_await reachCompositor();
    if (!compositor) {
      co_return false;
    }

    // Advisory: clients may ignore it, and the next step ends them regardless. The compositor
    // replies once the requests are sent, without waiting for any window to close.
    auto asked = co_await compositor->closeAllRequest().send();
    if (!asked.ok()) {
      base::logError("Asking the windows to close failed with %ld.",
                     static_cast<long>(asked.status()));
      co_return false;
    }

    co_return true;
  }

  // Ends apps only. Services stay up because the file systems they provide back the demand-paged
  // code of every remaining process; ending them would make those processes fault. Services stop
  // when the machine does.
  base::Async<bool> endPrograms(uint32_t grace, uint64_t initiator) {
    DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kApp, "Power.endPrograms");
    enterStage(::Power::Stage::ENDING_PROGRAMS);

    auto *loader = co_await reachLoader();
    if (!loader) {
      co_return false;
    }

    auto request = loader->endProgramsRequest();
    request.setScope(::ProgramScope::APPS);
    request.setGraceMilliseconds(grace);
    request.setInitiator(initiator);

    auto answered = co_await request.send();
    if (!answered.ok()) {
      base::logError("Ending the programs failed with %ld.", static_cast<long>(answered.status()));
      co_return false;
    }

    co_return answered.results().getRemaining() == 0;
  }

  struct FlushCounts {
    uint32_t count;
    uint32_t failed;
  };

  // `stage` is false for a suspend, which reports its own.
  base::Async<std::optional<FlushCounts>> flushVolumes(bool stage) {
    DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kApp, "Power.flushVolumes");
    if (stage) {
      enterStage(::Power::Stage::FLUSHING);
    }

    // The kept log's last chance: nothing the Logger copies after the flush reaches the volume.
    base::logSync();

    auto *namespaceTree = co_await reachNamespace();
    if (!namespaceTree) {
      co_return std::nullopt;
    }

    auto answered = co_await namespaceTree->flushRequest().send();
    if (!answered.ok()) {
      base::logError("Flushing the volumes failed with %ld.", static_cast<long>(answered.status()));
      co_return std::nullopt;
    }

    co_return std::optional<FlushCounts>{
        FlushCounts{answered.results().getFlushed(), answered.results().getFailed()}};
  }

  // Tells every device the machine is stopping, after the flush so what reaches a drive before its
  // notification is everything there is.
  //
  // Services keep running and paging code in from volumes until the power goes (the first time this
  // ran on the hardware device set, a service read libsettings.so between an NVMe controller's
  // shutdown and the reply), and a drive asked for more is brought back by its driver. So this is
  // called again, not as a stage, immediately before each power action; a device still prepared
  // answers at once.
  base::Async<bool> prepareDevices(bool stage) {
    if (stage) {
      enterStage(::Power::Stage::PREPARING_DEVICES);
    }

    DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kApp, "Power.prepareDevices");
    if (!devicesClient_ && !co_await open("devices", rpc::DeviceRegistry::kInterfaceId,
                                          devicesTransport_, devicesClient_)) {
      co_return false;
    }

    auto answered = co_await devicesClient_->prepareToStopRequest().send();
    if (!answered.ok()) {
      base::logError("Preparing the devices failed with %ld.",
                     static_cast<long>(answered.status()));
      co_return false;
    }

    if (stage) {
      base::logInfo("Prepared %u device(s) for the machine stopping.",
                    answered.results().getPrepared());
    }

    co_return true;
  }

  // Powers off or resets. Uses the firmware device when present: on a PC the Acpi service, since
  // \_S5_ comes from the DSDT and needs the interpreter, and on a Mac its SMC, which turns it off
  // and is told of a restart. Otherwise falls back to the kernel: PSCI on the virt board, a Mac's
  // watchdog, or a reset ladder on a PC without ACPI.
  base::Async<SystemCallError> stopMachine(desktop::SystemPowerAction action) {
    auto restarting = action == desktop::SystemPowerAction::kReset;

    if (auto *firmware = co_await reachFirmware()) {
      co_await prepareDevices(false);

      // Neither request replies on success. Wait for a failure or a bounded time, then fall back to
      // the kernel.
      base::Delivery<bool> over(executor_);
      executor_.spawn(askToStop(*firmware, restarting, over.sender()));
      executor_.spawn(giveUpOnStop(over.sender()));
      (void)co_await over;
    }

    auto system = base::systemHandle();
    if (!system.isValid()) {
      // The manifest grants the power authority, so this means a broken install.
      base::logError("No power authority handle; cannot shut down.");
      co_return SystemCallError::kAccessDenied;
    }

    co_await prepareDevices(false);
    auto error = base::systemPower(system, action);
    co_return (error == SystemCallError::kSuccess) ? SystemCallError::kUnexpected : error;
  }

  base::Task askToStop(rpc::Acpi::Client &firmware, bool restarting,
                       base::Delivery<bool>::Sender over) {
    auto status = restarting ? (co_await firmware.resetRequest().send()).status()
                             : (co_await firmware.powerOffRequest().send()).status();
    base::logDebug("The firmware did not stop the machine: %ld.", static_cast<long>(status));
    over(true);
  }

  base::Task giveUpOnStop(base::Delivery<bool>::Sender over) {
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::microseconds(kStopMilliseconds * 1000));
    co_await base::Awaitable(executor_, timer.handle());
    over(true);
  }

  // Whether Compositor.outputs says a display other than the built-in one is in use. No when the
  // compositor cannot be asked, so the lid suspends as it would without one.
  base::Async<bool> otherDisplayInUse() {
    auto *compositor = co_await reachCompositor();
    if (!compositor) {
      co_return false;
    }
    auto request = compositor->outputsRequest();
    request.setSince(0);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return false;
    }
    for (auto output : answer.results().getOutputs()) {
      if (output.getInUse() && !output.getBuiltIn()) {
        co_return true;
      }
    }
    co_return false;
  }

  base::Async<rpc::Compositor::Client *> reachCompositor() {
    auto turn = co_await reachingCompositor_.lock();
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

  // Opens firmware/0 through the Device Manager; the Acpi service registers as a device, not a
  // service. Returns null on a machine without one, such as the virt board.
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
      base::logInfo("No firmware device (%ld).", static_cast<long>(opened.status()));
      co_return nullptr;
    }

    firmwareTransport_ = std::make_unique<base::rpc::Client>(
        executor_, opened.handles.device.take(), rpc::Acpi::kInterfaceId);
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

    transport =
        std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(), interface);
    client = std::make_unique<Client>(*transport);
    transport->start();
    co_return true;
  }

  base::Executor &executor_;
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;
  bool following_ = false;
  bool watching_ = false;
  desktop::SystemPowerAction action_ = desktop::SystemPowerAction::kOff;

  // The lid as last read, or nothing before the first reading, and the firmware's count of wakes
  // with it.
  std::optional<bool> lidOpen_;
  uint64_t lidWakes_ = 0;
  // A transition to closed seen while a suspend or a stop was under way, for suspendMachine to act
  // on once it ends.
  bool lidClosedWhileBusy_ = false;
  bool settingsOpened_ = false;
  std::unique_ptr<settings::Store> settings_;

  // What choosePerformance last gave the kernel, or nothing before it has, and whether it is
  // running or should run again when it ends.
  std::optional<PerformancePreference> performancePreference_;
  bool choosingPerformance_ = false;
  bool chooseAgain_ = false;
  std::unique_ptr<settings::Watcher> settingsWatcher_;
  SystemCallError failure_ = SystemCallError::kUnexpected;

  // Idle sleep: when the countdown last started over (the service started, or a suspend ended),
  // the timer sleepWhenIdle waits on, and whether rethinkIdle ran during its current check.
  uint64_t quietSince_ = 0;

  // Whether the session is locked and since when, and whether the machine failed to sleep in that
  // time, which leaves it to the ordinary timeouts.
  bool locked_ = false;
  uint64_t lockedSince_ = 0;
  bool lockedStayedUp_ = false;
  base::Timer idleTimer_;
  bool idleRethought_ = false;

  // Held while it is opened, which more than one caller may ask for at once.
  base::AsyncMutex reachingCompositor_;
  bool compositorReached_ = false;
  std::unique_ptr<base::rpc::Client> compositorTransport_;
  std::unique_ptr<rpc::Compositor::Client> compositorClient_;

  bool loaderReached_ = false;
  std::unique_ptr<base::rpc::Client> loaderTransport_;
  std::unique_ptr<rpc::Loader::Client> loaderClient_;

  bool namespaceReached_ = false;
  std::unique_ptr<base::rpc::Client> namespaceTransport_;
  std::unique_ptr<rpc::Vfs::Client> namespaceClient_;

  // Kept once opened, since prepareDevices runs again just before each power action.
  std::unique_ptr<base::rpc::Client> devicesTransport_;
  std::unique_ptr<rpc::DeviceRegistry::Client> devicesClient_;
  std::unique_ptr<base::rpc::Client> lockTransport_;
  std::unique_ptr<rpc::Lock::Client> lockClient_;
  std::unique_ptr<base::rpc::Client> vmManagerTransport_;
  std::unique_ptr<rpc::VmManager::Client> vmManagerClient_;

  bool firmwareReached_ = false;
  std::unique_ptr<base::rpc::Client> firmwareTransport_;
  std::unique_ptr<rpc::Acpi::Client> firmwareClient_;

  // The holds, whether any in effect kept the machine awake when they last changed, and what the
  // compositor was last told of those on the display.
  Holds holds_;

  // The process of each program with a hold, and the programs rankHolders last ranked.
  std::map<uint64_t, base::Process> holderPayers_;
  std::vector<uint64_t> rankedHolders_;
  bool awake_ = false;
  std::vector<uint64_t> toldCompositor_;
  bool tellingCompositor_ = false;
  bool tellAgain_ = false;
  bool followingShowing_ = false;

  // The bar's battery, which only reads.
  bar::Actions batteryActions_;
  bar::Publisher battery_{executor_, batteryActions_};
  // Whether the bar's battery was almost empty when it was last read.
  bool almostEmpty_ = false;
  bool batteryFollowed_ = false;
};

// One Power connection with the session identity the Loader attached when it opened the channel.
// The shared implementation still owns the single stop sequence and the firmware watchers.
class CallerImplementation : public rpc::Power::Service {
public:
  CallerImplementation(PowerImplementation &service, uint64_t session, std::string application,
                       base::Process payer)
      : service_(service), session_(session), application_(std::move(application)),
        payer_(std::move(payer)) {}

  base::rpc::Handled shutdown(ShutdownContext context) override {
    return service_.request(std::move(context), desktop::SystemPowerAction::kOff, session_);
  }

  base::rpc::Handled restart(RestartContext context) override {
    return service_.request(std::move(context), desktop::SystemPowerAction::kReset, session_);
  }

  base::rpc::Handled watch(WatchContext context) override {
    return service_.watch(std::move(context));
  }

  base::rpc::Handled status(StatusContext context) override {
    return service_.status(std::move(context));
  }

  base::rpc::Handled suspend(SuspendContext context) override {
    return service_.suspend(std::move(context));
  }

  base::rpc::Handled hold(HoldContext context) override {
    return service_.holdInto(std::move(context), session_, application_, payer_);
  }

  base::rpc::Handled holders(HoldersContext context) override {
    return service_.holdersInto(std::move(context));
  }

private:
  PowerImplementation &service_;
  uint64_t session_;
  std::string application_;
  base::Process payer_;
};

// A `power.hold` connection, which holds the machine or the screen awake, and can stop nothing.
class HolderImplementation : public rpc::PowerHold::Service {
public:
  HolderImplementation(PowerImplementation &service, uint64_t session, std::string application,
                       base::Process payer)
      : service_(service), session_(session), application_(std::move(application)),
        payer_(std::move(payer)) {}

  base::rpc::Handled hold(HoldContext context) override {
    return service_.holdInto(std::move(context), session_, application_, payer_);
  }

private:
  PowerImplementation &service_;
  uint64_t session_;
  std::string application_;
  base::Process payer_;
};

// A `power.status` connection, which reads the status and watches, and can stop nothing.
class StatusImplementation : public rpc::PowerStatus::Service {
public:
  explicit StatusImplementation(PowerImplementation &service) : service_(service) {}

  base::rpc::Handled watch(WatchContext context) override {
    return service_.watchInto(std::move(context));
  }

  base::rpc::Handled status(StatusContext context) override {
    return service_.statusInto(std::move(context));
  }

  base::rpc::Handled holders(HoldersContext context) override {
    return service_.holdersInto(std::move(context));
  }

private:
  PowerImplementation &service_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, PowerImplementation &service)
      : executor_(executor), service_(service) {}

  base::rpc::Handled connect(ConnectContext context) override {
    // Connections that have closed, with no call of theirs still being answered.
    auto ended = [](const auto &connection) {
      return connection->server.finished() && connection->server.idle();
    };
    std::erase_if(callers_, ended);
    std::erase_if(readers_, ended);
    std::erase_if(holders_, ended);

    if (context.params().getService() == "bar.battery") {
      service_.connectBattery(context.paramHandles.client.take());
      context.reply();
      service_.following();
      co_return;
    }
    if (context.params().getService() == "power.status") {
      readers_.push_back(
          std::make_unique<Reader>(executor_, context.paramHandles.client.take(), service_));
      context.reply();
      service_.following();
      co_return;
    }
    if (context.params().getService() == "power.hold") {
      holders_.push_back(std::make_unique<HoldCaller>(
          executor_, context.paramHandles.client.take(), service_, context.params().getSession(),
          context.params().getApplication().cStr(), context.paramHandles.payer.take()));
      context.reply();
      service_.following();
      co_return;
    }
    callers_.push_back(std::make_unique<Caller>(
        executor_, context.paramHandles.client.take(), service_, context.params().getSession(),
        context.params().getApplication().cStr(), context.paramHandles.payer.take()));

    context.reply();

    // After the reply, as watch() explains; the task it starts runs once this returns.
    service_.following();
    co_return;
  }

private:
  struct Caller {
    Caller(base::Executor &executor, base::Channel channel, PowerImplementation &power,
           uint64_t session, std::string application, base::Process payer)
        : service(power, session, std::move(application), std::move(payer)),
          server(executor, std::move(channel), service) {
      server.start();
    }

    CallerImplementation service;
    rpc::Power::Server server;
  };

  struct Reader {
    Reader(base::Executor &executor, base::Channel channel, PowerImplementation &power)
        : service(power), server(executor, std::move(channel), service) {
      server.start();
    }

    StatusImplementation service;
    rpc::PowerStatus::Server server;
  };

  struct HoldCaller {
    HoldCaller(base::Executor &executor, base::Channel channel, PowerImplementation &power,
               uint64_t session, std::string application, base::Process payer)
        : service(power, session, std::move(application), std::move(payer)),
          server(executor, std::move(channel), service) {
      server.start();
    }

    HolderImplementation service;
    rpc::PowerHold::Server server;
  };

  base::Executor &executor_;
  PowerImplementation &service_;
  std::vector<std::unique_ptr<Caller>> callers_;
  std::vector<std::unique_ptr<Reader>> readers_;
  std::vector<std::unique_ptr<HoldCaller>> holders_;
};
} // namespace
} // namespace desktop::power

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();

  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  auto registryChannel = desktop::base::connectRegistry();

  try {
    desktop::power::PowerImplementation service(executor, std::move(registryChannel));
    desktop::power::ProviderImplementation provided(executor, service);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();

    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The power service stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
