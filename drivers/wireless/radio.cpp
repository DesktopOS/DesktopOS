/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A radio on the ethernet and wireless classes
 *   Desktop Drivers
 **********************************************************/
#include "radio.h"

#include "bsd/bsd.h"
#include "bsd/host.h"

#include <algorithm>
#include <base/log.h>
#include <base/port.h>
#include <base/rpc/server.h>
#include <cerrno>
#include <cstring>
#include <thread>
#include <wireless.capnp.h>
#include <wireless.rpc.h>

namespace desktop::wireless {
namespace {
// Frames the layer may queue for the executor, and the executor for receive buffers, before more
// are dropped. The drivers' receive rings hold 512, which one interrupt may hand over.
constexpr size_t kWaitingLimit = 1024;

// The most networks a scan reports.
constexpr size_t kScanCapacity = 64;

// Sends a packet from a layer thread. The port holds a bounded number of packets; it is drained
// on every loop of the executor, so a full one is retried.
void sendPacket(PortHandle port, uintptr_t key) {
  PortPacket packet{};
  packet.key = key;
  packet.type = PortPacket::Type::kUser;
  for (int attempt = 0; attempt < 1000; ++attempt) {
    auto status = base::portSend(port, &packet);
    if (status != SystemCallError::kNotReady) {
      if (status != SystemCallError::kSuccess) {
        base::logError("A radio could not wake its executor: %ld.", static_cast<long>(status));
      }
      return;
    }
    bsd_host_delay(1000);
  }
  base::logError("A radio's executor stopped taking packets.");
}

SystemCallError errorOf(int bsdError) {
  switch (bsdError) {
  case 0:
    return SystemCallError::kSuccess;
  case EINVAL:
    return SystemCallError::kInvalid;
  case ENOMEM:
  case ENOBUFS:
    return SystemCallError::kNoMemory;
  case EOPNOTSUPP:
    return SystemCallError::kNoCall;
  case EBUSY:
  // A radio its kill switch holds off.
  case EPERM:
    return SystemCallError::kNotReady;
  default:
    return SystemCallError::kUnexpected;
  }
}

::Wireless::Band bandOf(uint8_t band) {
  return band == 1 ? ::Wireless::Band::BAND5_GHZ : ::Wireless::Band::BAND2_GHZ;
}

void fillChannel(::Wireless::Channel::Builder out, const bsd_wlan_channel &channel) {
  out.setNumber(channel.number);
  out.setFrequency(channel.frequency);
  out.setBand(bandOf(channel.band));
  out.setPassive(channel.passive != 0);
}
} // namespace

// One caller's connection to the radio's control half.
class Radio::Control : public rpc::Wireless::Service {
public:
  explicit Control(Radio &radio) : radio_(radio) {}

  base::rpc::Handled info(InfoContext context) override {
    uint8_t address[6];
    std::vector<bsd_wlan_channel> channels(256);
    bsd_host_lock();
    bsd_wlan_address(radio_.interface_, address);
    channels.resize(bsd_wlan_channels(radio_.interface_, channels.data(), channels.size()));
    bsd_host_unlock();

    auto results = context.results();
    auto written = results.initAddress(sizeof(address));
    std::memcpy(written.begin(), address, sizeof(address));
    auto list = results.initChannels(static_cast<unsigned>(channels.size()));
    for (unsigned i = 0; i < channels.size(); ++i) {
      fillChannel(list[i], channels[i]);
    }
    auto security = results.initSecurity(2);
    security.set(0, ::Wireless::Security::OPEN);
    security.set(1, ::Wireless::Security::WPA2_PERSONAL);
    context.reply();
    co_return;
  }

  base::rpc::Handled scan(ScanContext context) override {
    auto requested = context.params().getSsid();
    if (requested.size() > 32) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    std::vector<uint8_t> ssid(requested.begin(), requested.end());
    std::vector<uint16_t> frequencies;
    for (auto frequency : context.params().getFrequencies()) {
      frequencies.push_back(frequency);
    }

    // A caller arriving while a scan for the same name runs shares its result; one for another
    // name waits for it to end and then runs its own.
    auto shared = false;
    while (radio_.scanning && !shared) {
      shared = radio_.scanningFor == ssid && radio_.scanningOn == frequencies;
      auto generation = radio_.scanGeneration;
      while (radio_.scanGeneration == generation) {
        co_await radio_.scanDone;
      }
    }

    if (!shared) {
      radio_.scanning = true;
      radio_.scanningFor = ssid;
      radio_.scanningOn = frequencies;
      std::vector<bsd_wlan_network> networks(kScanCapacity);
      size_t count = 0;
      int error = 0;
      co_await radio_.whileAwake([&] {
        error = bsd_wlan_scan(radio_.interface_, ssid.data(), ssid.size(), frequencies.data(),
                              frequencies.size(), networks.data(), networks.size(), &count);
      });
      networks.resize(error == 0 ? count : 0);
      radio_.scanned = std::move(networks);
      radio_.scanError = error;
      radio_.scanning = false;
      ++radio_.scanGeneration;
      radio_.scanDone.notify();
    }
    if (radio_.scanError != 0) {
      context.fail(errorOf(radio_.scanError));
      co_return;
    }

    const auto &networks = radio_.scanned;
    auto list = context.results().initNetworks(static_cast<unsigned>(networks.size()));
    for (unsigned i = 0; i < networks.size(); ++i) {
      const auto &network = networks[i];
      auto out = list[i];
      auto ssid = out.initSsid(network.ssid_length);
      std::memcpy(ssid.begin(), network.ssid, network.ssid_length);
      auto bssid = out.initBssid(sizeof(network.bssid));
      std::memcpy(bssid.begin(), network.bssid, sizeof(network.bssid));
      fillChannel(out.initChannel(), network.channel);
      out.setSignal(network.signal);
      out.setSecurity(static_cast<::Wireless::Security>(network.security));
      out.setBitsPerSecond(network.bits_per_second);
    }
    context.reply();
  }

  base::rpc::Handled join(JoinContext context) override {
    auto parameters = context.params();
    auto ssid = parameters.getSsid();
    auto bssid = parameters.getBssid();
    auto security = parameters.getSecurity();
    auto pmk = parameters.getPmk();

    if (ssid.size() == 0 || ssid.size() > 32 || (bssid.size() != 0 && bssid.size() != 6)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (security == ::Wireless::Security::WPA2_PERSONAL && pmk.size() != 32) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    std::vector<uint8_t> name(ssid.begin(), ssid.end());
    std::vector<uint8_t> station(bssid.begin(), bssid.end());
    std::vector<uint8_t> key(pmk.begin(), pmk.end());
    auto kind = static_cast<int>(security);
    int error = 0;
    co_await radio_.whileAwake([&] {
      error = bsd_wlan_join(radio_.interface_, name.data(), name.size(),
                            station.empty() ? nullptr : station.data(), kind,
                            key.empty() ? nullptr : key.data());
    });
    std::fill(key.begin(), key.end(), 0);

    if (error != 0) {
      context.fail(errorOf(error));
      co_return;
    }
    context.reply();
  }

  base::rpc::Handled leave(LeaveContext context) override {
    int error = 0;
    co_await radio_.whileAwake([&] { error = bsd_wlan_leave(radio_.interface_); });
    if (error != 0) {
      context.fail(errorOf(error));
      co_return;
    }
    context.reply();
  }

  base::rpc::Handled status(StatusContext context) override {
    auto since = context.params().getSince();
    if (since == 0) {
      co_await radio_.measure();
      radio_.refreshStatus();
    }
    if (since == radio_.statusGeneration()) {
      if (waiting_) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
      waiting_ = true;
      while (!ended && since == radio_.statusGeneration()) {
        co_await radio_.statusChanged();
      }
      waiting_ = false;
      if (ended) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }
    }

    const auto &status = radio_.status();
    auto results = context.results();
    results.setGeneration(radio_.statusGeneration());
    results.setState(static_cast<::Wireless::State>(status.state));
    auto ssid = results.initSsid(status.ssid_length);
    std::memcpy(ssid.begin(), status.ssid, status.ssid_length);
    if (status.has_bss) {
      auto bssid = results.initBssid(sizeof(status.bssid));
      std::memcpy(bssid.begin(), status.bssid, sizeof(status.bssid));
      fillChannel(results.initChannel(), status.channel);
      results.setSignal(status.signal);
      results.setBitsPerSecond(status.bits_per_second);
      auto rate = results.initRate();
      rate.setStandard(static_cast<::Wireless::Standard>(status.standard));
      rate.setMcs(status.mcs);
      rate.setStreams(status.streams);
      rate.setWidth(status.width);
      rate.setShortGuard(status.short_guard != 0);
      rate.setTransmitAggregation(status.transmit_aggregation);
      rate.setReceiveAggregation(status.receive_aggregation);
    }
    results.setFailure(static_cast<::Wireless::Failure>(status.failure));
    results.setReason(status.reason);
    results.setRadioOff(status.radio_off != 0);

    bsd_wlan_received counts;
    bsd_wlan_sent sentCounts;
    bsd_host_lock();
    bsd_wlan_read_received(radio_.interface(), &counts);
    bsd_wlan_read_sent(radio_.interface(), &sentCounts);
    bsd_host_unlock();
    auto received = results.initReceived();
    received.setFrames(counts.frames);
    received.setDropped(radio_.dropped());
    received.setUndecryptable(counts.undecryptable);
    received.setReplayed(counts.replayed);
    received.setUnprotected(counts.unprotected);
    received.setUnauthorized(counts.unauthorized);
    received.setKeyMessages(counts.key_messages);
    received.setKeyRefused(counts.key_refused);
    received.setErrors(counts.errors);
    received.setDuplicates(counts.duplicates);
    received.setLate(counts.late);
    auto sent = results.initSent();
    sent.setFrames(sentCounts.frames);
    sent.setDropped(sentCounts.dropped);
    sent.setErrors(sentCounts.errors);
    sent.setAggregated(sentCounts.aggregated);
    sent.setAcknowledged(sentCounts.acknowledged);
    sent.setAggregates(sentCounts.aggregates);
    sent.setFinished(sentCounts.finished);
    sent.setMicroseconds(sentCounts.nanoseconds / 1000);
    sent.setLongestMicroseconds(sentCounts.longest_nanoseconds / 1000);
    context.reply();
  }

  static void disconnected(void *state) {
    auto &control = *static_cast<Control *>(state);
    control.ended = true;
    control.radio_.statusChanged().notify();
  }

  bool ended = false;
  std::unique_ptr<rpc::Wireless::Server> server;

private:
  Radio &radio_;
  bool waiting_ = false;
};

Radio::Radio(base::Executor &executor, std::string name, ifnet *interface)
    : Device(
          executor, std::move(name),
          {.receiveBuffers = 256, .transmitBuffers = 64, .bufferSize = 2048, .receiveOffset = 2}),
      Wakeable(executor), scanDone(executor), interface_(interface), awake_(executor),
      statusChanged_(executor) {
  medium = ::Ethernet::Medium::WIRELESS;
}

Radio::~Radio() = default;

bool Radio::attach() {
  bsd_wlan_hooks hooks = {.deliver = deliver, .changed = changed, .room = room, .argument = this};
  bsd_host_lock();
  auto error = bsd_wlan_attach(interface_, &hooks);
  if (error == 0) {
    bsd_wlan_address(interface_, address);
    bsd_wlan_read_status(interface_, &status_);
  }
  bsd_host_unlock();
  if (error != 0) {
    base::logError("Could not attach %s to the wireless layer: %d.", name().c_str(), error);
    return false;
  }

  startLink(::Ethernet::Link::DOWN, 0);
  return true;
}

void logFromLayer(int level, const char *text) {
  if (level <= 3) {
    base::logError("%s", text);
  } else if (level == 4) {
    base::logWarning("%s", text);
  } else if (level <= 6) {
    base::logInfo("%s", text);
  } else {
    base::logDebug("%s", text);
  }
}

void dispatch(const PortPacket &packet) {
  if (packet.type != PortPacket::Type::kUser || packet.key == 0) {
    return;
  }
  reinterpret_cast<Wakeable *>(packet.key)->service();
}

void Wakeable::wake() {
  if (!pending_.exchange(true)) {
    sendPacket(port_, reinterpret_cast<uintptr_t>(this));
  }
}

bool FrameInbox::push(mbuf *m) {
  std::vector<uint8_t> frame(bsd_mbuf_length(m));
  bsd_mbuf_copy(m, frame.data());
  bsd_mbuf_free(m);
  std::lock_guard held(lock_);
  if (frames_.size() >= kWaitingLimit) {
    return false;
  }
  frames_.push_back(std::move(frame));
  return true;
}

std::vector<std::vector<uint8_t>> FrameInbox::take() {
  std::lock_guard held(lock_);
  return std::exchange(frames_, {});
}

bool LayerCall::await_suspend(std::coroutine_handle<> waiter) {
  if (where_ == kOwnThread) {
    std::thread([this, done = done_.sender()] {
      bsd_host_lock();
      work_();
      bsd_host_unlock();
      done(true);
    }).detach();
    return done_.await_suspend(waiter);
  }

  // Set before deferring, since the control thread may take it at once.
  sender_ = done_.sender();
  bsd_host_lock();
  auto error = bsd_wlan_defer(run, this);
  bsd_host_unlock();
  if (error != 0) {
    // Nothing will run it, so dropping the sender resumes the caller with nothing done; the work's
    // own result stays at its initial value, which callers treat as not having happened.
    base::logError("Could not hand work to the wireless layer: %d.", error);
    sender_.reset();
  }
  return done_.await_suspend(waiter);
}

// Takes the sender before the work, since the caller may resume, and this go away, as soon as it is
// called.
void LayerCall::run(void *self) {
  auto &call = *static_cast<LayerCall *>(self);
  auto done = std::move(*call.sender_);
  call.sender_.reset();
  call.work_();
  done(true);
}

void Radio::deliver(void *self, mbuf *m) {
  auto &radio = *static_cast<Radio *>(self);
  if (radio.inbox_.push(m)) {
    radio.wake();
  } else {
    radio.inboxDrops_.fetch_add(1, std::memory_order_relaxed);
  }
}

void Radio::changed(void *self) {
  auto &radio = *static_cast<Radio *>(self);
  radio.statusMayHaveChanged_ = true;
  radio.wake();
}

void Radio::room(void *self) { static_cast<Radio *>(self)->wake(); }

void Radio::service() {
  serviced();
  auto frames = inbox_.take();
  auto statusChanged = statusMayHaveChanged_.exchange(false);

  overran(inboxDrops_.exchange(0, std::memory_order_relaxed));
  for (auto &frame : frames) {
    if (!framePathOpen() || frame.size() < ethernet::kHeaderSize) {
      continue;
    }
    if (waiting_.size() >= kWaitingLimit) {
      overran(1);
      continue;
    }
    waiting_.push_back(std::move(frame));
  }
  fillBuffers();
  sendWaiting();

  if (statusChanged) {
    refreshStatus();
  }
}

void Radio::fillBuffers() {
  while (!waiting_.empty() && !receiveFree_.empty()) {
    auto index = receiveFree_.back();
    receiveFree_.pop_back();
    const auto &frame = waiting_.front();
    auto length = std::min<size_t>(frame.size(), layout().bufferSize - layout().receiveOffset);
    std::memcpy(buffer(index) + layout().receiveOffset, frame.data(), length);
    completeReceive(index, static_cast<uint32_t>(length));
    waiting_.pop_front();
  }
}

base::Async<bool> Radio::measure() {
  if (status_.link_up && bsd_wlan_measures(interface_)) {
    co_await LayerCall(executor_, [this] { bsd_wlan_measure(interface_); });
  }
  co_return true;
}

void Radio::refreshStatus() {
  bsd_wlan_status now;
  bsd_host_lock();
  bsd_wlan_read_status(interface_, &now);
  bsd_host_unlock();

  // Still up, through another access point: a roam. The network behind it may differ, so the
  // ethernet side reports a new link.
  auto roamed = status_.link_up && now.link_up && now.has_bss &&
                std::memcmp(now.bssid, status_.bssid, sizeof(now.bssid)) != 0;
  // What the radio measures is kept current, but changes nothing anyone waits for: watchers and
  // the ethernet link hear only of changes to the association itself.
  auto changed = bsd_wlan_status_changed(&status_, &now);
  status_ = now;
  if (!changed && linkReported_) {
    return;
  }
  linkReported_ = true;
  if (changed) {
    if (!++statusGeneration_) {
      ++statusGeneration_;
    }
    statusChanged_.notify();
  }

  auto link = ::Ethernet::Link::DOWN;
  if (status_.link_up) {
    link = ::Ethernet::Link::UP;
  } else if (status_.state == BSD_WLAN_JOINING) {
    link = ::Ethernet::Link::CONNECTING;
  }
  setLink(link, status_.link_up ? status_.bits_per_second : 0);
  if (roamed) {
    renewLink();
  }
}

void Radio::post(uint32_t index, uint64_t) { receiveFree_.push_back(index); }

// Buffers came back, which frames may be waiting for.
void Radio::posted() { fillBuffers(); }

void Radio::send(uint32_t index, uint64_t, uint32_t offset, uint32_t length) {
  outgoing_.push_back({index, offset, length});
}

void Radio::sent() { sendWaiting(); }

void Radio::sendWaiting() {
  if (outgoing_.empty()) {
    return;
  }

  size_t taken = 0;
  bsd_host_lock();
  while (taken < outgoing_.size() && bsd_wlan_has_room(interface_)) {
    const auto &frame = outgoing_[taken++];
    bsd_if_transmit(interface_, buffer(frame.index) + frame.offset, frame.length);
  }
  bsd_host_unlock();

  for (; taken; --taken) {
    auto index = outgoing_.front().index;
    outgoing_.pop_front();
    completeTransmit(index);
  }
}

bool Radio::reclaim() {
  waiting_.clear();
  receiveFree_.clear();
  outgoing_.clear();
  return true;
}

void Radio::halt() { reclaim(); }

// Leaves the network, deauthenticating from its access point, and stops the radio, as iwm's own
// quiesce does. On its own thread, since a scan on the control thread would hold up the stop for
// as long as it takes. The radio then serves as an idle one does: a network is joined again by
// asking, as the wireless service does on seeing the radio idle, so a stop that fails leaves it
// usable.
base::Async<bool> Radio::prepareToStop() {
  co_await LayerCall(executor_, [this] { bsd_wlan_leave(interface_); }, LayerCall::kOwnThread);
  co_return true;
}

// Leaves the network and stops the radio, as for the machine stopping; the driver's stop ends its
// DMA. The frame path's buffers are the class's again, so none is kept here. The radio wakes idle,
// and the wireless service, seeing it so, joins a known network again, as after losing one.
//
// Leaving makes the radio idle, and the wireless service answers that with a scan at once, which
// would bring the hardware up and load its firmware as the machine sleeps. Calls from here on wait
// for resume. The first leave, on its own thread, cuts short a scan the control thread is in; a
// scan or join that got past the check before it may have brought the radio up again, so a second
// leave follows on the control thread, after whatever was there.
base::Async<bool> Radio::suspendDevice() {
  asleep_ = true;
  co_await LayerCall(executor_, [this] { bsd_wlan_leave(interface_); }, LayerCall::kOwnThread);
  co_await layer([this] { bsd_wlan_leave(interface_); });
  waiting_.clear();
  receiveFree_.clear();
  outgoing_.clear();
  co_return true;
}

// Bringing the radio up again is the next join's, which starts the hardware from reset as any
// ifconfig up does, loading its firmware again.
base::Async<bool> Radio::resumeDevice() {
  auto restored = !restoreBus || restoreBus();
  asleep_ = false;
  awake_.notify();
  co_return restored;
}

base::Async<bool> Radio::whileAwake(std::function<void()> work) {
  for (;;) {
    while (asleep_) {
      co_await awake_;
    }
    auto held = false;
    co_await layer([&] {
      if (asleep_) {
        held = true;
        return;
      }
      work();
    });
    if (!held) {
      co_return true;
    }
  }
}

base::Channel Radio::openWireless() {
  // Controls whose callers have gone. Joining, leaving, scanning and status calls wait with their
  // Control, so one goes only once its server is idle too.
  std::erase_if(controls_, [](const auto &control) {
    return control->ended && control->server->finished() && control->server->idle();
  });

  auto pair = base::Channel::create();
  auto control = std::make_unique<Control>(*this);
  control->server =
      std::make_unique<rpc::Wireless::Server>(executor_, std::move(pair.first), *control);
  control->server->onEnded(Control::disconnected, control.get());
  control->server->start();
  controls_.push_back(std::move(control));
  return std::move(pair.second);
}
} // namespace desktop::wireless
