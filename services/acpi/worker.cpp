/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Event delivery threads
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include <atomic>
#include <base/error.h>
#include <base/log.h>
#include <base/port.h>
#include <base/system/port.h>
#include <base/system/time.h>
#include <cinttypes>
#include <cstdio>
#include <deque>
#include <iterator>
#include <pthread.h>

// The service's only threads, and why it has them.
//
// ACPICA's event model is not coroutine-based. The firmware raises an interrupt; a handler runs and
// returns quickly; the work it decides on is queued and run later, and ACPICA blocks waiting for
// some of it. None of that fits an executor whose thread must not block, so events are handled here
// and the executor serves only RPC.
//
// ACPICA provides its own safety across these threads: the locks and semaphores in acpi_os.cpp are
// real pthread primitives, and the interpreter uses them. Everything else shared is below.
namespace desktop::acpi {
namespace {

struct DeferredCall {
  void (*function)(void *);
  void *context;
};

std::deque<DeferredCall> Queue;
size_t InFlight;
pthread_mutex_t QueueLock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t QueueChanged = PTHREAD_COND_INITIALIZER;
pthread_cond_t QueueIdle = PTHREAD_COND_INITIALIZER;
bool Running;

// Work an RPC handler submitted, and how to report completion. The work lives in the caller's
// suspended coroutine frame, so nothing here owns it.
struct Call {
  void (*run)(void *);
  void *state;
  base::Delivery<bool>::Sender done;
};

std::deque<Call> Calls;
pthread_mutex_t CallLock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t CallQueued = PTHREAD_COND_INITIALIZER;

uint32_t (*InterruptHandler)(void *);
void *InterruptContext;
uint32_t InterruptNumber;

// Two. ACPICA's work is one global event handler plus any installed notify handlers, and the second
// thread keeps one blocked in an Embedded Controller transaction from stopping the other.
constexpr size_t kWorkerCount = 2;

// Interrupt storms. An event whose source nothing clears fires again as soon as it is handled, and
// the interrupt thread then spends a processor on it while logging nothing above debug. Counted on
// the interrupt thread, the only one that runs ACPICA's interrupt handler and so the global event
// handler that calls countEvent. A second with at least kStormInterrupts interrupts is reported,
// naming the events that took them, at most once every kStormReportInterval.
constexpr uint32_t kStormInterrupts = 1000;
constexpr uint64_t kStormWindow = 1'000'000'000;
constexpr uint64_t kStormReportInterval = 60'000'000'000;

// What one window counted.
struct StormCounts {
  uint32_t interrupts = 0;
  uint32_t unclaimed = 0;
  // Events in the FADT's blocks, and the fixed events by ACPI_EVENT_*.
  uint32_t gpes[256] = {};
  uint32_t fixed[8] = {};
};
StormCounts Storm;
uint64_t StormWindowStart = 0;

// Interrupts handled since the service started, which a suspend to idle compares to know the one
// that woke the machine has been.
std::atomic<uint64_t> Served{0};
uint64_t StormReported = 0;
bool StormEverReported = false;

void reportStorm(uint64_t elapsed) {
  std::string events;
  auto add = [&](const char *kind, uint32_t number, uint32_t count) {
    char entry[64];
    snprintf(entry, sizeof(entry), "%s%s %#x %u times", events.empty() ? "" : ", ", kind, number,
             count);
    events += entry;
  };
  for (uint32_t gpe = 0; gpe < std::size(Storm.gpes); ++gpe) {
    if (Storm.gpes[gpe]) {
      add("general purpose event", gpe, Storm.gpes[gpe]);
    }
  }
  for (uint32_t event = 0; event < std::size(Storm.fixed); ++event) {
    if (Storm.fixed[event]) {
      add("fixed event", event, Storm.fixed[event]);
    }
  }

  base::logWarning("ACPI interrupt storm: %u interrupts in %" PRIu64 " ms, %u claimed by no "
                   "event; %s.",
                   Storm.interrupts, elapsed / 1'000'000, Storm.unclaimed,
                   events.empty() ? "no event was dispatched" : events.c_str());
}

// Called after each interrupt, with whether ACPICA's handler found an event to dispatch.
void countInterrupt(bool claimed) {
  ++Storm.interrupts;
  if (!claimed) {
    ++Storm.unclaimed;
  }

  uint64_t now = 0;
  if (base::clockGet(Clock::kMonotonic, &now) != SystemCallError::kSuccess) {
    return;
  }

  auto elapsed = now - StormWindowStart;
  if (elapsed < kStormWindow) {
    return;
  }

  if ((Storm.interrupts >= kStormInterrupts) &&
      (!StormEverReported || (now - StormReported >= kStormReportInterval))) {
    reportStorm(elapsed);
    StormReported = now;
    StormEverReported = true;
  }

  Storm = {};
  StormWindowStart = now;
}

// Takes one call from the queue, or waits. False once the service is shutting down.
bool takeWork(DeferredCall &call) {
  pthread_mutex_lock(&QueueLock);
  while (Queue.empty() && Running) {
    pthread_cond_wait(&QueueChanged, &QueueLock);
  }

  if (!Running) {
    pthread_mutex_unlock(&QueueLock);

    return false;
  }

  call = Queue.front();
  Queue.pop_front();
  ++InFlight;
  pthread_mutex_unlock(&QueueLock);

  return true;
}

void finishWork() {
  pthread_mutex_lock(&QueueLock);
  --InFlight;
  if (Queue.empty() && !InFlight) {
    pthread_cond_broadcast(&QueueIdle);
  }
  pthread_mutex_unlock(&QueueLock);
}

// One thread, not a pool. Concurrent interpreter calls would be serialized by ACPICA's locks
// anyway, and running calls in request order is worth more than overlap: a caller evaluating
// objects in sequence sees them happen in sequence.
void *runCalls(void *) {
  for (;;) {
    pthread_mutex_lock(&CallLock);
    while (Calls.empty() && Running) {
      pthread_cond_wait(&CallQueued, &CallLock);
    }

    if (!Running) {
      pthread_mutex_unlock(&CallLock);

      return nullptr;
    }

    auto call = std::move(Calls.front());
    Calls.pop_front();
    pthread_mutex_unlock(&CallLock);

    // The caller resumes on the executor thread, where all this service's RPC happens.
    call.run(call.state);
    call.done(true);
  }
}

void *runWork(void *) {
  for (;;) {
    DeferredCall call = {};
    if (!takeWork(call)) {
      return nullptr;
    }

    call.function(call.context);
    finishWork();
  }
}

// The interrupt line the firmware raises its events on.
//
// The kernel masks the line when it fires and the acknowledgement unmasks it, so nothing arrives
// twice while the handler runs and nothing arriving meanwhile is lost. The handler is the same one
// a kernel would call in interrupt context; here it runs on a thread, as in Linux, which ACPICA
// tolerates.
void *serviceInterrupts(void *context) {
  auto &line = *static_cast<base::Interrupt *>(context);

  try {
    auto port = base::PortRef::create();

    // Edge-triggered: a level binding would be offered again as each packet was taken, before the
    // line is acknowledged, and every interrupt would be handled and counted twice, the second time
    // as one no event claimed.
    line.waitAsync(port.handle(), 0, kSignalReady, kWaitEdge);

    // An interrupt taken before the binding was made is not reported, and leaves the line masked.
    // Handled here, and not counted, since there may have been none.
    InterruptHandler(InterruptContext);
    line.acknowledge();

    for (;;) {
      auto packet = port.wait();
      if (packet.status != static_cast<int32_t>(SystemCallError::kSuccess)) {
        // The binding was released, which happens when the line is closed. Nothing is left to wait
        // for or acknowledge.
        return nullptr;
      }

      // ACPI_INTERRUPT_HANDLED, which is 1, when the handler found an event.
      auto claimed = InterruptHandler(InterruptContext) != 0;
      line.acknowledge();
      countInterrupt(claimed);
      Served.fetch_add(1, std::memory_order_release);
    }
  } catch (const std::exception &thrown) {
    base::logError("The ACPI interrupt thread stopped: %s.", thrown.what());
  }

  return nullptr;
}
} // namespace

uint64_t servedInterrupts() { return Served.load(std::memory_order_acquire); }

void countEvent(bool general, uint32_t number) {
  if (general && (number < std::size(Storm.gpes))) {
    ++Storm.gpes[number];
  } else if (!general && (number < std::size(Storm.fixed))) {
    ++Storm.fixed[number];
  }
}

void submitCall(base::Delivery<bool>::Sender done, void (*run)(void *), void *state) {
  pthread_mutex_lock(&CallLock);
  Calls.push_back({.run = run, .state = state, .done = std::move(done)});
  pthread_cond_signal(&CallQueued);
  pthread_mutex_unlock(&CallLock);
}

void queueDeferred(void (*function)(void *), void *context) {
  pthread_mutex_lock(&QueueLock);
  Queue.push_back({.function = function, .context = context});
  pthread_cond_signal(&QueueChanged);
  pthread_mutex_unlock(&QueueLock);
}

void runDeferredWork() {
  for (;;) {
    DeferredCall call;

    pthread_mutex_lock(&QueueLock);
    if (Queue.empty()) {
      pthread_mutex_unlock(&QueueLock);

      return;
    }

    call = Queue.front();
    Queue.pop_front();
    pthread_mutex_unlock(&QueueLock);

    call.function(call.context);
  }
}

void waitForDeferredWork() {
  // Before the workers exist nothing else runs the queue, so waiting for it means running it. This
  // is the bring-up case, where the service is single-threaded and everything happens within one
  // bind.
  if (!Running) {
    runDeferredWork();

    return;
  }

  pthread_mutex_lock(&QueueLock);
  while (!Queue.empty() || InFlight) {
    pthread_cond_wait(&QueueIdle, &QueueLock);
  }
  pthread_mutex_unlock(&QueueLock);
}

void recordInterruptHandler(uint32_t number, uint32_t (*handler)(void *), void *context) {
  InterruptNumber = number;
  InterruptHandler = handler;
  InterruptContext = context;
}

bool forgetInterruptHandler(uint32_t (*handler)(void *)) {
  if (InterruptHandler != handler) {
    return false;
  }

  InterruptNumber = 0;
  InterruptHandler = nullptr;
  InterruptContext = nullptr;

  return true;
}

void startEventDelivery(base::Interrupt &line) {
  if (Running) {
    return;
  }

  Running = true;

  pthread_t commands;
  if (pthread_create(&commands, nullptr, runCalls, nullptr) != 0) {
    base::logError("The ACPI command thread could not be started.");
  } else {
    pthread_detach(commands);
  }

  for (size_t i = 0; i < kWorkerCount; ++i) {
    pthread_t worker;
    if (pthread_create(&worker, nullptr, runWork, nullptr) != 0) {
      base::logError("An ACPI worker thread could not be started.");
      continue;
    }

    pthread_detach(worker);
  }

  if (!InterruptHandler) {
    base::logInfo("ACPI installed no interrupt handler; no events will be delivered.");

    return;
  }

  if (!line.valid()) {
    base::logError("ACPI requested interrupt %u, which this service was not given.",
                   InterruptNumber);

    return;
  }

  pthread_t sci;
  if (pthread_create(&sci, nullptr, serviceInterrupts, &line) != 0) {
    base::logError("The ACPI interrupt thread could not be started.");

    return;
  }

  pthread_detach(sci);
  base::logInfo("ACPI events arrive on interrupt %u.", InterruptNumber);
}
} // namespace desktop::acpi
