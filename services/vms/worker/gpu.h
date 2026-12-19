/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The computer's GPU for Linux's programs
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "virtio.h"
#include <base/channel.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <condition_variable>
#include <deque>
#include <gpu/progress.h>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace desktop::base::rpc {
class Client;
}

namespace desktop::vms::worker {

class Aperture;

// The computer's GPU, as its driver serves the worker: a Gpu connection (drivers/gpu.capnp) whose
// contexts are Linux's programs'.
class HostGpu {
public:
  // The GPU, if a driver serves one whose protocol Mesa speaks in a guest as it does here
  // (drivers/gpu.md). Null otherwise.
  static std::shared_ptr<HostGpu> open();

  // What Linux's programs are told of it, which is the driver's own capset.
  const std::vector<uint8_t> &capset() const { return capset_; }
  uint32_t capsetVersion() const { return capsetVersion_; }

  // The layouts of a buffer, as DRM format modifiers, that its display shows besides a linear one.
  const std::vector<uint64_t> &layouts() const { return layouts_; }

  // A number two GPUs share only if a guest that found one can go on with the other.
  uint64_t identity() const;

  // Makes a context for the program `name`, opening the driver again if it has restarted. From any
  // thread.
  bool createContext(const std::string &name, base::Channel &context, base::Pageset &progress);

private:
  bool connect();

  std::mutex lock_;
  std::shared_ptr<base::rpc::Client> transport_;
  uint32_t protocol_ = 0;
  uint32_t capsetVersion_ = 0;
  uint32_t timelines_ = 0;
  std::vector<uint8_t> capset_;
  std::vector<uint64_t> layouts_;
};

namespace virtio {

inline constexpr uint32_t kGpu = 16;

// A virtio GPU with no outputs, that gives Linux's programs contexts of the computer's GPU: each
// context Linux makes is one the GPU's driver makes for the worker, and what a program submits goes
// to that driver as it is, as a host program's does (virtio native context). The driver checks it
// as it checks any program's; the device reads only the headers of commands it must answer itself.
// Requests are taken under the machine's lock, and each context's are carried out outside it, in
// order, on a thread of its own, so a program waiting for room on the GPU keeps no other from it.
// See services/vms.md#the-gpu.
class Gpu : public Device {
public:
  Gpu(Memory &memory, std::function<void()> raise, std::mutex &lock, std::shared_ptr<HostGpu> host,
      Aperture &aperture);
  ~Gpu() override;

  // Whether Linux has contexts or buffers, which a saved guest loses; under the machine's lock.
  bool inUse() const { return !serving_.empty(); }

  // Whether programs gave the GPU work since this was last asked, or it has some of theirs left;
  // under the machine's lock.
  bool worked();

  // Calls `found` with another channel to the buffer Linux knows as `number`
  // (rpc::GpuResource), or an invalid one where there is none, at once or on the thread of the
  // context that made it, after whatever Linux asked of that context before. Under the machine's
  // lock, as `found` is called.
  void share(uint32_t number, std::function<void(base::Channel)> found);

  // A saved guest's contexts are lost: its programs find that the GPU was reset.
  bool save(Saved &saved) override;
  bool load(Loaded &loaded) override;
  bool settle(std::unique_lock<std::mutex> &held) override;

protected:
  void notified(unsigned queue) override;
  void reset() override;
  uint32_t configuration(uint64_t offset, unsigned size) override;
  bool sharedMemory(uint32_t id, uint64_t &address, uint64_t &length) const override;

private:
  // What every request and answer starts with.
  struct Header {
    uint32_t type;
    uint32_t flags;
    uint64_t fence;
    uint32_t context;
    uint8_t ring;
    uint8_t unused[3];
  };

  struct Context;

  // A buffer Linux knows by its number. Its context's thread makes it, maps it and lets it go.
  struct Resource {
    uint32_t id = 0;
    std::shared_ptr<Context> owner;
    uint64_t size = 0;
    // The context's response memory, which is its blob zero.
    bool responses = false;
    // Whether the request that makes it has been carried out, and the driver's channel to it, null
    // where the driver refused.
    bool made = false;
    std::shared_ptr<base::rpc::Client> transport;
    // Where it is in the aperture, kNowhere if it is not.
    uint64_t offset = kNowhere;
  };
  static constexpr uint64_t kNowhere = ~uint64_t{0};

  struct Request {
    Chain chain;
    Header header = {};
    std::shared_ptr<Resource> resource;
    // Which start of the device it came in.
    uint64_t turn = 0;
    // Its place among the fences of no ring, zero if it has none.
    uint64_t place = 0;
    // For share, which Linux did not ask for and nothing answers.
    std::function<void(base::Channel)> found;
  };

  // A request answered once the driver has done the work up to `sequence` on `timeline`.
  struct Fence {
    Request request;
    uint32_t answer = 0;
    uint32_t timeline = 0;
    uint32_t sequence = 0;
  };

  struct Context {
    uint32_t id = 0;
    std::string name;

    // What its thread is to carry out, and whether the thread has nothing to do.
    std::deque<Request> requests;
    std::condition_variable wake;
    bool waiting = false;

    // Whether Linux has destroyed it, and how many of the buffers it made Linux still has, which
    // keep it here until they go.
    bool ended = false;
    uint32_t resources = 0;

    // The driver's end. `lost` once the driver will do no more for it.
    std::shared_ptr<base::rpc::Client> transport;
    bool lost = false;
    base::Pageset progressPages;
    base::Vmar progressMapping;
    const desktop_gpu_progress *progress = nullptr;

    // The other contexts' buffers it has been given, by number, and how often each was.
    struct Attachment {
      base::Channel channel;
      unsigned count = 0;
    };
    std::map<uint32_t, Attachment> attached;

    // The response memory, where programs wait for their commands' answers: its pages, where the
    // answers start in it, and how long it is.
    base::Pageset responses;
    uint32_t answersAt = 0;
    uint64_t responsesSize = 0;
    std::shared_ptr<Resource> responsesResource;

    // The requests waiting for the GPU, whether a thread watches for them, what wakes it, and the
    // last submission on each timeline.
    std::deque<Fence> fences;
    bool watched = false;
    std::condition_variable fenced;
    uint32_t last[DESKTOP_GPU_MAX_TIMELINES] = {};
  };

  // A fence of no ring, which Linux takes as following every other such one before it.
  struct Place {
    uint64_t number = 0;
    bool done = false;
    uint16_t head = 0;
    uint32_t written = 0;
  };

  // Everything below runs under the machine's lock, which what takes `held` lets go of as it calls
  // the driver.
  using Held = std::unique_lock<std::mutex>;

  // Takes a request: answers it, or leaves it for its context's thread.
  void take(Chain chain);
  void createContext(Request request);
  void createBlob(Request request);
  void give(const std::shared_ptr<Context> &context, Request request);
  std::shared_ptr<Context> context(uint32_t id) const;
  std::shared_ptr<Resource> resource(uint32_t id) const;

  // Answers a request with the header and `size` bytes after it, or with the header alone.
  void answer(Request &request, uint32_t type, const void *body = nullptr, size_t size = 0);
  void finish(uint16_t head, uint32_t written);

  // Starts the thread of a context, which runs serve.
  void start(const std::shared_ptr<Context> &context);
  void serve(const std::shared_ptr<Context> &context);

  // Whether nothing more comes for a context.
  static bool over(const Context &context);

  // Each carries out one request, outside the lock where `held` is given, and answers it, but
  // unmap, which its callers answer.
  void open(Held &held, Context &context, Request &request);
  void attach(Held &held, Context &context, Request &request);
  void detach(Held &held, Context &context, Request &request);
  void submit(Held &held, const std::shared_ptr<Context> &context, Request &request);
  void make(Held &held, Context &context, Request &request);
  void map(Held &held, Context &context, Request &request);
  void unmap(Held &held, Resource &resource, const Request &request);
  void release(Held &held, Context &context, Request &request);
  void share(Held &held, Request &request);

  // Takes a context as lost, as once its driver has gone.
  void lose(Context &context);

  // Answers the commands a request submits in the driver's place, each with an error: a program
  // waits for its command's number in the response memory, whatever became of the command.
  void refuse(Context &context, const Request &request);

  // Writes `value` at `offset` in a context's response memory, which is replaced by memory of the
  // worker's own if the driver has taken it away.
  void store(Context &context, uint64_t offset, uint32_t value);
  bool replaceResponses(Context &context, const std::string &contents);

  // Answers the requests whose work is done, and the thread that waits for more of it.
  void complete(Context &context);
  void watch(const std::shared_ptr<Context> &context);

  std::mutex &lock_;
  std::shared_ptr<HostGpu> host_;
  Aperture &aperture_;

  std::map<uint32_t, std::shared_ptr<Context>> contexts_;
  std::map<uint32_t, std::shared_ptr<Resource>> resources_;
  // The contexts with threads: those Linux has, and those it destroyed whose buffers it still has.
  std::vector<std::shared_ptr<Context>> serving_;

  std::deque<Place> places_;
  uint64_t nextPlace_ = 1;

  // How often the driver has started the device again.
  uint64_t turn_ = 0;
  bool submitted_ = false;

  // Notified as a resource is made, and as a context's thread or fences are done.
  std::condition_variable made_;
  std::condition_variable settled_;
};
} // namespace virtio
} // namespace desktop::vms::worker
