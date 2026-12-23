/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GPU service backends
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "client.h"
#include "progress.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/system/systemcall.h>
#include <base/waiters.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <gpu.capnp.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::gpuservice {

// What the service and a backend's contexts share for one device: the executor everything runs
// on, and whether the device can be reached. A driver's own description of the device may extend
// it.
struct Device {
  base::Executor &executor;
  // Woken whenever a ring retires submissions, or a context is lost.
  base::Waiters retired{executor};
  // Set while the device is suspended or being reset: whatever would touch it (a context made or
  // closed, a submission, a buffer freed) waits in `awake` until it is resumed.
  bool held = false;
  base::Waiters awake{executor};
  // Set once the GPU cannot be brought back: no context is made, and every one is lost.
  bool failed = false;

  base::Async<bool> untilAwake() {
    while (held) {
      co_await awake;
    }
    co_return true;
  }
};

// A buffer's memory apart from the contexts it is a resource of, with whatever the backend tells a
// context that attaches it. The memory lasts while this is held, whether or not any context still
// has it, as a dma-buf's does.
class BackendMemory {
public:
  virtual ~BackendMemory() = default;
};

// A buffer of a context's that the service serves as a resource: one createBlob claimed, or one
// attached from another context.
class BackendObject {
public:
  virtual ~BackendObject() = default;

  // How the context's commands name it, which GpuResource.info reports as its commandId. The
  // service chooses it, or the client, and no two of a context's objects share one at once.
  uint32_t resourceId = 0;

  // Its size in bytes.
  virtual uint64_t size() const = 0;
};

// One client's context as a backend serves it: its protocol's commands, its buffers and its
// timelines. The service runs one command, blob creation or attachment at a time, and nothing
// after close.
class BackendContext {
public:
  virtual ~BackendContext() = default;

  // The context's timelines and its progress page.
  virtual const Progress &progress() const = 0;

  // Where the context runs, for the log, such as "in VMID 3".
  virtual std::string describe() const = 0;

  // The response memory, `size` bytes the client maps as the blob with ID 0, where answers to its
  // commands go. Null if there is already one, the size is out of range or there is no memory.
  virtual const base::Pageset *createResponses(uint64_t size) = 0;
  // The response memory's pages, or null if there is none.
  virtual const base::Pageset *responsePages() const = 0;
  // Lets the response memory go, revoking the client's view of it. Commands cannot be answered
  // until createResponses makes it again. Does nothing if there is none.
  virtual void releaseResponses() = 0;

  // Runs the commands in `bytes`, submitted on `timeline`, below the context's timelines. Returns
  // the sequence on `timeline` reached once they have run; one on timeline zero, commands the
  // driver finishes before answering, is reached already. Empty if a command could not be carried
  // out; those before it have taken effect.
  virtual base::Async<std::optional<uint32_t>> execute(std::span<const uint8_t> bytes,
                                                       uint32_t timeline) = 0;

  // Makes the buffer a command made under `blobId` the resource `resourceId`. Null if there is
  // none, or it is smaller than `size`.
  virtual BackendObject *claim(uint64_t blobId, uint64_t size, uint32_t resourceId) = 0;

  // The memory of `object`, a buffer of this context's, for another context to attach now or once
  // this one has released it. Null if it may not be shared.
  virtual std::shared_ptr<BackendMemory> memory(const BackendObject &object) = 0;

  // Makes `memory`, which a context of the same backend gave, the resource `resourceId` of this
  // context, so commands here can name it. It does not count against this context's limits.
  virtual BackendObject *attach(const std::shared_ptr<BackendMemory> &memory,
                                uint32_t resourceId) = 0;

  // The client's view of `object`'s memory, which it maps with `cache`. Null if there is no memory
  // for the view.
  virtual const base::Pageset *view(BackendObject &object, MemoryCache &cache) = 0;

  // Lets the resource go once the GPU is done with it, revoking the client's view, and with it the
  // memory unless something else holds that. Another resource may have its ID at once.
  virtual void release(uint32_t resourceId) = 0;

  // Waits for every submission so far to complete, then lets every resource go. Nothing may be
  // submitted after it starts. Always true.
  virtual base::Async<bool> close() = 0;

  // Marks the context lost.
  virtual void lose() = 0;
};

// What GpuResource.present asks for: the output to show a buffer on, and the surface in it.
struct Presentation {
  uint32_t output = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t format = 0;
  uint32_t stride = 0;
  uint32_t offset = 0;
  uint64_t modifier = 0;
  uint32_t metaOffset = 0;
  uint32_t metaPitch = 0;
};

// What presenting came to: kSuccess and the sequence on the backend's presentTimeline that is
// reached once the buffer is on the screen, or why it was refused.
struct Presented {
  SystemCallError error = SystemCallError::kSuccess;
  uint32_t sequence = 0;
};

// What a driver gives the service for its device: the protocol its contexts speak, the contexts
// themselves and what each may take, and the presenting of their buffers. See README.md.
class Backend {
public:
  // What Gpu.capabilities reports of the protocol: which it is, and its capset and the capset's
  // version, which the service asks for once.
  virtual ::GpuProtocol protocol() const = 0;
  virtual uint32_t capsetVersion() const = 0;
  virtual std::vector<uint8_t> capset() const = 0;

  // The memory a context of the caller's may map (Gpu.capabilities' apertureSize), where the
  // caller is one of the display's clients if `display`.
  virtual uint64_t apertureSize(bool display) const = 0;

  // The most timelines a context has, including timeline zero. One asking for more has this many.
  virtual uint32_t maxTimelines() const = 0;

  // The DRM format modifiers present accepts besides linear, most preferred first; none without a
  // display.
  virtual std::vector<uint64_t> presentModifiers() const = 0;

  // A context for `client`, its system memory charged to the client's payer. Null, with `reason`
  // set, if the device has no room for another.
  virtual std::unique_ptr<BackendContext> createContext(const Client &client,
                                                        const char *&reason) = 0;

  // The timeline presenting completes on. Only a context with this timeline can present.
  virtual uint32_t presentTimeline() const = 0;

  // Shows `object`, a buffer of `context`'s, as `presentation` asks. Once the buffer is on the
  // screen, the sequence returned is completed on presentTimeline, and then `shown` is called.
  virtual base::Async<Presented> present(BackendContext &context, BackendObject &object,
                                         const Presentation &presentation,
                                         std::function<void()> shown) = 0;

protected:
  ~Backend() = default;
};
} // namespace desktop::gpuservice
