/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Event delivery threads
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include <base/error.h>
#include <base/log.h>
#include <base/port.h>
#include <base/system/port.h>
#include <deque>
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

// Work an RPC handler submitted, and where to report completion. The work lives in the caller's
// suspended coroutine frame, so nothing here owns it.
struct Call {
  void (*run)(void *);
  void *state;
  PortHandle port;
  uintptr_t key;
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
    Call call = {};

    pthread_mutex_lock(&CallLock);
    while (Calls.empty() && Running) {
      pthread_cond_wait(&CallQueued, &CallLock);
    }

    if (!Running) {
      pthread_mutex_unlock(&CallLock);

      return nullptr;
    }

    call = Calls.front();
    Calls.pop_front();
    pthread_mutex_unlock(&CallLock);

    call.run(call.state);

    // The executor's port. The packet key is the suspended coroutine, which the stray handler in
    // main.cpp resumes, so execution after the await continues on the executor thread, where all
    // this service's RPC happens.
    PortPacket packet = {
        .key = call.key, .type = PortPacket::Type::kUser, .status = 0, .signal = {}};
    if (base::portSend(call.port, &packet) != SystemCallError::kSuccess) {
      base::logError("Could not notify an ACPI caller of completion; it remains waiting.");
    }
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
    line.waitAsync(port.handle(), 0);

    for (;;) {
      auto packet = port.wait();
      if (packet.status != static_cast<int32_t>(SystemCallError::kSuccess)) {
        // The binding was released, which happens when the line is closed. Nothing is left to wait
        // for or acknowledge.
        return nullptr;
      }

      InterruptHandler(InterruptContext);
      line.acknowledge();
    }
  } catch (const std::exception &thrown) {
    base::logError("The ACPI interrupt thread stopped: %s.", thrown.what());
  }

  return nullptr;
}
} // namespace

void submitCall(PortHandle port, uintptr_t key, void (*run)(void *), void *state) {
  pthread_mutex_lock(&CallLock);
  Calls.push_back({.run = run, .state = state, .port = port, .key = key});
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
