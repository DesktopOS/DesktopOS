/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// The only threads in this service, and the reason it has any.
//
// ACPICA's event model is not a coroutine one. The firmware raises a line; a handler runs and
// returns quickly; whatever that handler decided to do is queued and run later, and ACPICA blocks
// waiting for some of it. None of that fits an executor whose one thread must not block, so events
// are delivered here and the executor is left to the RPC it was already serving.
//
// Everything ACPICA needs to be safe across these is its own: the locks and semaphores in
// acpi_os.cpp are real pthread ones, and the interpreter takes them. What is not ACPICA's is below.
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

// What an RPC handler asked to have run, and where to say it is finished. The work itself is on the
// caller's stack frame -- a suspended coroutine -- so nothing here owns it.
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

// Two. ACPICA's own work is one general event handler and whatever notify handlers are installed,
// and the second thread is there so that one blocking in an Embedded Controller transaction does
// not stop the other from running at all.
constexpr size_t kWorkerCount = 2;

// Takes one call off the queue, or waits. False once the service is shutting down.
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

// One thread, not a pool. Two calls into the interpreter at once would be serialised by ACPICA's
// own locks anyway, and running them in the order they were asked for is worth more than the
// overlap: a caller evaluating one object after another sees them happen that way.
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

    // The executor's own port. The packet's key is the suspended coroutine, which the stray handler
    // in main.cpp resumes -- so what continues after the await continues on the executor thread,
    // where everything else this service says over RPC happens.
    PortPacket packet = {
        .key = call.key, .type = PortPacket::Type::kUser, .status = 0, .signal = {}};
    if (base::portSend(call.port, &packet) != SystemCallError::kSuccess) {
      base::logError("An ACPI caller cannot be told its call finished, and is left waiting.");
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

// The line the firmware raises its own events on.
//
// The kernel masks it the moment it arrives and the acknowledgement is what lifts that, so nothing
// arrives twice while the handler is running and nothing is lost that arrives while it is. The
// handler is ACPICA's and is the same one a kernel would call from interrupt context; it runs on a
// thread here, which is what Linux does too and what ACPICA is written to tolerate.
void *serviceInterrupts(void *context) {
  auto &line = *static_cast<base::Interrupt *>(context);

  try {
    auto port = base::PortRef::create();
    line.waitAsync(port.handle(), 0);

    for (;;) {
      auto packet = port.wait();
      if (packet.status != static_cast<int32_t>(SystemCallError::kSuccess)) {
        // The binding was given up, which happens when the line is closed. There is nothing left to
        // wait for and nothing to acknowledge.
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
  // Before the workers exist there is nobody else to run what is queued, so waiting for it to
  // finish means running it. This is the whole of the bring-up case, where the service is still
  // single threaded and everything happens inside one bind.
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
    base::logInfo("ACPI installed no interrupt handler, so no events will be delivered.");

    return;
  }

  if (!line.valid()) {
    base::logError("ACPI asked for interrupt %u, which this service was not given.",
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
