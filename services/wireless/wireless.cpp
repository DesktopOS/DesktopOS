/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Wireless service
 *   Desktop Wireless Service
 **********************************************************/
#include "item.h"
#include "policy.h"

#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <algorithm>
#include <array>
#include <bar/publisher.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <coroutine>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <device.capnp.h>
#include <device.rpc.h>
#include <ethernet.capnp.h>
#include <ethernet.rpc.h>
#include <keys.capnp.h>
#include <keys.rpc.h>
#include <map>
#include <memory>
#include <openssl/evp.h>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <set>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <vector>
#include <wireless.capnp.h>
#include <wireless.rpc.h>
#include <wirelessnetworks.capnp.h>
#include <wirelessnetworks.rpc.h>

// Which network each radio joins, and keeping it joined: the policy over the radios' Wireless
// interfaces. Radios are found by following the ethernet class for devices whose medium is
// wireless; known networks, and whether Wi-Fi is off, are the system.wireless settings. See
// drivers/wireless.md, The wireless service.
namespace desktop::wireless_service {
namespace {
constexpr uint64_t kSecond = 1'000'000;

// How long a radio that found nothing waits before scanning again, doubling up to the longest.
constexpr uint64_t kFirstRetry = 5 * kSecond;
constexpr uint64_t kLongestRetry = 60 * kSecond;

// How long a radio that lost its network, or is having trouble joining it, is left to net80211,
// which keeps trying, before the service looks for another known network.
constexpr uint64_t kTroubleGrace = 10 * kSecond;

// How long Wireless.join waits for the radio to join or give up.
constexpr uint64_t kJoinLimit = 30 * kSecond;
// How long a join waits for a radio withdrawn during it to come back (Manager::join).
constexpr uint64_t kReturnLimit = 15 * kSecond;

// What a policy waiting on nothing but events sleeps for.
constexpr uint64_t kAsleep = 3600 * kSecond;

uint64_t now() {
  timespec time{};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return uint64_t(time.tv_sec) * kSecond + uint64_t(time.tv_nsec) / 1000;
}

Ssid ssidOf(capnp::Data::Reader data) { return Ssid(data.begin(), data.end()); }

capnp::Data::Reader dataOf(const Ssid &ssid) {
  return capnp::Data::Reader(ssid.data(), ssid.size());
}

std::string addressText(const uint8_t *address) {
  char text[18];
  snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x", address[0], address[1], address[2],
           address[3], address[4], address[5]);
  return text;
}

std::string printable(const Ssid &ssid) {
  std::string text;
  for (auto byte : ssid) {
    text += byte >= 0x20 && byte < 0x7f ? static_cast<char>(byte) : '?';
  }
  return text;
}

struct Running {
  explicit Running(unsigned &count) : count(count) { ++count; }
  ~Running() { --count; }
  unsigned &count;
};

// A radio's Wireless.status, copied out of the reply.
struct RadioStatus {
  uint64_t generation = 0;
  ::Wireless::State state = ::Wireless::State::IDLE;
  Ssid ssid;
  std::vector<uint8_t> bssid;
  struct {
    uint16_t number = 0;
    uint32_t frequency = 0;
    ::Wireless::Band band = ::Wireless::Band::BAND2_GHZ;
    bool passive = false;
  } channel;
  int16_t signal = 0;
  uint64_t bitsPerSecond = 0;
  ::Wireless::Failure failure = ::Wireless::Failure::NONE;
  uint16_t reason = 0;
  bool radioOff = false;
  struct {
    ::Wireless::Standard standard = ::Wireless::Standard::LEGACY;
    uint8_t mcs = 0;
    uint8_t streams = 0;
    uint16_t width = 0;
    bool shortGuard = false;
    uint8_t transmitAggregation = 0;
    uint8_t receiveAggregation = 0;
  } rate;
  struct {
    uint64_t frames = 0;
    uint64_t dropped = 0;
    uint32_t undecryptable = 0;
    uint32_t replayed = 0;
    uint32_t unprotected = 0;
    uint32_t unauthorized = 0;
    uint32_t keyMessages = 0;
    uint32_t keyRefused = 0;
    uint64_t errors = 0;
    uint32_t duplicates = 0;
    uint32_t late = 0;
  } received;
  struct {
    uint64_t frames = 0;
    uint64_t dropped = 0;
    uint64_t errors = 0;
    uint64_t aggregated = 0;
    uint64_t acknowledged = 0;
    uint64_t aggregates = 0;
    uint64_t finished = 0;
    uint64_t microseconds = 0;
    uint64_t longestMicroseconds = 0;
  } sent;

  // Copies what the radio measures and counts, which changes without advancing its generation.
  void measured(const RadioStatus &fresh) {
    signal = fresh.signal;
    bitsPerSecond = fresh.bitsPerSecond;
    rate = fresh.rate;
    received = fresh.received;
    sent = fresh.sent;
  }

  static RadioStatus of(::Wireless::StatusResults::Reader results) {
    RadioStatus status;
    status.generation = results.getGeneration();
    status.state = results.getState();
    status.ssid = ssidOf(results.getSsid());
    status.bssid.assign(results.getBssid().begin(), results.getBssid().end());
    if (results.hasChannel()) {
      auto channel = results.getChannel();
      status.channel.number = channel.getNumber();
      status.channel.frequency = channel.getFrequency();
      status.channel.band = channel.getBand();
      status.channel.passive = channel.getPassive();
    }
    status.signal = results.getSignal();
    status.bitsPerSecond = results.getBitsPerSecond();
    status.failure = results.getFailure();
    status.reason = results.getReason();
    status.radioOff = results.getRadioOff();
    if (results.hasRate()) {
      auto rate = results.getRate();
      status.rate.standard = rate.getStandard();
      status.rate.mcs = rate.getMcs();
      status.rate.streams = rate.getStreams();
      status.rate.width = rate.getWidth();
      status.rate.shortGuard = rate.getShortGuard();
      status.rate.transmitAggregation = rate.getTransmitAggregation();
      status.rate.receiveAggregation = rate.getReceiveAggregation();
    }
    if (results.hasReceived()) {
      auto received = results.getReceived();
      status.received.frames = received.getFrames();
      status.received.dropped = received.getDropped();
      status.received.undecryptable = received.getUndecryptable();
      status.received.replayed = received.getReplayed();
      status.received.unprotected = received.getUnprotected();
      status.received.unauthorized = received.getUnauthorized();
      status.received.keyMessages = received.getKeyMessages();
      status.received.keyRefused = received.getKeyRefused();
      status.received.errors = received.getErrors();
      status.received.duplicates = received.getDuplicates();
      status.received.late = received.getLate();
    }
    if (results.hasSent()) {
      auto sent = results.getSent();
      status.sent.frames = sent.getFrames();
      status.sent.dropped = sent.getDropped();
      status.sent.errors = sent.getErrors();
      status.sent.aggregated = sent.getAggregated();
      status.sent.acknowledged = sent.getAcknowledged();
      status.sent.aggregates = sent.getAggregates();
      status.sent.finished = sent.getFinished();
      status.sent.microseconds = sent.getMicroseconds();
      status.sent.longestMicroseconds = sent.getLongestMicroseconds();
    }
    return status;
  }
};

// The system.wireless settings: known networks, and which radios the service manages. The service
// writes the networks it joins and forgets, and follows the file for anyone else's changes. A
// network's key is the key agent's, which only this service may have: networks() takes it from the
// copy of them setKeys gave, and a key found in the settings is moved to the agent
// (Manager::syncKeys). See drivers/wireless.md#secrets.
class Settings {
public:
  Settings(base::Executor &executor, std::function<void()> changed) {
    settings::Diagnostic error;
    store_ = settings::domain::open({}, "system.wireless", error);
    if (!store_ || !error.message.empty()) {
      base::logWarning("The wireless settings could not be read: %s.", error.format().c_str());
    }
    if (store_) {
      store_->subscribe("",
                        [changed = std::move(changed)](std::string_view, const settings::Value *,
                                                       const settings::Value *) { changed(); });
      watcher_ = std::make_unique<settings::Watcher>(
          executor, *store_, settings::Roots{}, "system.wireless",
          [](const settings::Diagnostic &error) {
            base::logWarning("The wireless settings were not applied: %s.", error.format().c_str());
          });
    }
  }

  std::vector<KnownNetwork> networks() const {
    std::vector<KnownNetwork> known;
    const auto *list = store_ ? store_->get("networks") : nullptr;
    if (!list || !list->isArray()) {
      return known;
    }
    for (const auto &entry : list->asArray()) {
      const auto *ssid = entry.find("ssid");
      if (!entry.isObject() || !ssid || !ssid->isString() || ssid->asString().empty() ||
          ssid->asString().size() > 32) {
        continue;
      }
      KnownNetwork network;
      network.ssid.assign(ssid->asString().begin(), ssid->asString().end());
      if (const auto *security = entry.find("security"); security && security->isString()) {
        network.security =
            security->asString() == "open" ? Security::kOpen : Security::kWpa2Personal;
      }
      if (network.security == Security::kWpa2Personal) {
        auto key = keys_.find(network.ssid);
        if (key == keys_.end()) {
          base::logDebug("Known network %s has no key in the key agent.",
                         printable(network.ssid).c_str());
          continue;
        }
        network.pmk = key->second;
      }
      if (const auto *hidden = entry.find("hidden"); hidden && hidden->isBoolean()) {
        network.hidden = hidden->asBoolean();
      }
      if (const auto *autoJoin = entry.find("autoJoin"); autoJoin && autoJoin->isBoolean()) {
        network.autoJoin = autoJoin->asBoolean();
      }
      network.frequencies = channelsOf(entry);
      known.push_back(std::move(network));
    }
    return known;
  }

  // Whether Wi-Fi is turned off.
  bool off() const {
    const auto *off = store_ ? store_->get("off") : nullptr;
    return off && off->isBoolean() && off->asBoolean();
  }

  bool setOff(bool off) {
    if (!store_) {
      return false;
    }
    settings::Diagnostic error;
    if (!store_->set("off", settings::Value(off), error) || !store_->save(error)) {
      base::logWarning("Whether Wi-Fi is off could not be saved: %s.", error.format().c_str());
      return false;
    }
    return true;
  }

  bool managed(const uint8_t *address) const {
    const auto *enabled =
        store_ ? store_->get("radios." + addressText(address) + ".enabled") : nullptr;
    return !enabled || !enabled->isBoolean() || enabled->asBoolean();
  }

  // The networks' keys, as the key agent last gave them, and as this service changed them since.
  using Keys = std::map<Ssid, std::array<uint8_t, 32>>;
  void setKeys(Keys keys) { keys_ = std::move(keys); }
  void keepKey(const Ssid &ssid, const std::array<uint8_t, 32> &key) { keys_[ssid] = key; }
  void dropKey(const Ssid &ssid) { keys_.erase(ssid); }

  // The keys written in the settings, as 64 hexadecimal digits beside a network, which are to be
  // moved to the key agent.
  Keys keysInSettings() const {
    Keys found;
    for (const auto &entry : entries()) {
      const auto *ssid = entry.isObject() ? entry.find("ssid") : nullptr;
      const auto *key = entry.isObject() ? entry.find("key") : nullptr;
      std::array<uint8_t, 32> parsed{};
      if (ssid && ssid->isString() && !ssid->asString().empty() && key && key->isString() &&
          parseKey(key->asString(), parsed)) {
        found[Ssid(ssid->asString().begin(), ssid->asString().end())] = parsed;
      }
    }
    return found;
  }

  // Removes the keys of `moved` from the settings, once the key agent holds them, and saves.
  bool dropKeysFromSettings(const Keys &moved) {
    auto list = entries();
    for (auto &entry : list) {
      const auto *ssid = entry.isObject() ? entry.find("ssid") : nullptr;
      if (ssid && ssid->isString() &&
          moved.contains(Ssid(ssid->asString().begin(), ssid->asString().end()))) {
        entry.erase("key");
      }
    }
    return save(std::move(list));
  }

  // Adds the network, or replaces the entry with its name, and saves. Its key is the key agent's.
  bool remember(const KnownNetwork &network) {
    auto list = entries();
    settings::Value::Object entry;
    entry.emplace_back("ssid",
                       settings::Value(std::string(network.ssid.begin(), network.ssid.end())));
    entry.emplace_back(
        "security", settings::Value(network.security == Security::kOpen ? "open" : "wpa2Personal"));
    if (network.hidden) {
      entry.emplace_back("hidden", settings::Value(true));
    }
    auto found = std::find_if(list.begin(), list.end(),
                              [&](const auto &held) { return named(held, network.ssid); });
    // What the caller did not say about the network is kept: whether it joins on its own, and the
    // channels it was joined on before those the caller gives.
    auto channels = network.frequencies;
    if (found != list.end()) {
      for (auto frequency : channelsOf(*found)) {
        noteChannel(channels, frequency, false);
      }
    }
    if (!channels.empty()) {
      settings::Value::Array values;
      for (auto frequency : channels) {
        values.emplace_back(int64_t(frequency));
      }
      entry.emplace_back("channels", settings::Value(std::move(values)));
    }
    if (found != list.end()) {
      if (const auto *autoJoin = found->find("autoJoin")) {
        entry.emplace_back("autoJoin", *autoJoin);
      }
      *found = settings::Value(std::move(entry));
    } else {
      list.emplace_back(std::move(entry));
    }
    return save(std::move(list));
  }

  // Records that a known network was joined on the channel at `frequency` (MHz), and saves when
  // that changes its channels. False if it is not known, or could not be saved.
  bool joinedOn(const Ssid &ssid, uint16_t frequency) {
    auto list = entries();
    auto found =
        std::find_if(list.begin(), list.end(), [&](const auto &held) { return named(held, ssid); });
    if (found == list.end()) {
      return false;
    }
    auto channels = channelsOf(*found);
    auto before = channels;
    noteChannel(channels, frequency, true);
    if (channels == before) {
      return true;
    }
    settings::Value::Array values;
    for (auto channel : channels) {
      values.emplace_back(int64_t(channel));
    }
    found->set("channels", settings::Value(std::move(values)));
    return save(std::move(list));
  }

  // Removes the network and saves. False if it was not known or could not be saved.
  bool forget(const Ssid &ssid) {
    auto list = entries();
    auto removed = std::erase_if(list, [&](const auto &held) { return named(held, ssid); });
    return removed && save(std::move(list));
  }

private:
  // How many channels a known network keeps: enough for an access point on each band, or a few
  // access points of one network.
  static constexpr size_t kChannelsKept = 4;

  static std::vector<uint16_t> channelsOf(const settings::Value &entry) {
    std::vector<uint16_t> channels;
    const auto *list = entry.isObject() ? entry.find("channels") : nullptr;
    if (!list || !list->isArray()) {
      return channels;
    }
    for (const auto &value : list->asArray()) {
      if (value.isInteger() && value.asInteger() >= 2400 && value.asInteger() <= 7200) {
        noteChannel(channels, static_cast<uint16_t>(value.asInteger()), false);
      }
    }
    return channels;
  }

  // Puts `frequency` among `channels`, first or last, once, keeping kChannelsKept.
  static void noteChannel(std::vector<uint16_t> &channels, uint16_t frequency, bool first) {
    if (first) {
      std::erase(channels, frequency);
      channels.insert(channels.begin(), frequency);
    } else if (std::find(channels.begin(), channels.end(), frequency) == channels.end()) {
      channels.push_back(frequency);
    }
    if (channels.size() > kChannelsKept) {
      channels.resize(kChannelsKept);
    }
  }

  static bool named(const settings::Value &entry, const Ssid &ssid) {
    const auto *name = entry.isObject() ? entry.find("ssid") : nullptr;
    return name && name->isString() &&
           Ssid(name->asString().begin(), name->asString().end()) == ssid;
  }

  settings::Value::Array entries() const {
    const auto *list = store_ ? store_->get("networks") : nullptr;
    return list && list->isArray() ? list->asArray() : settings::Value::Array{};
  }

  bool save(settings::Value::Array list) {
    if (!store_) {
      return false;
    }
    settings::Diagnostic error;
    if (!store_->set("networks", settings::Value(std::move(list)), error) || !store_->save(error)) {
      base::logWarning("The known networks could not be saved: %s.", error.format().c_str());
      return false;
    }
    return true;
  }

  std::unique_ptr<settings::Store> store_;
  std::unique_ptr<settings::Watcher> watcher_;
  Keys keys_;
};

class Manager;

// One radio, and the policy that keeps it joined. The policy runs whenever something it depends on
// changes: the radio's status, the settings, or a caller's command, and otherwise after its retry
// interval.
class Station {
public:
  Station(Manager &manager, std::string name, base::Channel device);
  ~Station();

  base::Task run();

  // Stops using the radio, which was withdrawn. The object stays until `idle`.
  void end();
  bool idle() const { return ended_ && !running_; }
  bool ended() const { return ended_; }

  const std::string &name() const { return name_; }
  bool radio() const { return ready_; }
  const uint8_t *address() const { return address_; }
  bool managed() const { return managed_; }
  bool paused() const { return paused_; }
  const RadioStatus &status() const { return status_; }

  // The settings changed: whether the radio is managed, the networks it may join, and whether
  // Wi-Fi is off, which leaves any network.
  void settingsChanged();

  // Callers' commands. Each fails with kNotReady while the settings leave the radio to others, and
  // joining also while Wi-Fi is off or the radio's kill switch holds it off.
  struct Joined {
    SystemCallError status = SystemCallError::kSuccess;
    ::Wireless::Failure failure = ::Wireless::Failure::NONE;
    uint16_t reason = 0;
    // The radio was withdrawn before the join was over.
    bool withdrawn = false;
  };
  // Manager::join is what callers use.
  base::Async<Joined> joinNow(KnownNetwork network);
  base::Async<SystemCallError> leaveNow(bool pause);

  // One access point a scan heard.
  struct Access {
    Ssid ssid;
    int16_t signal = 0;
    uint8_t security = 0;
    uint16_t channel = 0;
    uint32_t frequency = 0;
    ::Wireless::Band band = ::Wireless::Band::BAND2_GHZ;
    uint64_t bitsPerSecond = 0;
  };
  struct Scanned {
    SystemCallError status = SystemCallError::kSuccess;
    std::vector<Access> accesses;
  };
  // What the radio hears, probing for `probe` when it is not empty, and scanning only the channels
  // at `frequencies` (MHz) when there are any.
  base::Async<Scanned> listen(const Ssid &probe, const std::vector<uint16_t> &frequencies = {});
  base::Async<const KnownNetwork *> chooseFromEveryChannel(const std::vector<KnownNetwork> &known);

  // Reads the radio's signal and rate now, which its status updates leave as they were. False if
  // the radio could not be asked.
  base::Async<bool> measure();

private:
  base::Task follow();
  base::Task policy();
  base::Task turnOff();
  void keepOff();
  base::Async<uint64_t> decide(uint64_t &retry);
  base::Async<bool> join(const KnownNetwork &network);
  void wake();
  bool acting() const;

  Manager &manager_;
  std::string name_;
  base::rpc::Client deviceTransport_;
  rpc::Ethernet::Client ethernet_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Wireless::Client> wireless_;

  uint8_t address_[6] = {};
  bool ready_ = false;
  bool ended_ = false;
  bool managed_ = true;
  bool paused_ = false;
  bool commanding_ = false;
  bool leaving_ = false;
  unsigned running_ = 0;

  RadioStatus status_;
  base::Waiters statusChanged_;

  // The network the service last asked the radio to join, and networks not to join on its own
  // again until the settings change or a caller asks: those that failed with a wrong key.
  Ssid target_;
  std::set<Ssid> avoided_;
  // When the radio, joining, first reported a failure it is still reporting.
  uint64_t troubleSince_ = 0;

  // When the radio began finding a network it has not yet joined: the scan that looked for one, a
  // join asked for, or the link lost. Zero when joined, or not trying. Timed only to say in the log
  // how long joining took.
  uint64_t seeking_ = 0;

  base::Timer timer_ = base::Timer::create();
  bool woken_ = false;
};

// Every radio, the settings, and the generation callers follow.
class Manager {
public:
  explicit Manager(base::Executor &executor)
      : executor_(executor), settings_(executor,
                                       [this] {
                                         settingsChanged();
                                         executor_.spawn(syncKeys());
                                       }),
        changes_(executor) {
    off_ = settings_.off();
    if (off_) {
      base::logInfo("Wi-Fi is off.");
    }
    executor_.spawn(syncKeys());
  }

  // Moves the keys written in the settings to the key agent, then takes every network's key from
  // it, and has the radios look again. Run at the start and whenever the settings change, which
  // includes the user volume holding them appearing after the service started, and only one at a
  // time: a change while one runs makes it run again.
  base::Task syncKeys() {
    if (syncing_) {
      syncAgain_ = true;
      co_return;
    }
    syncing_ = true;
    do {
      syncAgain_ = false;
      auto opened = co_await base::openService(executor_, "keys");
      if (!opened.ok()) {
        base::logWarning("The key agent could not be reached for the networks' keys: %ld.",
                         static_cast<long>(opened.status()));
        break;
      }
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Keys::kInterfaceId);
      rpc::Keys::Client keys(transport);
      transport.start();

      Settings::Keys moved;
      for (const auto &[ssid, key] : settings_.keysInSettings()) {
        auto request = keys.keepWirelessKeyRequest();
        request.setSsid(capnp::Data::Reader(ssid.data(), ssid.size()));
        request.setKey(capnp::Data::Reader(key.data(), key.size()));
        if ((co_await request.send()).ok()) {
          moved[ssid] = key;
        }
      }
      if (!moved.empty() && settings_.dropKeysFromSettings(moved)) {
        base::logInfo("Moved the keys of %zu network(s) from the settings to the key agent.",
                      moved.size());
      }

      auto answered = co_await keys.wirelessKeysRequest().send();
      transport.stop();
      if (!answered.ok()) {
        base::logWarning("The key agent did not give the networks' keys: %ld.",
                         static_cast<long>(answered.status()));
        break;
      }
      Settings::Keys held;
      for (auto network : answered.results().getKeys()) {
        if (network.getKey().size() == 32) {
          std::copy(network.getKey().begin(), network.getKey().end(),
                    held[Ssid(network.getSsid().begin(), network.getSsid().end())].begin());
        }
      }
      settings_.setKeys(std::move(held));
    } while (syncAgain_);
    syncing_ = false;
    settingsChanged();
  }

  // Keeps a network the service joined: its key in the key agent, and the rest in the settings.
  base::Async<bool> remember(const KnownNetwork &network) {
    if (network.security == Security::kWpa2Personal) {
      auto opened = co_await base::openService(executor_, "keys");
      if (!opened.ok()) {
        co_return false;
      }
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Keys::kInterfaceId);
      rpc::Keys::Client keys(transport);
      transport.start();
      auto request = keys.keepWirelessKeyRequest();
      request.setSsid(capnp::Data::Reader(network.ssid.data(), network.ssid.size()));
      request.setKey(capnp::Data::Reader(network.pmk.data(), network.pmk.size()));
      auto kept = co_await request.send();
      transport.stop();
      if (!kept.ok()) {
        co_return false;
      }
      settings_.keepKey(network.ssid, network.pmk);
    }
    co_return settings_.remember(network);
  }

  base::Executor &executor() { return executor_; }
  Settings &settings() { return settings_; }

  // Whether Wi-Fi is off, as the settings last said.
  bool off() const { return off_; }

  // Turns Wi-Fi off or on, through the settings.
  bool setOff(bool off) {
    if (!settings_.setOff(off)) {
      return false;
    }
    settingsChanged();
    return true;
  }

  void settingsChanged() {
    auto off = settings_.off();
    if (off != off_) {
      off_ = off;
      base::logInfo("Wi-Fi is %s.", off ? "off" : "on");
    }
    for (auto &station : stations_) {
      station->settingsChanged();
    }
    changed();
  }

  uint64_t generation() const { return generation_; }
  base::Waiters &changes() { return changes_; }
  void changed() {
    if (!++generation_) {
      ++generation_;
    }
    changes_.notify();
  }

  // Forgets a known network, and leaves it on every radio joined to it. False when it is not
  // known.
  base::Async<bool> forget(Ssid ssid) {
    if (!settings_.forget(ssid)) {
      co_return false;
    }
    settings_.dropKey(ssid);
    if (auto opened = co_await base::openService(executor_, "keys"); opened.ok()) {
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Keys::kInterfaceId);
      rpc::Keys::Client keys(transport);
      transport.start();
      auto request = keys.forgetWirelessKeyRequest();
      request.setSsid(capnp::Data::Reader(ssid.data(), ssid.size()));
      (void)co_await request.send();
      transport.stop();
    }
    for (auto *station : radios()) {
      if (station->managed() && station->status().state != ::Wireless::State::IDLE &&
          station->status().ssid == ssid) {
        (void)co_await station->leaveNow(false);
      }
    }
    co_return true;
  }

  // Radios in the order they were found, which is the order status lists them.
  std::vector<Station *> radios() const {
    std::vector<Station *> found;
    for (const auto &station : stations_) {
      if (station->radio() && !station->idle()) {
        found.push_back(station.get());
      }
    }
    return found;
  }

  // The radio named `name`, or the first managed one for an empty name. Null when there is none.
  Station *find(const std::string &name) const {
    for (auto *station : radios()) {
      if (name.empty() ? station->managed() : station->name() == name) {
        return station;
      }
    }
    return nullptr;
  }

  // Joins a network with a radio, for a caller. A radio whose driver starts again meanwhile, as one
  // does when its card's firmware stops, comes back as another with the same address, and the join
  // is asked of it once more.
  base::Async<Station::Joined> join(Station &station, KnownNetwork network) {
    std::array<uint8_t, 6> address;
    std::copy_n(station.address(), address.size(), address.begin());
    auto joined = co_await station.joinNow(network);
    if (!joined.withdrawn) {
      co_return joined;
    }

    struct Deadline {
      bool expired = false;
      base::Timer timer = base::Timer::create();
    };
    auto deadline = std::make_shared<Deadline>();
    deadline->timer.setAfter(std::chrono::microseconds(kReturnLimit));
    executor_.spawn([](Manager &manager, std::shared_ptr<Deadline> deadline) -> base::Task {
      (void)co_await base::Awaitable(manager.executor_, deadline->timer.handle());
      deadline->expired = true;
      manager.changes_.notify();
    }(*this, deadline));
    while (!deadline->expired) {
      for (auto *returned : radios()) {
        if (std::equal(address.begin(), address.end(), returned->address()) && !returned->ended()) {
          deadline->timer.setAfter(std::chrono::microseconds(0));
          base::logInfo("The radio joining %s is back as %s.", printable(network.ssid).c_str(),
                        returned->name().c_str());
          co_return co_await returned->joinNow(std::move(network));
        }
      }
      co_await changes_;
    }
    co_return joined;
  }

  // Follows the ethernet class, giving each device a Station, which finds out whether it is a
  // radio. Devices withdrawn end theirs.
  base::Task follow() {
    auto opened = co_await base::openService(executor_, "devices");
    if (!opened.ok()) {
      base::logError("The device registry could not be reached (%ld); no radio will be used.",
                     static_cast<long>(opened.status()));
      co_return;
    }
    base::Channel registryChannel = opened.handles.service.take();
    base::rpc::Client transport(executor_, std::move(registryChannel),
                                rpc::DeviceRegistry::kInterfaceId);
    rpc::DeviceRegistry::Client registry(transport);
    transport.start();

    uint64_t generation = 0;
    for (;;) {
      auto request = registry.watchRequest();
      request.setClass("ethernet");
      request.setGeneration(generation);
      auto watched = co_await request.send();
      if (!watched.ok()) {
        base::logError("Watching ethernet devices failed (%ld).",
                       static_cast<long>(watched.status()));
        co_return;
      }
      generation = watched.results().getGeneration();
      std::vector<std::string> present;
      for (auto name : watched.results().getDevices()) {
        present.emplace_back(name.cStr());
      }

      for (auto &station : stations_) {
        if (std::find(present.begin(), present.end(), station->name()) == present.end()) {
          station->end();
        }
      }
      std::erase_if(stations_, [](const auto &station) { return station->idle(); });

      for (const auto &name : present) {
        auto known = std::any_of(stations_.begin(), stations_.end(), [&](const auto &station) {
          return station->name() == name && !station->idle();
        });
        if (known) {
          continue;
        }
        auto open = registry.openRequest();
        open.setName(name);
        auto device = co_await open.send();
        if (!device.ok()) {
          base::logWarning("%s could not be opened (%ld).", name.c_str(),
                           static_cast<long>(device.status()));
          continue;
        }
        stations_.push_back(std::make_unique<Station>(*this, name, device.handles.device.take()));
        executor_.spawn(stations_.back()->run());
      }
      changed();
    }
  }

  // Follows the firmware for a laptop's wireless key, which turns Wi-Fi off and on. A machine
  // without a firmware device, such as the aarch64 virt board, or without a wireless button, has
  // no key, and this stops quietly.
  base::Task followFirmware() {
    auto opened = co_await base::openService(executor_, "devices");
    if (!opened.ok()) {
      co_return;
    }
    base::Channel registryChannel = opened.handles.service.take();
    base::rpc::Client registryTransport(executor_, std::move(registryChannel),
                                        rpc::DeviceRegistry::kInterfaceId);
    rpc::DeviceRegistry::Client registry(registryTransport);
    registryTransport.start();
    auto open = registry.openRequest();
    open.setName("firmware/0");
    auto device = co_await open.send();
    registryTransport.stop();
    if (!device.ok()) {
      co_return;
    }

    base::Channel channel = device.handles.device.take();
    base::rpc::Client transport(executor_, std::move(channel), rpc::Acpi::kInterfaceId);
    rpc::Acpi::Client firmware(transport);
    transport.start();

    // Presses are counted by the firmware service, so each is acted on once whatever else watch
    // reports around it, and those before this started are not acted on at all.
    auto button = co_await firmware.wirelessButtonRequest().send();
    if (!button.ok() || !button.results().getPresent()) {
      co_return;
    }
    auto presses = button.results().getPresses();

    uint64_t seen = 0;
    for (;;) {
      auto request = firmware.watchRequest();
      request.setSeen(seen);
      auto answered = co_await request.send();
      if (!answered.ok()) {
        base::logWarning("Watching the firmware stopped with %ld.",
                         static_cast<long>(answered.status()));
        co_return;
      }
      seen = answered.results().getCount();
      auto read = co_await firmware.wirelessButtonRequest().send();
      if (!read.ok()) {
        continue;
      }
      for (; presses < read.results().getPresses(); ++presses) {
        base::logInfo("The wireless key turns Wi-Fi %s.", off_ ? "on" : "off");
        (void)setOff(!off_);
      }
    }
  }

private:
  base::Executor &executor_;
  Settings settings_;
  bool syncing_ = false;
  bool syncAgain_ = false;
  bool off_ = false;
  uint64_t generation_ = 1;
  base::Waiters changes_;
  std::vector<std::unique_ptr<Station>> stations_;
};

Station::Station(Manager &manager, std::string name, base::Channel device)
    : manager_(manager), name_(std::move(name)),
      deviceTransport_(manager.executor(), std::move(device), rpc::Ethernet::kInterfaceId),
      ethernet_(deviceTransport_), statusChanged_(manager.executor()) {
  deviceTransport_.start();
}

Station::~Station() { end(); }

void Station::end() {
  if (ended_) {
    return;
  }
  ended_ = true;
  deviceTransport_.stop();
  if (transport_) {
    transport_->stop();
  }
  statusChanged_.notify();
  wake();
}

void Station::wake() {
  woken_ = true;
  timer_.setAfter(std::chrono::microseconds(0));
}

base::Task Station::run() {
  Running running(running_);
  auto described = co_await ethernet_.infoRequest().send();
  if (!described.ok() || described.results().getMedium() != ::Ethernet::Medium::WIRELESS ||
      described.results().getAddress().size() != sizeof(address_)) {
    // Not a radio: kept, ended, so the device is not opened again while it stays.
    end();
    co_return;
  }
  std::memcpy(address_, described.results().getAddress().begin(), sizeof(address_));

  auto controlled = co_await ethernet_.wirelessRequest().send();
  if (!controlled.ok() || ended_) {
    base::logWarning("%s's radio could not be reached (%ld).", name_.c_str(),
                     static_cast<long>(controlled.status()));
    end();
    co_return;
  }
  transport_ = std::make_unique<base::rpc::Client>(
      manager_.executor(), controlled.handles.control.take(), rpc::Wireless::kInterfaceId);
  wireless_ = std::make_unique<rpc::Wireless::Client>(*transport_);
  transport_->start();

  managed_ = manager_.settings().managed(address_);
  auto first = co_await wireless_->statusRequest().send();
  if (!first.ok() || ended_) {
    end();
    co_return;
  }
  status_ = RadioStatus::of(first.results());
  ready_ = true;
  base::logInfo("%s is a radio, address %s%s.", name_.c_str(), addressText(address_).c_str(),
                managed_ ? "" : ", left to other programs by the wireless settings");
  manager_.changed();

  manager_.executor().spawn(follow());
  manager_.executor().spawn(policy());
  keepOff();
}

bool Station::acting() const {
  return ready_ && managed_ && !paused_ && !commanding_ && !ended_ && !manager_.off() &&
         !status_.radioOff;
}

// While Wi-Fi is off, a radio the service manages joins nothing: one that is joined or joining
// leaves, which also takes it down.
void Station::keepOff() {
  if (manager_.off() && ready_ && managed_ && !ended_ && !leaving_ && !commanding_ &&
      status_.state != ::Wireless::State::IDLE) {
    manager_.executor().spawn(turnOff());
  }
}

base::Task Station::turnOff() {
  Running running(running_);
  leaving_ = true;
  target_.clear();
  auto left = co_await wireless_->leaveRequest().send();
  if (!left.ok() && !ended_) {
    base::logWarning("%s could not leave its network (%ld).", name_.c_str(),
                     static_cast<long>(left.status()));
  }
  leaving_ = false;
  wake();
}

base::Async<bool> Station::measure() {
  Running running(running_);
  if (!ready_ || ended_) {
    co_return false;
  }
  auto response = co_await wireless_->statusRequest().send();
  if (!response.ok() || ended_) {
    co_return false;
  }
  status_.measured(RadioStatus::of(response.results()));
  co_return true;
}

base::Task Station::follow() {
  Running running(running_);
  while (!ended_) {
    auto request = wireless_->statusRequest();
    request.setSince(status_.generation);
    auto response = co_await request.send();
    if (ended_) {
      break;
    }
    if (!response.ok()) {
      base::logWarning("%s's status could not be followed (%ld).", name_.c_str(),
                       static_cast<long>(response.status()));
      end();
      break;
    }
    auto before = status_.state;
    status_ = RadioStatus::of(response.results());
    if (status_.state == ::Wireless::State::JOINED && before != ::Wireless::State::JOINED) {
      if (seeking_) {
        base::logInfo("%s joined %s in %.1f s.", name_.c_str(), printable(status_.ssid).c_str(),
                      double(now() - seeking_) / kSecond);
      } else {
        base::logInfo("%s joined %s.", name_.c_str(), printable(status_.ssid).c_str());
      }
      seeking_ = 0;
      // Where it was found, for the next look (Station::decide). A network not yet known is given
      // its channel as joinNow remembers it.
      if (status_.channel.frequency) {
        (void)manager_.settings().joinedOn(status_.ssid,
                                           static_cast<uint16_t>(status_.channel.frequency));
      }
    } else if (status_.state != ::Wireless::State::JOINED && before == ::Wireless::State::JOINED) {
      seeking_ = status_.state == ::Wireless::State::JOINING ? now() : 0;
    }
    statusChanged_.notify();
    manager_.changed();
    keepOff();
    wake();
  }
}

void Station::settingsChanged() {
  if (!ready_) {
    return;
  }
  auto managed = manager_.settings().managed(address_);
  if (managed != managed_) {
    managed_ = managed;
    base::logInfo("%s is %s.", name_.c_str(),
                  managed ? "managed again" : "left to other programs by the wireless settings");
  }
  avoided_.clear();
  keepOff();
  wake();
}

base::Task Station::policy() {
  Running running(running_);
  uint64_t retry = kFirstRetry;
  while (!ended_) {
    woken_ = false;
    auto sleep = co_await decide(retry);
    if (ended_) {
      break;
    }
    if (woken_) {
      sleep = 0;
    }
    timer_.setAfter(std::chrono::microseconds(sleep));
    (void)co_await base::Awaitable(manager_.executor(), timer_.handle());
  }
}

// One look at the radio: leave it to net80211 while it is joined or recovering, and otherwise
// scan for the strongest known network and join it. Returns how long to wait before looking
// again if nothing changes first.
base::Async<uint64_t> Station::decide(uint64_t &retry) {
  if (!acting()) {
    co_return kAsleep;
  }

  if (status_.state == ::Wireless::State::JOINED) {
    target_ = status_.ssid;
    troubleSince_ = 0;
    retry = kFirstRetry;
    co_return kAsleep;
  }

  if (status_.state == ::Wireless::State::JOINING) {
    if (status_.failure == ::Wireless::Failure::NONE) {
      troubleSince_ = 0;
      co_return kAsleep;
    }
    // net80211 keeps trying the network it was asked for, which is how a lost network is found
    // again. One that cannot be found, or keeps failing, is given a while before anything else.
    if (!troubleSince_) {
      troubleSince_ = now();
    }
    auto elapsed = now() - troubleSince_;
    if (status_.failure != ::Wireless::Failure::NOT_FOUND && elapsed < kTroubleGrace) {
      co_return kTroubleGrace - elapsed;
    }
  } else {
    troubleSince_ = 0;
    // A radio that gave up on a wrong key stopped trying; trying again would only fail the same
    // way.
    if (status_.failure == ::Wireless::Failure::WRONG_KEY && !target_.empty()) {
      base::logWarning(
          "%s's key for %s is wrong; it is not joined again until the settings change.",
          name_.c_str(), printable(target_).c_str());
      avoided_.insert(target_);
      target_.clear();
    }
  }

  auto known = manager_.settings().networks();
  std::erase_if(known, [&](const auto &network) {
    return !network.autoJoin || avoided_.contains(network.ssid);
  });
  if (known.empty()) {
    co_return kAsleep;
  }

  if (status_.state != ::Wireless::State::JOINING || !seeking_) {
    seeking_ = now();
  }
  auto heardIn = [](const Scanned &scanned) {
    std::vector<Heard> heard;
    for (const auto &access : scanned.accesses) {
      heard.push_back({access.ssid, access.signal, access.security});
    }
    return heard;
  };

  // The channels the known networks were last joined on are scanned first, which finds one where
  // it usually is in the time a few channels take rather than all of them (3.7 s on the XPS 13). A
  // known network heard there is joined; otherwise every channel is scanned. So a stronger known
  // network on another channel is not looked for while one is heard on its own.
  const KnownNetwork *best = nullptr;
  if (status_.state == ::Wireless::State::IDLE) {
    std::vector<uint16_t> likely;
    for (const auto &network : known) {
      for (auto frequency : network.frequencies) {
        if (std::find(likely.begin(), likely.end(), frequency) == likely.end()) {
          likely.push_back(frequency);
        }
      }
    }
    if (!likely.empty()) {
      auto nearby = co_await listen({}, likely);
      if (!acting()) {
        co_return 0;
      }
      best = choose(known, heardIn(nearby), avoided_);
    }
  }
  if (!best) {
    best = co_await chooseFromEveryChannel(known);
    if (!acting()) {
      co_return 0;
    }
  }
  if (!best) {
    auto wait = retry;
    retry = std::min(retry * 2, kLongestRetry);
    co_return wait;
  }
  if (status_.state == ::Wireless::State::JOINING && status_.ssid == best->ssid) {
    // Still the best there is: net80211 is already trying it.
    auto wait = retry;
    retry = std::min(retry * 2, kLongestRetry);
    co_return wait;
  }

  base::logInfo("%s is joining %s.", name_.c_str(), printable(best->ssid).c_str());
  auto network = *best;
  (void)co_await join(network);
  retry = kFirstRetry;
  troubleSince_ = 0;
  co_return kAsleep;
}

// Scans every channel, probes for hidden known networks not heard, and chooses among the known
// networks heard. Null when none qualifies, or the station stopped acting meanwhile.
base::Async<const KnownNetwork *>
Station::chooseFromEveryChannel(const std::vector<KnownNetwork> &known) {
  auto scanned = co_await listen({});
  if (!acting()) {
    co_return nullptr;
  }

  // Networks that hide their names are found by probing, which only a radio that is not trying to
  // join anything can do.
  for (const auto &network : known) {
    if (!network.hidden || status_.state != ::Wireless::State::IDLE) {
      continue;
    }
    auto heard = std::any_of(scanned.accesses.begin(), scanned.accesses.end(),
                             [&](const auto &access) { return access.ssid == network.ssid; });
    if (!heard) {
      auto probed = co_await listen(network.ssid);
      if (!acting()) {
        co_return nullptr;
      }
      scanned.accesses.insert(scanned.accesses.end(), probed.accesses.begin(),
                              probed.accesses.end());
    }
  }

  std::vector<Heard> heard;
  for (const auto &access : scanned.accesses) {
    heard.push_back({access.ssid, access.signal, access.security});
  }
  co_return choose(known, heard, avoided_);
}

base::Async<bool> Station::join(const KnownNetwork &network) {
  auto request = wireless_->joinRequest();
  request.setSsid(dataOf(network.ssid));
  request.setSecurity(static_cast<::Wireless::Security>(network.security));
  if (network.security == Security::kWpa2Personal) {
    request.setPmk(capnp::Data::Reader(network.pmk.data(), network.pmk.size()));
  }
  target_ = network.ssid;
  auto joined = co_await request.send();
  if (!joined.ok()) {
    base::logWarning("%s could not start joining %s (%ld).", name_.c_str(),
                     printable(network.ssid).c_str(), static_cast<long>(joined.status()));
    co_return false;
  }
  co_return true;
}

base::Async<Station::Scanned> Station::listen(const Ssid &probe,
                                              const std::vector<uint16_t> &frequencies) {
  Scanned scanned;
  auto request = wireless_->scanRequest();
  request.setSsid(dataOf(probe));
  auto list = request.initFrequencies(static_cast<unsigned>(frequencies.size()));
  for (unsigned i = 0; i < frequencies.size(); ++i) {
    list.set(i, frequencies[i]);
  }
  auto response = co_await request.send();
  if (!response.ok()) {
    scanned.status = response.status();
    co_return scanned;
  }
  for (auto network : response.results().getNetworks()) {
    auto channel = network.getChannel();
    scanned.accesses.push_back({ssidOf(network.getSsid()), network.getSignal(),
                                static_cast<uint8_t>(network.getSecurity()), channel.getNumber(),
                                channel.getFrequency(), channel.getBand(),
                                network.getBitsPerSecond()});
  }
  co_return scanned;
}

base::Async<Station::Joined> Station::joinNow(KnownNetwork network) {
  Running running(running_);
  Joined joined;
  if (!managed_ || manager_.off() || status_.radioOff) {
    joined.status = SystemCallError::kNotReady;
    co_return joined;
  }

  commanding_ = true;
  paused_ = false;
  avoided_.erase(network.ssid);
  seeking_ = now();
  manager_.changed();

  if (!co_await join(network)) {
    commanding_ = false;
    joined.status = SystemCallError::kUnexpected;
    joined.withdrawn = ended_;
    wake();
    co_return joined;
  }

  // Statuses from before the join may still be on their way; only those the radio reported after
  // it took the request count, and the first of them is read now.
  auto fresh = co_await wireless_->statusRequest().send();
  if (!fresh.ok()) {
    commanding_ = false;
    joined.status = fresh.status();
    joined.withdrawn = ended_;
    co_return joined;
  }
  auto current = RadioStatus::of(fresh.results());
  auto baseline = current.generation;

  struct Deadline {
    bool expired = false;
    base::Timer timer = base::Timer::create();
  };
  auto deadline = std::make_shared<Deadline>();
  deadline->timer.setAfter(std::chrono::microseconds(kJoinLimit));
  manager_.executor().spawn([](Station &station, std::shared_ptr<Deadline> deadline) -> base::Task {
    Running running(station.running_);
    (void)co_await base::Awaitable(station.manager_.executor(), deadline->timer.handle());
    deadline->expired = true;
    station.statusChanged_.notify();
  }(*this, deadline));

  auto succeeded = false;
  for (;;) {
    if (status_.generation > current.generation) {
      current = status_;
    }
    if (current.state == ::Wireless::State::JOINED && current.ssid == network.ssid) {
      succeeded = true;
      break;
    }
    auto failure = current.failure;
    if (current.state == ::Wireless::State::IDLE ||
        (current.generation >= baseline &&
         (failure == ::Wireless::Failure::NOT_FOUND || failure == ::Wireless::Failure::REJECTED))) {
      joined.failure =
          failure == ::Wireless::Failure::NONE ? ::Wireless::Failure::NOT_FOUND : failure;
      joined.reason = current.reason;
      break;
    }
    if (deadline->expired || ended_) {
      joined.failure =
          failure == ::Wireless::Failure::NONE ? ::Wireless::Failure::NO_ANSWER : failure;
      joined.reason = current.reason;
      joined.withdrawn = ended_;
      break;
    }
    co_await statusChanged_;
  }
  deadline->timer.setAfter(std::chrono::microseconds(0));

  if (succeeded) {
    if (current.channel.frequency) {
      network.frequencies = {static_cast<uint16_t>(current.channel.frequency)};
    }
    if (!co_await manager_.remember(network)) {
      base::logWarning("%s could not be remembered.", printable(network.ssid).c_str());
    }
  } else if (!ended_) {
    base::logInfo("%s could not join %s.", name_.c_str(), printable(network.ssid).c_str());
    target_.clear();
    (void)co_await wireless_->leaveRequest().send();
  }
  commanding_ = false;
  manager_.changed();
  wake();
  co_return joined;
}

base::Async<SystemCallError> Station::leaveNow(bool pause) {
  Running running(running_);
  if (!managed_) {
    co_return SystemCallError::kNotReady;
  }
  if (pause) {
    paused_ = true;
  }
  target_.clear();
  manager_.changed();
  auto left = co_await wireless_->leaveRequest().send();
  wake();
  co_return left.ok() ? SystemCallError::kSuccess : left.status();
}

// What a scan heard, one entry per network name, through its strongest access point, and one per
// access point that hides its name, strongest first.
struct Group {
  Station::Access strongest;
  uint16_t count = 0;
};

std::vector<Group> grouped(const std::vector<Station::Access> &accesses) {
  std::vector<Group> groups;
  for (const auto &access : accesses) {
    auto found = access.ssid.empty()
                     ? groups.end()
                     : std::find_if(groups.begin(), groups.end(), [&](const auto &group) {
                         return group.strongest.ssid == access.ssid;
                       });
    if (found == groups.end()) {
      groups.push_back({access, 1});
      continue;
    }
    ++found->count;
    if (access.signal > found->strongest.signal) {
      found->strongest = access;
    }
  }
  std::stable_sort(groups.begin(), groups.end(), [](const auto &one, const auto &other) {
    return one.strongest.signal > other.strongest.signal;
  });
  return groups;
}

// The pairwise master key for a WPA2 passphrase: PBKDF2-SHA1 of it with the network name, 4096
// rounds, or the key itself given as 64 hexadecimal digits.
bool keyOf(const std::string &passphrase, const Ssid &ssid, std::array<uint8_t, 32> &pmk) {
  if (passphrase.size() == 64) {
    return parseKey(passphrase, pmk);
  }
  if (passphrase.size() < 8 || passphrase.size() > 63 ||
      std::any_of(passphrase.begin(), passphrase.end(),
                  [](char c) { return c < 0x20 || c > 0x7e; })) {
    return false;
  }
  return PKCS5_PBKDF2_HMAC_SHA1(passphrase.data(), static_cast<int>(passphrase.size()), ssid.data(),
                                static_cast<int>(ssid.size()), 4096, static_cast<int>(pmk.size()),
                                pmk.data()) == 1;
}

// What the bar says for why a radio is not joined.
std::string failureText(::Wireless::Failure failure, uint16_t reason) {
  switch (failure) {
  case ::Wireless::Failure::NONE:
    return {};
  case ::Wireless::Failure::NOT_FOUND:
    return "Network not found";
  case ::Wireless::Failure::REJECTED:
    return "Access point refused the connection (" + std::to_string(reason) + ")";
  case ::Wireless::Failure::NO_ANSWER:
    return "Access point stopped answering";
  case ::Wireless::Failure::WRONG_KEY:
    return "Incorrect password";
  case ::Wireless::Failure::DEAUTHENTICATED:
    return "Access point disconnected Wi-Fi (" + std::to_string(reason) + ")";
  case ::Wireless::Failure::LOST:
    return "Lost the access point";
  }
  return "Could not connect";
}

// What the bar says for a command the service refused.
std::string refusalText(SystemCallError error) {
  return error == SystemCallError::kNotReady   ? "Wi-Fi is unavailable"
         : error == SystemCallError::kNotFound ? "Radio or saved network not found"
         : error == SystemCallError::kInvalid  ? "Check the network name and password"
                                               : "Could not change Wi-Fi";
}

// The bar's Wi-Fi (item.h): follows the radios and known networks, scans when the menu opens, and
// does what is chosen with the selected radio. See drivers/wireless.md#the-bar-item.
class WirelessItem : public bar::Actions {
public:
  explicit WirelessItem(Manager &manager)
      : manager_(manager), publisher_(manager.executor(), *this) {}

  void connect(base::Channel client) {
    publisher_.connect(std::move(client));
    if (!following_) {
      following_ = true;
      manager_.executor().spawn(follow());
    }
  }

  void opened(std::string menu) override {
    if (menu == Picker::kNetworks) {
      manager_.executor().spawn(scan());
    }
  }

  base::Async<bar::Form> activate(std::string entry) override {
    auto &picker = picker_;
    auto numbered = [&](std::string_view prefix, size_t count) -> std::optional<size_t> {
      if (!entry.starts_with(prefix)) {
        return std::nullopt;
      }
      auto index = std::strtoul(entry.c_str() + prefix.size(), nullptr, 10);
      return index < count ? std::optional<size_t>(index) : std::nullopt;
    };
    if (entry == "toggle-wifi") {
      begin();
      if (!manager_.setOff(!picker.off)) {
        picker.message = "Could not change Wi-Fi";
      }
      end();
      if (picker.available()) {
        manager_.executor().spawn(scan());
      }
    } else if (entry == "rescan") {
      manager_.executor().spawn(scan());
    } else if (entry.starts_with("radio-")) {
      picker.selected = entry.substr(6);
      picker.networks.clear();
      picker.scanned = false;
      manager_.executor().spawn(scan());
    } else if (auto index = numbered("network-", picker.networks.size())) {
      auto network = picker.networks[*index];
      if (picker.remembered(network)) {
        co_await joinKnown(network.ssid);
      } else if (network.security == Picker::kOpen) {
        co_await join(network, {});
      } else {
        picker.joining = std::move(network);
        co_return picker.joinForm();
      }
    } else if (auto index = numbered("saved-", picker.known.size())) {
      co_await joinKnown(picker.known[*index].ssid);
    } else if (auto index = numbered("forget-", picker.known.size())) {
      begin();
      if (!co_await manager_.forget(picker.known[*index].ssid)) {
        picker.message = "Saved network not found";
      }
      end();
    } else if (entry == "other-network") {
      co_return picker.otherForm();
    } else if (entry == "disconnect") {
      begin();
      if (auto *station = manager_.find(picker.selected)) {
        auto status = co_await station->leaveNow(true);
        if (status != SystemCallError::kSuccess) {
          picker.message = refusalText(status);
        }
      }
      end();
    }
    co_return bar::Form{};
  }

  // A dialog's Connect: the network it names, joined with the password, unless it is open. A
  // failure keeps the dialog open saying why, with what was typed but the password.
  base::Async<bar::Form> submit(std::string form, std::vector<bar::Value> values) override {
    auto text = [&](std::string_view identifier) {
      const auto *value = bar::valueOf(values, identifier);
      return value ? value->text : std::string();
    };
    auto checked = [&](std::string_view identifier) {
      const auto *value = bar::valueOf(values, identifier);
      return value && value->check;
    };
    auto password = text("password");
    for (auto &value : values) {
      std::fill(value.text.begin(), value.text.end(), '\0');
    }
    bar::Form answer;
    if (form == Picker::kJoin) {
      std::string failure = "Wi-Fi is busy";
      if (!picker_.busy) {
        failure = Picker::validKey(password) ? co_await join(picker_.joining, password)
                                             : refusalText(SystemCallError::kInvalid);
      }
      if (!failure.empty()) {
        answer = picker_.joinForm(failure);
      }
    } else if (form == Picker::kOther) {
      auto name = text("network-name");
      auto open = checked("open-network");
      auto hidden = checked("hidden-network");
      Picker::Network network{Ssid(name.begin(), name.end()), open ? Picker::kOpen : Picker::kWpa2,
                              0, hidden};
      std::string failure = "Wi-Fi is busy";
      if (!picker_.busy) {
        auto valid = !name.empty() && name.size() <= 32 && (open || Picker::validKey(password));
        failure = valid ? co_await join(network, open ? std::string() : password)
                        : refusalText(SystemCallError::kInvalid);
      }
      if (!failure.empty()) {
        answer = picker_.otherForm(name, open, hidden, failure);
      }
    }
    std::fill(password.begin(), password.end(), '\0');
    co_return answer;
  }

private:
  // Shows what the service reports, keeping the scan unless the radio it heard changed or cannot
  // be used.
  void read() {
    auto &picker = picker_;
    auto previous = picker.selected;
    picker.off = manager_.off();
    picker.radios.clear();
    for (auto *station : manager_.radios()) {
      Picker::Radio radio;
      radio.name = station->name();
      radio.managed = station->managed();
      radio.paused = station->paused();
      if (radio.managed) {
        const auto &status = station->status();
        radio.ssid = status.ssid;
        radio.off = status.radioOff;
        radio.state = status.state == ::Wireless::State::JOINED    ? Picker::State::Joined
                      : status.state == ::Wireless::State::JOINING ? Picker::State::Joining
                                                                   : Picker::State::Idle;
        radio.failure = failureText(status.failure, status.reason);
        radio.signal = status.signal;
        radio.channel = status.channel.number;
        radio.bitsPerSecond = status.bitsPerSecond;
      }
      picker.radios.push_back(std::move(radio));
    }
    picker.reconcile();
    picker.known.clear();
    for (const auto &network : manager_.settings().networks()) {
      picker.known.push_back(
          {network.ssid, static_cast<uint8_t>(network.security), 0, network.hidden});
    }
    if (previous != picker.selected || !picker.available()) {
      picker.networks.clear();
      picker.scanned = false;
    }
    publisher_.publish(picker.state());
  }

  base::Task follow() {
    for (;;) {
      auto seen = manager_.generation();
      read();
      while (seen == manager_.generation()) {
        co_await manager_.changes();
      }
    }
  }

  // Measures each managed radio's signal and rate afresh, which status changes leave alone, then
  // lists what the selected radio hears.
  base::Task scan() {
    auto &picker = picker_;
    if (picker.scanning || picker.busy) {
      co_return;
    }
    picker.scanning = true;
    picker.message.clear();
    publisher_.publish(picker.state());
    // By name, since a radio withdrawn while another measures leaves the list.
    std::vector<std::string> names;
    for (auto *station : manager_.radios()) {
      names.push_back(station->name());
    }
    for (const auto &name : names) {
      for (auto *station : manager_.radios()) {
        if (station->name() == name && station->managed()) {
          co_await station->measure();
          break;
        }
      }
    }
    read();
    if (picker.available()) {
      auto radio = picker.selected;
      Station::Scanned heard{SystemCallError::kNotFound, {}};
      if (auto *station = manager_.find(radio)) {
        heard = co_await station->listen({});
      }
      if (radio == picker.selected && picker.available()) {
        picker.networks.clear();
        picker.scanned = heard.status == SystemCallError::kSuccess;
        if (picker.scanned) {
          for (const auto &group : grouped(heard.accesses)) {
            const auto &access = group.strongest;
            picker.networks.push_back({access.ssid, access.security, access.signal, false});
          }
        } else {
          picker.message = "Could not scan for networks";
        }
      }
    }
    picker.scanning = false;
    publisher_.publish(picker.state());
  }

  // A command holds the picker busy, which disables the rest, and what it leaves to say is the
  // message.
  void begin() {
    picker_.busy = true;
    picker_.message.clear();
    publisher_.publish(picker_.state());
  }

  void end() {
    picker_.busy = false;
    read();
  }

  // Joins with the selected radio; what failed, or empty once joined.
  base::Async<std::string> join(Picker::Network network, std::string passphrase) {
    begin();
    KnownNetwork joining;
    joining.ssid = network.ssid;
    joining.hidden = network.hidden;
    joining.security =
        network.security == Picker::kOpen ? Security::kOpen : Security::kWpa2Personal;
    auto valid =
        !joining.ssid.empty() && joining.ssid.size() <= 32 &&
        (joining.security == Security::kOpen ? passphrase.empty()
                                             : keyOf(passphrase, joining.ssid, joining.pmk));
    std::fill(passphrase.begin(), passphrase.end(), '\0');
    std::string failure;
    auto *station = manager_.find(picker_.selected);
    if (!valid) {
      failure = refusalText(SystemCallError::kInvalid);
    } else if (!station) {
      failure = refusalText(SystemCallError::kNotFound);
    } else {
      auto joined = co_await manager_.join(*station, std::move(joining));
      failure = joined.status != SystemCallError::kSuccess
                    ? refusalText(joined.status)
                    : failureText(joined.failure, joined.reason);
    }
    picker_.message = failure;
    end();
    co_return failure;
  }

  base::Async<std::string> joinKnown(Ssid ssid) {
    begin();
    auto known = manager_.settings().networks();
    auto found = std::find_if(known.begin(), known.end(),
                              [&](const auto &network) { return network.ssid == ssid; });
    auto *station = manager_.find(picker_.selected);
    std::string failure;
    if (!station || found == known.end()) {
      failure = refusalText(SystemCallError::kNotFound);
    } else {
      auto joined = co_await manager_.join(*station, *found);
      failure = joined.status != SystemCallError::kSuccess
                    ? refusalText(joined.status)
                    : failureText(joined.failure, joined.reason);
    }
    picker_.message = failure;
    end();
    co_return failure;
  }

  Manager &manager_;
  Picker picker_;
  bar::Publisher publisher_;
  bool following_ = false;
};

// One caller's connection.
class NetworksService : public rpc::WirelessNetworks::Service {
public:
  explicit NetworksService(Manager &manager) : manager_(manager) {}

  base::rpc::Handled status(StatusContext context) override {
    auto since = context.params().getSince();
    if (since == manager_.generation() && !ended) {
      if (waiting_) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
      waiting_ = true;
      while (!ended && since == manager_.generation()) {
        co_await manager_.changes();
      }
      waiting_ = false;
    }
    if (ended) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (since == 0) {
      // By name, since a radio withdrawn while another measures leaves the list.
      std::vector<std::string> names;
      for (auto *station : manager_.radios()) {
        names.push_back(station->name());
      }
      for (const auto &name : names) {
        for (auto *station : manager_.radios()) {
          if (station->name() == name && station->managed()) {
            co_await station->measure();
            break;
          }
        }
      }
      if (ended) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }
    }

    auto results = context.results();
    results.setGeneration(manager_.generation());
    results.setOff(manager_.off());
    auto radios = manager_.radios();
    auto list = results.initRadios(static_cast<unsigned>(radios.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      const auto &station = *radios[index];
      auto entry = list[index];
      entry.setName(station.name());
      auto address = entry.initAddress(6);
      std::memcpy(address.begin(), station.address(), 6);
      entry.setManaged(station.managed());
      entry.setPaused(station.paused());
      if (!station.managed()) {
        continue;
      }
      const auto &status = station.status();
      entry.setState(status.state);
      entry.setSsid(dataOf(status.ssid));
      entry.setBssid(capnp::Data::Reader(status.bssid.data(), status.bssid.size()));
      auto channel = entry.initChannel();
      channel.setNumber(status.channel.number);
      channel.setFrequency(status.channel.frequency);
      channel.setBand(status.channel.band);
      channel.setPassive(status.channel.passive);
      entry.setSignal(status.signal);
      entry.setBitsPerSecond(status.bitsPerSecond);
      auto rate = entry.initRate();
      rate.setStandard(status.rate.standard);
      rate.setMcs(status.rate.mcs);
      rate.setStreams(status.rate.streams);
      rate.setWidth(status.rate.width);
      rate.setShortGuard(status.rate.shortGuard);
      rate.setTransmitAggregation(status.rate.transmitAggregation);
      rate.setReceiveAggregation(status.rate.receiveAggregation);
      entry.setFailure(status.failure);
      entry.setReason(status.reason);
      entry.setRadioOff(status.radioOff);
      auto received = entry.initReceived();
      received.setFrames(status.received.frames);
      received.setDropped(status.received.dropped);
      received.setUndecryptable(status.received.undecryptable);
      received.setReplayed(status.received.replayed);
      received.setUnprotected(status.received.unprotected);
      received.setUnauthorized(status.received.unauthorized);
      received.setKeyMessages(status.received.keyMessages);
      received.setKeyRefused(status.received.keyRefused);
      received.setErrors(status.received.errors);
      received.setDuplicates(status.received.duplicates);
      received.setLate(status.received.late);
      auto sent = entry.initSent();
      sent.setFrames(status.sent.frames);
      sent.setDropped(status.sent.dropped);
      sent.setErrors(status.sent.errors);
      sent.setAggregated(status.sent.aggregated);
      sent.setAcknowledged(status.sent.acknowledged);
      sent.setAggregates(status.sent.aggregates);
      sent.setFinished(status.sent.finished);
      sent.setMicroseconds(status.sent.microseconds);
      sent.setLongestMicroseconds(status.sent.longestMicroseconds);
    }

    auto networks = manager_.settings().networks();
    auto known = results.initKnown(static_cast<unsigned>(networks.size()));
    for (unsigned index = 0; index < known.size(); ++index) {
      known[index].setSsid(dataOf(networks[index].ssid));
      known[index].setSecurity(static_cast<::Wireless::Security>(networks[index].security));
      known[index].setHidden(networks[index].hidden);
      known[index].setAutoJoin(networks[index].autoJoin);
    }
    context.reply();
  }

  base::rpc::Handled scan(ScanContext context) override {
    auto *station = manager_.find(context.params().getRadio());
    auto probe = ssidOf(context.params().getSsid());
    if (!station) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (probe.size() > 32) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    if (!station->managed() || manager_.off()) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    auto scanned = co_await station->listen(probe);
    if (scanned.status != SystemCallError::kSuccess) {
      context.fail(scanned.status);
      co_return;
    }

    auto groups = grouped(scanned.accesses);

    auto known = manager_.settings().networks();
    auto networks = context.results().initNetworks(static_cast<unsigned>(groups.size()));
    for (unsigned index = 0; index < networks.size(); ++index) {
      const auto &access = groups[index].strongest;
      auto entry = networks[index];
      entry.setSsid(dataOf(access.ssid));
      entry.setSecurity(static_cast<::Wireless::Security>(access.security));
      entry.setSignal(access.signal);
      auto channel = entry.initChannel();
      channel.setNumber(access.channel);
      channel.setFrequency(access.frequency);
      channel.setBand(access.band);
      entry.setBitsPerSecond(access.bitsPerSecond);
      entry.setAccessPoints(groups[index].count);
      entry.setKnown(!access.ssid.empty() &&
                     std::any_of(known.begin(), known.end(),
                                 [&](const auto &network) { return network.ssid == access.ssid; }));
    }
    context.reply();
  }

  base::rpc::Handled join(JoinContext context) override {
    auto parameters = context.params();
    auto *station = manager_.find(parameters.getRadio());
    if (!station) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    KnownNetwork network;
    network.ssid = ssidOf(parameters.getSsid());
    network.hidden = parameters.getHidden();
    std::string passphrase = parameters.getPassphrase();
    auto valid = !network.ssid.empty() && network.ssid.size() <= 32;
    if (parameters.getSecurity() == ::Wireless::Security::OPEN) {
      network.security = Security::kOpen;
      valid &= passphrase.empty();
    } else if (parameters.getSecurity() == ::Wireless::Security::WPA2_PERSONAL) {
      network.security = Security::kWpa2Personal;
      valid &= keyOf(passphrase, network.ssid, network.pmk);
    } else {
      valid = false;
    }
    std::fill(passphrase.begin(), passphrase.end(), '\0');
    if (!valid) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    auto joined = co_await manager_.join(*station, std::move(network));
    if (joined.status != SystemCallError::kSuccess) {
      context.fail(joined.status);
      co_return;
    }
    context.results().setFailure(joined.failure);
    context.results().setReason(joined.reason);
    context.reply();
  }

  base::rpc::Handled joinKnown(JoinKnownContext context) override {
    auto *station = manager_.find(context.params().getRadio());
    auto ssid = ssidOf(context.params().getSsid());
    auto known = manager_.settings().networks();
    auto found = std::find_if(known.begin(), known.end(),
                              [&](const auto &network) { return network.ssid == ssid; });
    if (!station || found == known.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto joined = co_await manager_.join(*station, *found);
    if (joined.status != SystemCallError::kSuccess) {
      context.fail(joined.status);
      co_return;
    }
    context.results().setFailure(joined.failure);
    context.results().setReason(joined.reason);
    context.reply();
  }

  base::rpc::Handled leave(LeaveContext context) override {
    auto *station = manager_.find(context.params().getRadio());
    if (!station) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto status = co_await station->leaveNow(true);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
  }

  base::rpc::Handled forget(ForgetContext context) override {
    if (!co_await manager_.forget(ssidOf(context.params().getSsid()))) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
  }

  base::rpc::Handled setOff(SetOffContext context) override {
    if (!manager_.setOff(context.params().getOff())) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
  }

  static void disconnected(void *state) {
    auto &service = *static_cast<NetworksService *>(state);
    service.ended = true;
    service.manager_.changes().notify();
  }

  bool ended = false;

private:
  Manager &manager_;
  bool waiting_ = false;
};
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(Manager &manager, WirelessItem &item) : manager_(manager), item_(item) {}

  base::rpc::Handled connect(ConnectContext context) override {
    if (context.params().getService() == "bar.wireless") {
      item_.connect(context.paramHandles.client.take());
      context.reply();
      co_return;
    }
    // Callers that have gone, with no call still being answered.
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle();
    });

    auto caller = std::make_unique<Caller>(manager_);
    caller->server = std::make_unique<rpc::WirelessNetworks::Server>(
        manager_.executor(), context.paramHandles.client.take(), caller->service);
    caller->server->onEnded(NetworksService::disconnected, &caller->service);
    caller->server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

private:
  struct Caller {
    explicit Caller(Manager &manager) : service(manager) {}
    NetworksService service;
    std::unique_ptr<rpc::WirelessNetworks::Server> server;
  };

  Manager &manager_;
  WirelessItem &item_;
  std::vector<std::unique_ptr<Caller>> callers_;
};
} // namespace
} // namespace desktop::wireless_service

int main(int, char *[], char *[]) {
  using namespace desktop;

  auto provider = base::providerChannel();
  if (!provider.isValid()) {
    base::logWarning("Not started as a service.");
    return 1;
  }

  base::Executor executor;
  if (!executor.valid()) {
    base::logWarning("Could not create an executor.");
    return 1;
  }

  try {
    wireless_service::Manager manager(executor);
    wireless_service::WirelessItem item(manager);
    wireless_service::ProviderImplementation provided(manager, item);
    rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();
    executor.spawn(manager.follow());
    executor.spawn(manager.followFirmware());
    executor.run();
  } catch (const std::exception &thrown) {
    base::logError("The wireless service stopped: %s.", thrown.what());
    return 1;
  }

  base::logError("Executor returned unexpectedly.");
  return 1;
}
