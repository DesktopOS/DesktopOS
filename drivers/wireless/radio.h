/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A radio on the ethernet and wireless classes
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../ethernet/device.h"
#include "bsd/wlan.h"

#include <atomic>
#include <base/channel.h>
#include <base/delivery.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <coroutine>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct ifnet;

// A radio net80211 drives, served on the ethernet class for its frames and on Wireless for its
// control half, by any driver built on the OpenBSD layer: the simulator and iwm. See
// drivers/wireless.md, A radio on both classes.
//
// Two kinds of thread meet here. The driver's executor answers every call and owns the ethernet
// side's state. The layer's threads run net80211, holding the kernel lock. They meet in two places:
// frames and status changes the layer reports, queued under a mutex and handed to the executor by a
// port packet, and net80211 calls that can sleep, which run on the layer's control thread and
// resume the waiting coroutine by a port packet. The executor takes the kernel lock only for calls
// that cannot sleep, so it never waits on net80211 for long.
namespace desktop::wireless {

// Where a driver sends what the layer prints (bsd_host_set_log): the system log, at the level the
// layer gives.
void logFromLayer(int level, const char *text);

// The handler for packets an executor's port receives outside any binding, which are the wakeups of
// Wakeables. Pass it to Executor::run.
void dispatch(const PortPacket &packet);

// Something a layer thread hands work to. The thread queues the work under the object's own lock
// and calls wake(), which sends one packet however often it is called before the executor gets to
// it; the executor then calls service(), which drains what was queued.
class Wakeable {
public:
  explicit Wakeable(base::Executor &executor) : port_(executor.port()) {}
  virtual ~Wakeable() = default;
  Wakeable(const Wakeable &) = delete;
  Wakeable &operator=(const Wakeable &) = delete;

  // From any thread.
  void wake();

protected:
  // On the executor. Implementations call serviced() before draining, so work queued meanwhile
  // sends another packet.
  virtual void service() = 0;
  void serviced() { pending_ = false; }

private:
  friend void dispatch(const PortPacket &packet);

  PortHandle port_;
  std::atomic<bool> pending_ = false;
};

// Ethernet frames received on a layer thread, waiting for the executor. Bounded: a frame arriving
// to a full inbox is dropped, as a full receive ring drops one.
class FrameInbox {
public:
  // On a layer thread: copies and frees the frame. False if it was dropped.
  bool push(mbuf *m);

  // On the executor.
  std::vector<std::vector<uint8_t>> take();

private:
  std::mutex lock_;
  std::vector<std::vector<uint8_t>> frames_;
};

// Runs `work` on the layer's control thread, holding the kernel lock, where it may sleep, and
// resumes the awaiting coroutine on the executor afterwards. With kOwnThread it runs on a thread of
// its own instead, so it does not wait behind a scan or join the control thread is in.
class LayerCall {
public:
  enum Where { kControlThread, kOwnThread };

  LayerCall(base::Executor &executor, std::function<void()> work, Where where = kControlThread)
      : done_(executor), work_(std::move(work)), where_(where) {}
  bool await_ready() const noexcept { return false; }
  bool await_suspend(std::coroutine_handle<> waiter);
  void await_resume() { (void)done_.await_resume(); }

private:
  static void run(void *self);

  base::Delivery<bool> done_;
  std::function<void()> work_;
  Where where_;

  // The control thread's way back, taken by run.
  std::optional<base::Delivery<bool>::Sender> sender_;
};

class Radio : public ethernet::Device, public Wakeable {
public:
  Radio(base::Executor &executor, std::string name, ifnet *interface);
  ~Radio() override;

  // Takes over the layer's hooks and reads the radio's address and status. Holding no lock.
  bool attach();

  ifnet *interface() const { return interface_; }

  // Whether the machine is suspending, suspended or resuming.
  bool asleep() const { return asleep_; }

  // Received frames dropped before they reached the frame path: the layer delivered them faster
  // than the executor took them, or too many already waited for a receive buffer.
  uint64_t dropped() const { return overruns() + inboxDrops_.load(std::memory_order_relaxed); }

  LayerCall layer(std::function<void()> work) { return LayerCall(executor_, std::move(work)); }

  // Runs `work`, a net80211 call that may bring the radio up, on the control thread once the radio
  // is awake. Asked for between suspend and resume, or reaching the control thread after suspend
  // began, it waits for resume and runs then, so nothing starts the hardware as it loses power.
  base::Async<bool> whileAwake(std::function<void()> work);

  // The status as last read, its generation, and the coroutines waiting for it to change.
  const bsd_wlan_status &status() const { return status_; }
  uint64_t statusGeneration() const { return statusGeneration_; }
  base::Waiters &statusChanged() { return statusChanged_; }

  // Called on resume, before the radio is used again, to restore what removing power took from the
  // bus side of the driver's device, such as its message interrupt. Unset when there is nothing,
  // as for the simulator. False fails the resume.
  std::function<bool()> restoreBus;

  // One scan at a time: a caller arriving while one runs waits for it, and shares its result when
  // it probes for the same name on the same channels. `scanError` is the last scan's OpenBSD errno
  // value.
  bool scanning = false;
  std::vector<uint8_t> scanningFor;
  std::vector<uint16_t> scanningOn;
  uint64_t scanGeneration = 0;
  std::vector<bsd_wlan_network> scanned;
  int scanError = 0;
  base::Waiters scanDone;

protected:
  void post(uint32_t index, uint64_t physical) override;
  void posted() override;
  void send(uint32_t index, uint64_t physical, uint32_t offset, uint32_t length) override;
  void sent() override;
  bool reclaim() override;
  void halt() override;
  base::Channel openWireless() override;
  base::Async<bool> prepareToStop() override;
  base::Async<bool> suspendDevice() override;
  base::Async<bool> resumeDevice() override;

private:
  class Control;

  // From the layer's threads, holding the kernel lock.
  static void deliver(void *self, mbuf *m);
  static void changed(void *self);
  static void room(void *self);

  // On the executor, after a wakeup.
  void service() override;
  void refreshStatus();
  // Has a driver that must ask its firmware for the signal and rate do so, for the next
  // refreshStatus to read.
  base::Async<bool> measure();

  // Copies waiting frames into receive buffers for as long as there are both.
  void fillBuffers();

  // Hands the layer the frames waiting to be sent, for as long as its send queue has room.
  void sendWaiting();

  ifnet *interface_;

  // Frames received by the layer and not yet taken by the executor, whether the status may have
  // changed, and the frames a full inbox dropped that the class has not yet been told of. Written
  // by the layer's threads and drained by the executor.
  FrameInbox inbox_;
  std::atomic<bool> statusMayHaveChanged_ = false;
  std::atomic<uint64_t> inboxDrops_ = 0;

  // Frames waiting for a receive buffer, oldest first. An access point sends many frames as one
  // transmission, which the layer hands over together, so a burst can exceed the buffers free.
  std::deque<std::vector<uint8_t>> waiting_;

  // Receive buffers the frame path has offered.
  std::vector<uint32_t> receiveFree_;

  // Frames to send, oldest first. Each keeps its transmit buffer until the layer's queue has room
  // for it, so a client that sends faster than the radio runs out of buffers and waits, as with any
  // other device.
  struct Outgoing {
    uint32_t index;
    uint32_t offset;
    uint32_t length;
  };
  std::deque<Outgoing> outgoing_;

  // Set from suspend until resume, and read on the control thread by whileAwake's work.
  std::atomic<bool> asleep_ = false;
  base::Waiters awake_;

  bsd_wlan_status status_ = {};
  bool linkReported_ = false;
  uint64_t statusGeneration_ = 1;
  base::Waiters statusChanged_;
  std::vector<std::unique_ptr<Control>> controls_;
};
} // namespace desktop::wireless
