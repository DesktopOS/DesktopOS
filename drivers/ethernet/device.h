/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Ethernet device class
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <chrono>
#include <coroutine>
#include <cstdint>
#include <deque>
#include <device.rpc.h>
#include <ethernet.capnp.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// What every ethernet driver serves the same way: the Ethernet interface, its connections, single
// ownership of the frame path, the shared pool and the holder of every buffer in it. A driver
// derives from Device, supplies the hooks that move buffers to and from its hardware, and reports
// completions and link changes. See drivers/ethernet.md for the contract this implements.
namespace desktop::ethernet {

// The shortest frame worth delivering or sending: its Ethernet header.
constexpr uint32_t kHeaderSize = 14;

// How long frames may wait on the device, or on the client to take them, before the class says
// so: Linux's transmit timeout for drivers of this kind. See drivers/ethernet.md#stalls.
constexpr auto kStallAfter = std::chrono::seconds(5);

// How a driver's pool is laid out. Buffers [0, receiveBuffers) receive and the next
// transmitBuffers transmit. Buffer i begins at i * bufferSize, and bufferSize divides the page
// size, so no buffer crosses a page and each is physically contiguous in scattered pages.
struct Layout {
  uint32_t receiveBuffers = 0;
  uint32_t transmitBuffers = 0;
  uint32_t bufferSize = 0;

  // Where a received frame starts in its buffer.
  uint32_t receiveOffset = 0;

  // What a transmitted frame must leave before it in its buffer, as Ethernet.info reports.
  uint32_t headroom = 0;
};

class Service;

class Device {
public:
  Device(base::Executor &executor, std::string name, Layout layout);
  virtual ~Device();
  Device(const Device &) = delete;
  Device &operator=(const Device &) = delete;

  // Starts answering the Device Manager and returns the channel end bind replies with.
  base::Channel serve();

  // Takes connections to the `sensors` class, for a driver whose device presents it
  // (drivers/sensors.md). Set before serve.
  std::function<void(base::Channel client)> serveSensors;

  // Completions, reported from the driver's interrupt handling. Each returns false when the
  // device names a buffer it was not given, after which nothing it reports can be trusted and the
  // driver should shut it down. `length` is the frame's, from `receiveOffset`.
  bool completeReceive(uint32_t buffer, uint32_t length);
  bool completeTransmit(uint32_t buffer);

  // Offers a receive buffer the device returned without a frame worth delivering back to it.
  bool repost(uint32_t buffer);

  // Frames were lost because no receive buffer was free for them: how many, or 1 for a device that
  // only says it happened. Reported to the client with the next frames it receives.
  void overran(uint64_t count) { overruns_ += count; }
  uint64_t overruns() const { return overruns_; }

  // The link as the device reports it at bind, before anyone can be waiting for it. Leaves the
  // generation at 1.
  void startLink(::Ethernet::Link link, uint64_t bitsPerSecond);

  // A change of link, which wakes linkState waiters. A transition to up changes the identity.
  void setLink(::Ethernet::Link link, uint64_t bitsPerSecond);

  // The link stayed up but may now lead to another network, as when a radio roams: changes the
  // identity, which wakes linkState waiters. Nothing while the link is not up.
  void renewLink();

  // Stops the device for good: it was detached or misbehaved. Every call fails afterwards.
  void shutdown();

  // Takes the frame path back from its owner, as `close` does.
  void closeFramePath();

  bool dead() const { return dead_; }
  base::Executor &executor() const { return executor_; }
  bool framePathOpen() const { return owner_ != nullptr; }
  ::Ethernet::Link link() const { return link_; }
  uint64_t bitsPerSecond() const { return bitsPerSecond_; }
  const std::string &name() const { return name_; }
  const Layout &layout() const { return layout_; }

  // The frame bytes of a buffer, while the frame path is open.
  uint8_t *buffer(uint32_t index) { return frames_ + size_t{index} * layout_.bufferSize; }

  // The device handle bind brought, set by a driver whose device reads and writes the buffers
  // itself: the pool is then allocated through it, and post and send are given device addresses. A
  // driver that copies frames to and from its device leaves it unset, and the pool is then ordinary
  // memory with no addresses.
  base::Device access;

  uint8_t address[6] = {};
  uint32_t mtu = 1500;
  ::Ethernet::Medium medium = ::Ethernet::Medium::WIRED;

protected:
  // Offers receive buffer `index`, at device address `physical`, to the device. Cannot fail: the
  // device has room for every receive buffer at once.
  virtual void post(uint32_t index, uint64_t physical) = 0;

  // Called after a batch of posts.
  virtual void posted() {}

  // Called once the pool exists and every receive buffer has been posted. False refuses `open`.
  virtual bool opened() { return true; }

  // Queues a frame of `length` bytes at `offset` in transmit buffer `index`. Cannot fail: the
  // device has room for every transmit buffer at once.
  virtual void send(uint32_t index, uint64_t physical, uint32_t offset, uint32_t length) = 0;

  // Called after a batch of sends.
  virtual void sent() = 0;

  // Stops the device and takes back every buffer it holds, leaving it ready for `opened` again
  // and reporting link changes. False means the device failed, and it is then halted.
  virtual bool reclaim() = 0;

  // Stops the device for good.
  virtual void halt() = 0;

  // A channel serving Wireless for Ethernet.wireless, or an invalid one, which answers kNotFound:
  // what a wired device has.
  virtual base::Channel openWireless() { return {}; }

  // DeviceProvider.prepareToStop: puts the device in the state it should be in when the power goes,
  // and leaves it able to serve afterwards. False when there is nothing to do, which the Device
  // Manager hears as kNotFound.
  virtual base::Async<bool> prepareToStop() { co_return false; }

  // DeviceProvider.suspend: the device is about to lose power. Stop it using memory and keep what
  // resumeDevice needs. Every buffer it held is taken back afterwards: receive buffers are offered
  // again on resume, and frames being sent are dropped, as a network may drop any frame. False,
  // the default, means the driver cannot bring the device back, which refuses the suspend.
  virtual base::Async<bool> suspendDevice() { co_return false; }

  // DeviceProvider.resume: start the device again as bind left it, running with no buffers, and
  // report its link. The receive buffers and `opened` follow if the frame path is open. False
  // means it could not, and the device is then shut down.
  virtual base::Async<bool> resumeDevice() { co_return false; }

  // For a driver that powers its device down while it has no use for it, as Rtl8168 does while
  // its link is down. Called once the driver has stopped the device: takes back every transmit
  // buffer it held, and until leaveSleep drops each frame sent, as a network may drop any frame.
  // Receive buffers stay the device's. Meanwhile reclaim and opened must not reach the device.
  void enterSleep();

  // The device runs again as bind left it, with no buffers: offers it the receive buffers and
  // calls opened if the frame path is open. False if that failed, and the device is shut down.
  bool leaveSleep();

  bool asleep() const { return asleep_; }

  // The device has held frames for kStallAfter while its link was up without finishing any, and
  // the class has said so. Called at each check while that lasts, about every kStallAfter, with
  // the number of checks so far, starting at 1. A driver can report what its device shows and
  // recover it: by collecting what it finished without saying so, or by stopping it as reclaim
  // does and calling restart. Nothing by default.
  virtual void transmitStalled(uint32_t checks) { (void)checks; }

  // For a driver that reset its device to recover it, having stopped it as reclaim does: takes back
  // the transmit buffers it held, dropping their frames as a network may drop any, offers it again
  // the receive buffers it held, and calls opened. False if that failed, and the device is then
  // shut down. Only while the frame path is open and the device awake.
  bool restart();

  base::Executor &executor_;

private:
  friend class Service;
  class Provider;

  // Who holds a buffer. Each buffer is in exactly one state, and every transition is checked, so
  // a client returning a buffer twice or a device completing one it was never given is caught.
  enum class Holder : uint8_t {
    kDriver,
    kDevice,
    // Received and waiting for a receive call.
    kReady,
    kClient,
  };

  uint32_t buffers() const { return layout_.receiveBuffers + layout_.transmitBuffers; }
  size_t poolSize() const { return size_t{buffers()} * layout_.bufferSize; }
  void offer(uint32_t index);

  // Frees every transmit buffer the device holds, as when it lost them in a reset, a suspend or a
  // sleep.
  void takeBackTransmit();

  // Posts again every receive buffer the device held, for a device that lost them, and calls
  // opened. False if opened refused.
  bool repostReceive();

  std::string name_;
  Layout layout_;

  // Link state and the Ethernet.linkState generation. Zero is reserved for an immediate read.
  ::Ethernet::Link link_ = ::Ethernet::Link::DOWN;
  uint64_t linkGeneration_ = 1;
  uint64_t linkIdentity_ = 0;
  uint64_t bitsPerSecond_ = 0;
  base::Waiters linkChanged_;

  // The frame path, present while a connection has it open. The pool is created per opening, so a
  // later client never sees an earlier one's frames, and revoked at close, after `reclaim` has
  // stopped the device using it, unless the device is gone or failed (see closeFramePath).
  Service *owner_ = nullptr;
  base::Pageset pool_;
  base::Vmar poolMapping_;
  uint8_t *frames_ = nullptr;
  std::vector<uint64_t> physical_;
  std::vector<Holder> holders_;
  std::deque<std::pair<uint32_t, uint32_t>> ready_;
  std::vector<uint32_t> free_;
  base::Waiters received_;
  base::Waiters freed_;

  // Set once the device is gone or failed; everything after fails with kCanceled.
  bool dead_ = false;

  // Set between suspend and resume. A transmit arriving meanwhile waits in `resumed_`, since
  // sending reaches the device.
  bool suspended_ = false;
  base::Waiters resumed_;

  // Set between enterSleep and leaveSleep.
  bool asleep_ = false;

  base::Async<bool> suspend();
  base::Async<bool> resume();

  std::unique_ptr<Provider> server_;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer_;

  // The watch on the frame path (drivers/ethernet.md#stalls). A timer runs only while the device
  // holds transmit buffers or received frames wait for the client: each time it fires, the counts
  // below are compared with what they were when it was armed, and it is armed again while
  // anything is still waiting.
  base::Task watch();
  void armWatch();
  void check();

  struct Snapshot {
    uint64_t sent = 0;
    uint64_t taken = 0;
    uint64_t linkGeneration = 0;
    bool sending = false;
    bool waiting = false;
    std::chrono::steady_clock::time_point at;
  };

  base::Timer watchTimer_;
  bool watching_ = false;
  base::Waiters watchWanted_;
  Snapshot snapshot_;

  // Transmit buffers the device holds, frames it has finished sending, and received frames the
  // client has taken.
  uint32_t inFlight_ = 0;
  uint64_t sentCount_ = 0;
  uint64_t takenCount_ = 0;

  uint64_t overruns_ = 0;

  // Set while a stall the class has reported lasts, with when it was first seen, how many checks
  // have found it, and how many such stalls there have been.
  bool transmitStalled_ = false;
  bool receiveStalled_ = false;
  std::chrono::steady_clock::time_point transmitStalledSince_;
  std::chrono::steady_clock::time_point receiveStalledSince_;
  uint32_t transmitChecks_ = 0;
  uint64_t transmitStalls_ = 0;
};
} // namespace desktop::ethernet
