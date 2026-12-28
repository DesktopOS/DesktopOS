/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth service
 *   Desktop Bluetooth Service
 **********************************************************/
#include "item.h"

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
#include <bluetooth.capnp.h>
#include <bluetooth.rpc.h>
#include <bluetoothdevices.capnp.h>
#include <bluetoothdevices.rpc.h>
#include <bluetoothpasskeys.capnp.h>
#include <bluetoothpasskeys.rpc.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <functional>
#include <keys.capnp.h>
#include <keys.rpc.h>
#include <map>
#include <memory>
#include <optional>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <policy.capnp.h>
#include <policy.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <set>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <tuple>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>

// The devices each Bluetooth controller pairs with, kept across boots: the policy over the
// controllers' Bluetooth interfaces. Controllers are found by following the bluetooth class. A
// bond's keys are the key agent's, under keys:bluetooth, and the devices, and whether Bluetooth is
// off, the system.bluetooth settings. A pairing's passkey is shown on the Policy service's pairing
// sheet, under policy:bluetooth. It publishes Bluetooth on the bar as `bar.bluetooth` (item.h), and
// the advertisements of phones offering passkeys as `bluetooth.passkeys`.
// See drivers/bluetooth.md#mechanism-in-the-driver-policy-in-a-bluetooth-service.
namespace desktop::bluetooth_service {
namespace {
// Scans are bounded, as the driver bounds them.
constexpr uint32_t kLongestScan = 60 * 1000;

// The HID service's UUID, which HID devices advertise.
constexpr uint16_t kHidService = 0x1812;

// The service UUIDs a phone advertises its hybrid transport's data for: FIDO's, and Google's, which
// some phones use (drivers/bluetooth.md#passkeys-from-a-phone).
constexpr uint16_t kFidoHybrid = 0xfff9;
constexpr uint16_t kGoogleHybrid = 0xfde2;

using Bytes = std::vector<uint8_t>;
using ControllerAddress = std::array<uint8_t, 6>;

// A peer's address: six bytes, most significant first, and whether it is random.
struct Address {
  std::array<uint8_t, 6> bytes{};
  bool random = false;

  bool operator==(const Address &) const = default;
};

std::optional<Address> addressOf(::BluetoothAddress::Reader address) {
  auto bytes = address.getBytes();
  if (bytes.size() != 6) {
    return std::nullopt;
  }
  Address result;
  std::copy(bytes.begin(), bytes.end(), result.bytes.begin());
  result.random = address.getType() == ::BluetoothAddressType::RANDOM;
  return result;
}

void fill(::BluetoothAddress::Builder into, const std::array<uint8_t, 6> &bytes, bool random) {
  into.setBytes(capnp::Data::Reader(bytes.data(), bytes.size()));
  into.setType(random ? ::BluetoothAddressType::RANDOM : ::BluetoothAddressType::PUBLIC);
}

// As the settings write an address: lowercase hexadecimal separated by colons.
std::string text(const std::array<uint8_t, 6> &bytes) {
  char written[18];
  snprintf(written, sizeof(written), "%02x:%02x:%02x:%02x:%02x:%02x", bytes[0], bytes[1], bytes[2],
           bytes[3], bytes[4], bytes[5]);
  return written;
}

std::optional<std::array<uint8_t, 6>> parse(std::string_view written) {
  if (written.size() != 17) {
    return std::nullopt;
  }
  std::array<uint8_t, 6> bytes{};
  for (size_t i = 0; i < bytes.size(); ++i) {
    const char *at = written.data() + i * 3;
    if (i && at[-1] != ':') {
      return std::nullopt;
    }
    unsigned value = 0;
    auto [end, error] = std::from_chars(at, at + 2, value, 16);
    if ((error != std::errc()) || (end != at + 2)) {
      return std::nullopt;
    }
    bytes[i] = static_cast<uint8_t>(value);
  }
  return bytes;
}

// How the key agent names a bond's peer: its type, then its address.
Bytes peerKey(const Address &address) {
  Bytes key{static_cast<uint8_t>(address.random ? 1 : 0)};
  key.insert(key.end(), address.bytes.begin(), address.bytes.end());
  return key;
}

// A bond as the key agent keeps it: the driver's BluetoothBond, as one message.
Bytes serialize(::BluetoothBond::Reader bond) {
  capnp::MallocMessageBuilder message;
  message.setRoot(bond);
  auto words = capnp::messageToFlatArray(message);
  auto bytes = words.asBytes();
  return Bytes(bytes.begin(), bytes.end());
}

// Reads a kept bond back, calling `use` with it; false for bytes that are not one.
bool withBond(const Bytes &kept, const std::function<void(::BluetoothBond::Reader)> &use) {
  if (kept.empty() || (kept.size() % sizeof(capnp::word))) {
    return false;
  }
  std::vector<capnp::word> words(kept.size() / sizeof(capnp::word));
  std::memcpy(words.data(), kept.data(), kept.size());
  try {
    capnp::FlatArrayMessageReader reader(kj::arrayPtr(words.data(), words.size()));
    use(reader.getRoot<::BluetoothBond>());
    return true;
  } catch (const std::exception &thrown) {
    base::logWarning("A kept Bluetooth bond could not be read: %s.", thrown.what());
    return false;
  }
}

// A device the settings list.
struct Paired {
  Address address;
  ControllerAddress controller{};
  std::string name;
  bool autoConnect = true;
};

// The system.bluetooth settings: the devices paired with, and whether Bluetooth is off. The
// service writes the devices it pairs with and forgets, and follows the file for anyone else's
// changes. A device's keys are the key agent's.
class Settings {
public:
  Settings(base::Executor &executor, std::function<void()> changed) {
    settings::Diagnostic error;
    store_ = settings::domain::open({}, "system.bluetooth", error);
    if (!store_ || !error.message.empty()) {
      base::logWarning("The Bluetooth settings could not be read: %s.", error.format().c_str());
    }
    if (store_) {
      store_->subscribe("",
                        [changed = std::move(changed)](std::string_view, const settings::Value *,
                                                       const settings::Value *) { changed(); });
      watcher_ = std::make_unique<settings::Watcher>(
          executor, *store_, settings::Roots{}, "system.bluetooth",
          [](const settings::Diagnostic &error) {
            base::logWarning("The Bluetooth settings were not applied: %s.",
                             error.format().c_str());
          });
    }
  }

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
      base::logWarning("Whether Bluetooth is off could not be saved: %s.", error.format().c_str());
      return false;
    }
    return true;
  }

  std::vector<Paired> devices() const {
    std::vector<Paired> paired;
    for (const auto &entry : entries()) {
      if (auto device = read(entry)) {
        paired.push_back(std::move(*device));
      }
    }
    return paired;
  }

  // Adds the device, or names the entry for its address and controller anew, keeping whether it
  // connects automatically, and saves if that changed anything.
  bool remember(const Paired &device) {
    auto list = entries();
    auto found = std::find_if(list.begin(), list.end(), [&](const settings::Value &entry) {
      auto held = read(entry);
      return held && (held->address == device.address) && (held->controller == device.controller);
    });
    settings::Value::Object entry;
    entry.emplace_back("address", settings::Value(text(device.address.bytes)));
    if (device.address.random) {
      entry.emplace_back("random", settings::Value(true));
    }
    entry.emplace_back("controller", settings::Value(text(device.controller)));
    if (!device.name.empty()) {
      entry.emplace_back("name", settings::Value(device.name));
    }
    if (found != list.end()) {
      if (auto held = read(*found); held && (held->name == device.name)) {
        return true;
      }
      if (const auto *autoConnect = found->find("autoConnect")) {
        entry.emplace_back("autoConnect", *autoConnect);
      }
      *found = settings::Value(std::move(entry));
    } else {
      list.emplace_back(std::move(entry));
    }
    return save(std::move(list));
  }

  // Removes every entry for the address and saves. False if there was none, or it could not be
  // saved.
  bool forget(const Address &address) {
    auto list = entries();
    auto removed = std::erase_if(list, [&](const settings::Value &entry) {
      auto held = read(entry);
      return held && (held->address == address);
    });
    return removed && save(std::move(list));
  }

private:
  static std::optional<Paired> read(const settings::Value &entry) {
    if (!entry.isObject()) {
      return std::nullopt;
    }
    const auto *address = entry.find("address");
    const auto *controller = entry.find("controller");
    if (!address || !address->isString() || !controller || !controller->isString()) {
      return std::nullopt;
    }
    auto bytes = parse(address->asString());
    auto controllerBytes = parse(controller->asString());
    if (!bytes || !controllerBytes) {
      return std::nullopt;
    }
    Paired device;
    device.address.bytes = *bytes;
    device.controller = *controllerBytes;
    if (const auto *random = entry.find("random"); random && random->isBoolean()) {
      device.address.random = random->asBoolean();
    }
    if (const auto *name = entry.find("name"); name && name->isString()) {
      device.name = name->asString();
    }
    if (const auto *autoConnect = entry.find("autoConnect");
        autoConnect && autoConnect->isBoolean()) {
      device.autoConnect = autoConnect->asBoolean();
    }
    return device;
  }

  settings::Value::Array entries() const {
    const auto *list = store_ ? store_->get("devices") : nullptr;
    return list && list->isArray() ? list->asArray() : settings::Value::Array{};
  }

  bool save(settings::Value::Array list) {
    if (!store_) {
      return false;
    }
    settings::Diagnostic error;
    if (!store_->set("devices", settings::Value(std::move(list)), error) || !store_->save(error)) {
      base::logWarning("The paired devices could not be saved: %s.", error.format().c_str());
      return false;
    }
    return true;
  }

  std::unique_ptr<settings::Store> store_;
  std::unique_ptr<settings::Watcher> watcher_;
};

class Manager;

// A pairing waiting for the person, as the controller's `prompts` gives it.
struct Prompt {
  Address address;
  std::string name;
  uint32_t passkey = 0;
  bool compare = false;

  bool operator==(const Prompt &) const = default;
};

// The Policy service's pairing sheet for one prompt, over a connection of its own, the one
// endPairing closes the sheet through. Held by the task asking and while the prompt waits.
struct PromptSheet {
  explicit PromptSheet(Prompt prompt) : prompt(std::move(prompt)) {}

  Prompt prompt;
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Policy::Client> policy;

  // The pairing ended, so the sheet is closed and its answer is not given.
  bool ended = false;
};

// One controller the service found: its Bluetooth interface, and what it last said of itself and
// its devices.
class Adapter {
public:
  struct Device {
    Address address;
    std::string name;
    bool connected = false;
    std::string device;
    int battery = -1;
    bool audio = false;
  };

  Adapter(Manager &manager, std::string name, base::Channel channel);

  // Turns the controller as Bluetooth is, handing it its bonds when on, then follows its devices,
  // keeping each bond it makes, until its channel closes.
  static base::Task run(std::shared_ptr<Adapter> self);

  // Follows its pairings waiting for the person, showing each on a pairing sheet, answering it with
  // what the person chose, and closing the sheet once the pairing no longer waits, until its
  // channel closes.
  static base::Task prompt(std::shared_ptr<Adapter> self);

  // Follows the buttons pressed on its audio devices, until its channel closes.
  static base::Task buttons(std::shared_ptr<Adapter> self);

  // Turns it on or off. On, once it is up, it is given its bonds.
  base::Async<bool> power(bool on);

  // Hands it the bonds kept for it that it does not hold.
  base::Async<bool> restore();

  // Tells its audio devices whether something plays.
  static base::Task tell(std::shared_ptr<Adapter> self, bool playing);

  const std::string &name() const { return name_; }
  bool ended() const { return ended_; }
  bool up() const { return up_; }
  const std::optional<ControllerAddress> &address() const { return address_; }
  const std::vector<Device> &devices() const { return devices_; }
  rpc::Bluetooth::Client &client() { return client_; }

private:
  // Asks it what it is, which waits while it comes up, and notes whether it is up.
  base::Async<bool> describe();

  // Keeps every bond it holds that is not kept as it is.
  base::Async<bool> keepBonds();

  // Shows a prompt's sheet and gives the controller the person's answer.
  static base::Task ask(std::shared_ptr<Adapter> self, std::shared_ptr<PromptSheet> sheet);

  // Closes a prompt's sheet, as its pairing ended.
  static base::Task close(std::shared_ptr<PromptSheet> sheet);

  Manager &manager_;
  std::string name_;
  base::rpc::Client transport_;
  rpc::Bluetooth::Client client_;
  bool ended_ = false;
  bool up_ = false;
  std::optional<ControllerAddress> address_;
  std::vector<Device> devices_;

  // The sheets of the prompts waiting now.
  std::vector<std::shared_ptr<PromptSheet>> sheets_;
};

// What audio devices' buttons control: the players the compositor knows, and the volume of a device
// that keeps none itself. It also follows whether anything plays, which devices are told. Each
// service is opened when it is first needed, and again if it ends. See
// drivers/bluetooth.md#buttons-and-volume.
class Playback {
public:
  Playback(base::Executor &executor, std::function<void()> changed)
      : executor_(executor), changed_(std::move(changed)) {}

  bool playing() const { return playing_; }

  // Follows what plays, from the first audio device on.
  void follow() {
    if (!std::exchange(following_, true)) {
      executor_.spawn(run());
    }
  }

  base::Async<bool> press(::BluetoothButton button) {
    if ((button == ::BluetoothButton::VOLUME_UP) || (button == ::BluetoothButton::VOLUME_DOWN)) {
      auto opened = co_await base::openService(executor_, "audio");
      if (!opened.ok()) {
        co_return false;
      }
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Audio::kInterfaceId);
      rpc::Audio::Client audio(transport);
      transport.start();
      auto step = audio.stepMasterVolumeRequest();
      step.setUp(button == ::BluetoothButton::VOLUME_UP);
      auto stepped = (co_await step.send()).ok();
      transport.stop();
      co_return stepped;
    }
    auto opened = co_await base::openService(executor_, "windows");
    if (!opened.ok()) {
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::Compositor::kInterfaceId);
    rpc::Compositor::Client compositor(transport);
    transport.start();
    auto request = compositor.pressRemoteRequest();
    request.setButton(remoteOf(button));
    auto pressed = (co_await request.send()).ok();
    transport.stop();
    co_return pressed;
  }

private:
  static ::RemoteButton remoteOf(::BluetoothButton button) {
    switch (button) {
    case ::BluetoothButton::PLAY:
      return ::RemoteButton::PLAY;
    case ::BluetoothButton::PAUSE:
      return ::RemoteButton::PAUSE;
    case ::BluetoothButton::NEXT:
      return ::RemoteButton::NEXT;
    case ::BluetoothButton::PREVIOUS:
      return ::RemoteButton::PREVIOUS;
    default:
      return ::RemoteButton::STOP;
    }
  }

  base::Task run() {
    auto timer = base::Timer::create();
    for (;;) {
      auto opened = co_await base::openService(executor_, "windows");
      if (opened.ok()) {
        base::rpc::Client transport(executor_, opened.handles.service.take(),
                                    rpc::Compositor::kInterfaceId);
        rpc::Compositor::Client compositor(transport);
        transport.start();
        uint32_t generation = 0;
        for (;;) {
          auto request = compositor.playingRequest();
          request.setSince(generation);
          auto told = co_await request.send();
          if (!told.ok()) {
            break;
          }
          generation = told.results().getGeneration();
          if (std::exchange(playing_, told.results().getPlaying()) != playing_) {
            changed_();
          }
        }
        transport.stop();
      }
      timer.setAfter(kReopen);
      (void)co_await base::Awaitable(executor_, timer.handle());
    }
  }

  // How long after the compositor ended it is opened again.
  static constexpr auto kReopen = std::chrono::seconds(5);

  base::Executor &executor_;
  std::function<void()> changed_;
  bool following_ = false;
  bool playing_ = false;
};

// Every controller, the settings, the bonds the key agent keeps, and the generation callers follow.
class Manager {
public:
  explicit Manager(base::Executor &executor)
      : executor_(executor), settings_(executor, [this] { settingsChanged(); }),
        playback_(executor, [this] { playbackChanged(); }), changes_(executor),
        keepDone_(executor) {
    off_ = settings_.off();
    if (off_) {
      base::logInfo("Bluetooth is off.");
    }
  }

  base::Executor &executor() { return executor_; }
  Settings &settings() { return settings_; }
  Playback &playback() { return playback_; }
  bool off() const { return off_; }

  uint64_t generation() const { return generation_; }
  base::Waiters &changes() { return changes_; }
  void changed() {
    if (!++generation_) {
      ++generation_;
    }
    changes_.notify();
  }

  // Controllers in the order they were found, which is the order status lists them.
  std::vector<std::shared_ptr<Adapter>> adapters() const {
    std::vector<std::shared_ptr<Adapter>> found;
    for (const auto &adapter : adapters_) {
      if (!adapter->ended()) {
        found.push_back(adapter);
      }
    }
    return found;
  }

  // The controller named `name`, or the first for an empty name; null when there is none.
  std::shared_ptr<Adapter> find(const std::string &name) const {
    for (const auto &adapter : adapters()) {
      if (name.empty() || (adapter->name() == name)) {
        return adapter;
      }
    }
    return nullptr;
  }

  // The controller whose address is `address`, or null.
  std::shared_ptr<Adapter> holding(const ControllerAddress &address) const {
    for (const auto &adapter : adapters()) {
      if (adapter->address() == address) {
        return adapter;
      }
    }
    return nullptr;
  }

  // Reads the bonds the key agent keeps. They are read again whenever the settings change, which
  // includes the user volume holding the agent's store appearing after the service started.
  base::Async<bool> loadBonds() {
    auto opened = co_await base::openService(executor_, "keys");
    if (!opened.ok()) {
      base::logWarning("The key agent could not be reached for the Bluetooth bonds: %ld.",
                       static_cast<long>(opened.status()));
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Keys::kInterfaceId);
    rpc::Keys::Client keys(transport);
    transport.start();
    auto answered = co_await keys.bluetoothBondsRequest().send();
    transport.stop();
    if (!answered.ok()) {
      base::logWarning("The key agent did not give the Bluetooth bonds: %ld.",
                       static_cast<long>(answered.status()));
      co_return false;
    }
    kept_.clear();
    for (auto bond : answered.results().getBonds()) {
      kept_[{Bytes(bond.getController().begin(), bond.getController().end()),
             Bytes(bond.getPeer().begin(), bond.getPeer().end())}] =
          Bytes(bond.getBond().begin(), bond.getBond().end());
    }
    co_return true;
  }

  // Keeps a bond a controller holds: its keys in the key agent, unless kept as they are, and the
  // device in the settings. A device forgotten is not kept again until it is paired again, since a
  // controller's list of bonds read before it forgot one can arrive after. One keep runs at a time,
  // so a bond a pairing and the controller's devices both report is given the key agent once.
  base::Async<bool> keep(ControllerAddress controller, Bytes bond) {
    while (keeping_) {
      co_await keepDone_;
    }
    keeping_ = true;
    auto kept = co_await keepOne(controller, std::move(bond));
    keeping_ = false;
    keepDone_.notify();
    co_return kept;
  }

  // The bonds to hand a controller: those kept for it whose devices the settings list, and let
  // connect.
  std::vector<Bytes> bondsFor(const ControllerAddress &controller) const {
    std::vector<Bytes> bonds;
    Bytes controllerKey(controller.begin(), controller.end());
    for (const auto &device : settings_.devices()) {
      if ((device.controller != controller) || !device.autoConnect) {
        continue;
      }
      if (auto held = kept_.find({controllerKey, peerKey(device.address)}); held != kept_.end()) {
        bonds.push_back(held->second);
      }
    }
    return bonds;
  }

  // Pairs with a peer a scan heard through the controller, as Bluetooth.pair does, and keeps the
  // bond: its keys in the key agent and the device in the settings. Answers once the bond is kept,
  // with Bluetooth.pair's errors, or kUnexpected when the bond could not be kept.
  base::Async<SystemCallError> pair(std::shared_ptr<Adapter> adapter, Address address) {
    // The device may have been forgotten before.
    forgotten_.erase(peerKey(address));
    auto request = adapter->client().pairRequest();
    fill(request.initAddress(), address.bytes, address.random);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      co_return answered.status();
    }

    // Kept now rather than when the controller's devices next change, so the bond is kept by the
    // time this answers.
    auto bonds = co_await adapter->client().bondsRequest().send();
    bool kept = false;
    if (bonds.ok() && adapter->address()) {
      for (auto bond : bonds.results().getBonds()) {
        if (addressOf(bond.getAddress()) == address) {
          kept = co_await keep(*adapter->address(), serialize(bond));
        }
      }
    }
    if (!kept) {
      base::logWarning("The bond with %s could not be kept; it will not outlast %s.",
                       text(address.bytes).c_str(), adapter->name().c_str());
      co_return SystemCallError::kUnexpected;
    }
    changed();
    co_return SystemCallError::kSuccess;
  }

  // Connects to an audio device, or disconnects it, through the controller that holds it.
  base::Async<SystemCallError> link(Address address, bool on) {
    for (const auto &adapter : adapters()) {
      auto held = std::ranges::any_of(adapter->devices(), [&address](const auto &device) {
        return device.audio && (device.address == address);
      });
      if (!adapter->up() || !held) {
        continue;
      }
      if (on) {
        auto request = adapter->client().connectRequest();
        fill(request.initAddress(), address.bytes, address.random);
        co_return (co_await request.send()).status();
      }
      auto request = adapter->client().disconnectRequest();
      fill(request.initAddress(), address.bytes, address.random);
      co_return (co_await request.send()).status();
    }
    co_return SystemCallError::kNotFound;
  }

  // Forgets a device: its controller forgets it, and its keys and settings go. kNotFound if nothing
  // knows the address.
  base::Async<SystemCallError> forget(Address address) {
    forgotten_.insert(peerKey(address));
    bool known = false;
    std::vector<ControllerAddress> controllers;
    for (const auto &device : settings_.devices()) {
      if (device.address == address) {
        controllers.push_back(device.controller);
      }
    }
    auto peer = peerKey(address);
    for (const auto &[key, bond] : kept_) {
      if ((key.second == peer) && (key.first.size() == 6)) {
        ControllerAddress controller{};
        std::copy(key.first.begin(), key.first.end(), controller.begin());
        controllers.push_back(controller);
      }
    }

    for (const auto &adapter : adapters()) {
      if (!adapter->up()) {
        continue;
      }
      auto request = adapter->client().forgetRequest();
      fill(request.initAddress(), address.bytes, address.random);
      if ((co_await request.send()).ok()) {
        known = true;
      }
    }

    std::sort(controllers.begin(), controllers.end());
    controllers.erase(std::unique(controllers.begin(), controllers.end()), controllers.end());
    if (!controllers.empty()) {
      known = true;
      if (auto opened = co_await base::openService(executor_, "keys"); opened.ok()) {
        base::rpc::Client transport(executor_, opened.handles.service.take(),
                                    rpc::Keys::kInterfaceId);
        rpc::Keys::Client keys(transport);
        transport.start();
        for (const auto &controller : controllers) {
          auto request = keys.forgetBluetoothBondRequest();
          request.setController(capnp::Data::Reader(controller.data(), controller.size()));
          request.setPeer(capnp::Data::Reader(peer.data(), peer.size()));
          (void)co_await request.send();
          kept_.erase({Bytes(controller.begin(), controller.end()), peer});
        }
        transport.stop();
      }
    }
    settings_.forget(address);
    if (!known) {
      co_return SystemCallError::kNotFound;
    }
    base::logInfo("Forgot %s.", text(address.bytes).c_str());
    changed();
    co_return SystemCallError::kSuccess;
  }

  // Turns Bluetooth off or on, through the settings.
  bool setOff(bool off) {
    if (!settings_.setOff(off)) {
      return false;
    }
    settingsChanged();
    return true;
  }

  // Applies the settings: turns every controller as Bluetooth is, and hands each the bonds the
  // settings and key agent now hold. Only one runs at a time; a change while one runs makes it run
  // again.
  void settingsChanged() {
    auto off = settings_.off();
    if (off != off_) {
      off_ = off;
      base::logInfo("Bluetooth is %s.", off ? "off" : "on");
    }
    executor_.spawn(apply());
    changed();
  }

  // Tells every controller's audio devices whether something plays.
  void playbackChanged() {
    for (const auto &adapter : adapters()) {
      executor_.spawn(Adapter::tell(adapter, playback_.playing()));
    }
  }

  // Follows the bluetooth class, giving each controller an Adapter. Controllers withdrawn end
  // theirs, when their channels close.
  base::Task follow() {
    auto opened = co_await base::openService(executor_, "devices");
    if (!opened.ok()) {
      base::logError("The device registry could not be reached (%ld); no controller will be used.",
                     static_cast<long>(opened.status()));
      co_return;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::DeviceRegistry::kInterfaceId);
    rpc::DeviceRegistry::Client registry(transport);
    transport.start();

    uint64_t generation = 0;
    for (;;) {
      auto request = registry.watchRequest();
      request.setClass("bluetooth");
      request.setGeneration(generation);
      auto watched = co_await request.send();
      if (!watched.ok()) {
        base::logError("Watching Bluetooth controllers failed (%ld).",
                       static_cast<long>(watched.status()));
        co_return;
      }
      generation = watched.results().getGeneration();
      std::erase_if(adapters_, [](const auto &adapter) { return adapter->ended(); });

      for (auto name : watched.results().getDevices()) {
        auto known = std::any_of(adapters_.begin(), adapters_.end(), [&](const auto &adapter) {
          return adapter->name() == name.cStr();
        });
        if (known) {
          continue;
        }
        auto open = registry.openRequest();
        open.setName(name);
        auto device = co_await open.send();
        if (!device.ok()) {
          base::logWarning("%s could not be opened (%ld).", name.cStr(),
                           static_cast<long>(device.status()));
          continue;
        }
        auto adapter = std::make_shared<Adapter>(*this, name.cStr(), device.handles.device.take());
        adapters_.push_back(adapter);
        executor_.spawn(Adapter::run(adapter));
      }
      changed();
    }
  }

private:
  // A keep, run one at a time.
  base::Async<bool> keepOne(ControllerAddress controller, Bytes bond) {
    std::optional<Paired> paired;
    withBond(bond, [&](::BluetoothBond::Reader reader) {
      if (auto address = addressOf(reader.getAddress())) {
        paired = Paired{*address, controller, reader.getName().cStr(), true};
      }
    });
    if (!paired || forgotten_.contains(peerKey(paired->address))) {
      co_return false;
    }
    std::pair key{Bytes(controller.begin(), controller.end()), peerKey(paired->address)};
    if (auto held = kept_.find(key); (held == kept_.end()) || (held->second != bond)) {
      auto opened = co_await base::openService(executor_, "keys");
      if (!opened.ok()) {
        co_return false;
      }
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Keys::kInterfaceId);
      rpc::Keys::Client keys(transport);
      transport.start();
      auto request = keys.keepBluetoothBondRequest();
      request.setController(capnp::Data::Reader(key.first.data(), key.first.size()));
      request.setPeer(capnp::Data::Reader(key.second.data(), key.second.size()));
      request.setBond(capnp::Data::Reader(bond.data(), bond.size()));
      auto answered = co_await request.send();
      transport.stop();
      if (!answered.ok()) {
        base::logWarning("The key agent would not keep the bond with %s: %ld.",
                         text(paired->address.bytes).c_str(), static_cast<long>(answered.status()));
        co_return false;
      }
      kept_[key] = std::move(bond);
      base::logInfo("Kept the bond of %s (%s) with controller %s.", paired->name.c_str(),
                    text(paired->address.bytes).c_str(), text(controller).c_str());
    }
    co_return settings_.remember(*paired);
  }

  base::Task apply() {
    if (applying_) {
      applyAgain_ = true;
      co_return;
    }
    applying_ = true;
    do {
      applyAgain_ = false;
      (void)co_await loadBonds();
      for (const auto &adapter : adapters()) {
        (void)co_await adapter->power(!off_);
      }
    } while (applyAgain_);
    applying_ = false;
  }

  base::Executor &executor_;
  Settings settings_;
  Playback playback_;
  bool off_ = false;
  uint64_t generation_ = 1;
  base::Waiters changes_;
  std::vector<std::shared_ptr<Adapter>> adapters_;

  // The key agent's bonds, as last read or kept, by controller and peer, and the peers forgotten
  // since they were last paired.
  std::map<std::pair<Bytes, Bytes>, Bytes> kept_;
  std::set<Bytes> forgotten_;
  bool keeping_ = false;
  base::Waiters keepDone_;

  bool applying_ = false;
  bool applyAgain_ = false;
};

Adapter::Adapter(Manager &manager, std::string name, base::Channel channel)
    : manager_(manager), name_(std::move(name)),
      transport_(manager.executor(), std::move(channel), rpc::Bluetooth::kInterfaceId),
      client_(transport_) {
  transport_.start();
}

base::Async<bool> Adapter::describe() {
  auto described = co_await client_.describeRequest().send();
  up_ = described.ok();
  if (up_) {
    if (auto address = addressOf(described.results().getAddress())) {
      address_ = address->bytes;
    }
  }
  manager_.changed();
  co_return up_;
}

base::Async<bool> Adapter::power(bool on) {
  auto request = client_.setPoweredRequest();
  request.setOn(on);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    base::logWarning("%s could not be turned %s: %ld.", name_.c_str(), on ? "on" : "off",
                     static_cast<long>(answered.status()));
  }
  if (!(co_await describe())) {
    co_return !on;
  }
  co_return co_await restore();
}

base::Async<bool> Adapter::restore() {
  if (!up_ || !address_) {
    co_return false;
  }
  auto bonds = manager_.bondsFor(*address_);
  std::vector<const Bytes *> readable;
  for (const auto &bond : bonds) {
    if (withBond(bond, [](::BluetoothBond::Reader) {})) {
      readable.push_back(&bond);
    }
  }
  if (readable.empty()) {
    co_return true;
  }
  auto request = client_.restoreRequest();
  auto list = request.initBonds(static_cast<unsigned>(readable.size()));
  for (unsigned i = 0; i < readable.size(); ++i) {
    withBond(*readable[i], [&](::BluetoothBond::Reader bond) { list.setWithCaveats(i, bond); });
  }
  auto answered = co_await request.send();
  if (!answered.ok()) {
    base::logWarning("%s would not take back its bonds: %ld.", name_.c_str(),
                     static_cast<long>(answered.status()));
    co_return false;
  }
  co_return true;
}

base::Task Adapter::buttons(std::shared_ptr<Adapter> self) {
  uint64_t generation = 0;
  for (;;) {
    auto request = self->client_.buttonsRequest();
    request.setSince(generation);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      break;
    }
    generation = answered.results().getGeneration();
    for (auto button : answered.results().getButtons()) {
      if (!(co_await self->manager_.playback().press(button))) {
        base::logWarning("A button pressed on an audio device did nothing.");
      }
    }
  }
}

base::Task Adapter::tell(std::shared_ptr<Adapter> self, bool playing) {
  auto request = self->client_.setPlayingRequest();
  request.setPlaying(playing);
  (void)co_await request.send();
}

base::Async<bool> Adapter::keepBonds() {
  if (!address_) {
    co_return false;
  }
  auto answered = co_await client_.bondsRequest().send();
  if (!answered.ok()) {
    co_return false;
  }
  std::vector<Bytes> bonds;
  for (auto bond : answered.results().getBonds()) {
    bonds.push_back(serialize(bond));
  }
  bool kept = true;
  for (auto &bond : bonds) {
    kept = (co_await manager_.keep(*address_, std::move(bond))) && kept;
  }
  co_return kept;
}

base::Task Adapter::prompt(std::shared_ptr<Adapter> self) {
  uint64_t generation = 0;
  for (;;) {
    auto request = self->client_.promptsRequest();
    request.setSince(generation);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      break;
    }
    generation = answered.results().getGeneration();
    std::vector<Prompt> waiting;
    for (auto prompt : answered.results().getPrompts()) {
      if (auto address = addressOf(prompt.getAddress())) {
        waiting.push_back(
            {*address, prompt.getName().cStr(), prompt.getPasskey(), prompt.getCompare()});
      }
    }
    std::erase_if(self->sheets_, [&](const std::shared_ptr<PromptSheet> &sheet) {
      if (std::ranges::find(waiting, sheet->prompt) != waiting.end()) {
        return false;
      }
      self->manager_.executor().spawn(close(sheet));
      return true;
    });
    for (auto &prompt : waiting) {
      if (std::ranges::none_of(self->sheets_, [&](const std::shared_ptr<PromptSheet> &sheet) {
            return sheet->prompt == prompt;
          })) {
        auto sheet = std::make_shared<PromptSheet>(std::move(prompt));
        self->sheets_.push_back(sheet);
        self->manager_.executor().spawn(ask(self, sheet));
      }
    }
  }
  for (auto &sheet : std::exchange(self->sheets_, {})) {
    self->manager_.executor().spawn(close(sheet));
  }
}

base::Task Adapter::ask(std::shared_ptr<Adapter> self, std::shared_ptr<PromptSheet> sheet) {
  auto &executor = self->manager_.executor();
  const auto &prompt = sheet->prompt;
  auto device = prompt.name.empty() ? text(prompt.address.bytes) : prompt.name;
  auto accept = false;
  auto opened = co_await base::openService(executor, "policy");
  if (!opened.ok()) {
    base::logWarning("The Policy service could not be reached to pair with %s: %ld.",
                     device.c_str(), static_cast<long>(opened.status()));
  } else {
    sheet->transport = std::make_unique<base::rpc::Client>(executor, opened.handles.service.take(),
                                                           rpc::Policy::kInterfaceId);
    sheet->policy = std::make_unique<rpc::Policy::Client>(*sheet->transport);
    sheet->transport->start();
    if (sheet->ended) {
      sheet->transport->stop();
      co_return;
    }
    auto request = sheet->policy->pairDeviceRequest();
    request.setDevice(device.c_str());
    request.setPasskey(prompt.passkey);
    request.setCompare(prompt.compare);
    auto answered = co_await request.send();
    sheet->transport->stop();
    if (!answered.ok()) {
      base::logWarning("The pairing sheet for %s could not be shown: %ld.", device.c_str(),
                       static_cast<long>(answered.status()));
    } else {
      accept = answered.results().getPaired();
    }
  }
  // Once the pairing ended there is nothing to answer, and a passkey typed on the device needs no
  // answer but a refusal.
  if (sheet->ended || (accept && !prompt.compare)) {
    co_return;
  }
  auto request = self->client_.answerRequest();
  fill(request.initAddress(), prompt.address.bytes, prompt.address.random);
  request.setAccept(accept);
  (void)co_await request.send();
}

base::Task Adapter::close(std::shared_ptr<PromptSheet> sheet) {
  sheet->ended = true;
  if (!sheet->policy) {
    co_return;
  }
  (void)co_await sheet->policy->endPairingRequest().send();
}

base::Task Adapter::run(std::shared_ptr<Adapter> self) {
  self->manager_.executor().spawn(prompt(self));
  self->manager_.executor().spawn(buttons(self));
  self->manager_.executor().spawn(tell(self, self->manager_.playback().playing()));
  if (co_await self->describe()) {
    base::logInfo("Found %s, controller %s.", self->name_.c_str(), text(*self->address_).c_str());
  }
  (void)co_await self->manager_.loadBonds();
  (void)co_await self->power(!self->manager_.off());

  uint64_t generation = 0;
  for (;;) {
    auto request = self->client_.devicesRequest();
    request.setSince(generation);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      break;
    }
    generation = answered.results().getGeneration();
    self->devices_.clear();
    for (auto device : answered.results().getDevices()) {
      Device seen;
      if (auto address = addressOf(device.getAddress())) {
        seen.address = *address;
      }
      seen.name = device.getName().cStr();
      seen.connected = device.getConnected();
      seen.device = device.getDevice().cStr();
      seen.battery = device.getBattery();
      seen.audio = device.getAudio();
      if (seen.audio) {
        self->manager_.playback().follow();
      }
      self->devices_.push_back(std::move(seen));
    }
    (void)co_await self->keepBonds();
    self->manager_.changed();
  }
  self->ended_ = true;
  self->up_ = false;
  self->manager_.changed();
  base::logInfo("%s went away.", self->name_.c_str());
}

// One caller's connection.
class DevicesService : public rpc::BluetoothDevices::Service {
public:
  DevicesService(Manager &manager, bool remote) : manager_(manager), remote_(remote) {}

  base::rpc::Handled status(StatusContext context) override {
    auto since = context.params().getSince();
    while (since && (since == manager_.generation())) {
      co_await manager_.changes();
    }

    auto results = context.results();
    results.setGeneration(manager_.generation());
    results.setOff(manager_.off());
    auto adapters = manager_.adapters();
    auto controllers = results.initControllers(static_cast<unsigned>(adapters.size()));
    for (unsigned i = 0; i < adapters.size(); ++i) {
      controllers[i].setName(adapters[i]->name().c_str());
      controllers[i].setUp(adapters[i]->up());
      if (adapters[i]->address()) {
        fill(controllers[i].initAddress(), *adapters[i]->address(), false);
      }
    }

    auto paired = manager_.settings().devices();
    auto devices = results.initDevices(static_cast<unsigned>(paired.size()));
    for (unsigned i = 0; i < paired.size(); ++i) {
      const auto &device = paired[i];
      auto entry = devices[i];
      fill(entry.initAddress(), device.address.bytes, device.address.random);
      entry.setName(device.name.c_str());
      entry.setAutoConnect(device.autoConnect);
      if (auto adapter = manager_.holding(device.controller)) {
        entry.setController(adapter->name().c_str());
        for (const auto &seen : adapter->devices()) {
          if (seen.address == device.address) {
            entry.setConnected(seen.connected);
            entry.setDevice(seen.device.c_str());
            entry.setBattery(static_cast<int8_t>(seen.battery));
            entry.setAudio(seen.audio);
          }
        }
      }
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled scan(ScanContext context) override {
    auto adapter = manager_.find(context.params().getController().cStr());
    if (!adapter) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto request = adapter->client().scanRequest();
    request.setMilliseconds(std::min(context.params().getMilliseconds(), kLongestScan));
    auto answered = co_await request.send();
    if (!answered.ok()) {
      context.fail(answered.status());
      co_return;
    }
    context.results().setPeers(answered.results().getPeers());
    context.reply();
    co_return;
  }

  base::rpc::Handled pair(PairContext context) override {
    // The passkey is on the screen, for whoever is at the computer.
    if (remote_) {
      context.fail(SystemCallError::kRemote);
      co_return;
    }
    auto adapter = manager_.find(context.params().getController().cStr());
    if (!adapter) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto paired = addressOf(context.params().getAddress());
    if (!paired) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto status = co_await manager_.pair(adapter, *paired);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled forget(ForgetContext context) override {
    auto address = addressOf(context.params().getAddress());
    if (!address) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto forgotten = co_await manager_.forget(*address);
    if (forgotten != SystemCallError::kSuccess) {
      context.fail(forgotten);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled connect(ConnectContext context) override {
    auto address = addressOf(context.params().getAddress());
    auto error =
        address ? co_await manager_.link(*address, /*on=*/true) : SystemCallError::kInvalid;
    if (error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }
    context.reply();
  }

  base::rpc::Handled disconnect(DisconnectContext context) override {
    auto address = addressOf(context.params().getAddress());
    auto error =
        address ? co_await manager_.link(*address, /*on=*/false) : SystemCallError::kInvalid;
    if (error != SystemCallError::kSuccess) {
      context.fail(error);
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
    co_return;
  }

private:
  Manager &manager_;

  // Whether the caller belongs to a remote session.
  const bool remote_;
};

// One caller's connection to `bluetooth.passkeys`: whether Bluetooth is on, and the hybrid
// transport's advertisements, which is all it hears.
class PasskeysService : public rpc::BluetoothPasskeys::Service {
public:
  explicit PasskeysService(Manager &manager) : manager_(manager) {}

  base::rpc::Handled state(StateContext context) override {
    auto since = context.params().getSince();
    while (since && (since == manager_.generation())) {
      co_await manager_.changes();
    }
    auto adapters = manager_.adapters();
    auto results = context.results();
    results.setGeneration(manager_.generation());
    results.setPresent(!adapters.empty());
    results.setOn(!manager_.off() &&
                  std::ranges::any_of(adapters, [](const auto &adapter) { return adapter->up(); }));
    context.reply();
    co_return;
  }

  base::rpc::Handled advertisements(AdvertisementsContext context) override {
    std::shared_ptr<Adapter> adapter;
    for (const auto &found : manager_.adapters()) {
      if (found->up()) {
        adapter = found;
        break;
      }
    }
    if (manager_.off() || !adapter) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    auto request = adapter->client().serviceDataRequest();
    auto uuids = request.initUuids(2);
    uuids.set(0, kFidoHybrid);
    uuids.set(1, kGoogleHybrid);
    request.setSince(context.params().getSince());
    request.setMilliseconds(std::min(context.params().getMilliseconds(), kLongestScan));
    auto answered = co_await request.send();
    if (!answered.ok()) {
      context.fail(answered.status());
      co_return;
    }
    auto heard = answered.results().getHeard();
    auto results = context.results();
    results.setGeneration(answered.results().getGeneration());
    auto list = results.initAdvertisements(heard.size());
    for (unsigned i = 0; i < heard.size(); ++i) {
      list[i].setUuid(heard[i].getUuid());
      list[i].setData(heard[i].getData());
      list[i].setRssi(heard[i].getRssi());
    }
    context.reply();
    co_return;
  }

private:
  Manager &manager_;
};

// What the bar says for a pairing that failed.
std::string pairFailure(SystemCallError error, const std::string &name) {
  switch (error) {
  case SystemCallError::kNotFound:
    return name + " is no longer in range";
  case SystemCallError::kTimedOut:
    return name + " did not answer";
  case SystemCallError::kAccessDenied:
    return name + " would not pair";
  case SystemCallError::kCanceled:
    return "Did not pair with " + name;
  case SystemCallError::kBadFormat:
    return name + " is not a device Bluetooth can use yet";
  case SystemCallError::kNotReady:
    return "Bluetooth is unavailable";
  default:
    return "Could not pair with " + name;
  }
}

// The bar's Bluetooth (item.h): follows the controllers and paired devices, scans when the pairing
// menu is shown, and does what is chosen. See drivers/bluetooth.md#the-bar-item.
class BluetoothItem : public bar::Actions {
public:
  explicit BluetoothItem(Manager &manager)
      : manager_(manager), publisher_(manager.executor(), *this) {}

  void connect(base::Channel client) {
    publisher_.connect(std::move(client));
    if (!following_) {
      following_ = true;
      manager_.executor().spawn(follow());
    }
  }

  // The menu opening clears the last command's message; the pairing menu scans.
  void opened(std::string menu) override {
    if (menu == Picker::kDevices && !picker_.busy) {
      picker_.message.clear();
      publisher_.publish(picker_.state());
    } else if (menu == Picker::kPair) {
      manager_.executor().spawn(scan());
    }
  }

  base::Async<bar::Form> activate(std::string entry) override {
    auto &picker = picker_;
    if (entry == "toggle-bluetooth") {
      begin();
      if (!manager_.setOff(!picker.off)) {
        picker.message = "Could not change Bluetooth";
      }
      end();
    } else if (entry == "rescan") {
      manager_.executor().spawn(scan());
    } else if (auto index = numbered(entry, "pair-", picker.found.size())) {
      manager_.executor().spawn(pair(picker.found[*index]));
    } else if (auto index = numbered(entry, "connect-", picker.devices.size())) {
      manager_.executor().spawn(link(picker.devices[*index], /*on=*/true));
    } else if (auto index = numbered(entry, "disconnect-", picker.devices.size())) {
      manager_.executor().spawn(link(picker.devices[*index], /*on=*/false));
    } else if (auto index = numbered(entry, "forget-", picker.devices.size())) {
      auto device = picker.devices[*index];
      auto address = parse(device.address);
      begin();
      if (!address || ((co_await manager_.forget(Address{*address, device.random})) !=
                       SystemCallError::kSuccess)) {
        picker.message = "Could not forget " + Picker::nameOf(device);
      }
      end();
    }
    co_return bar::Form{};
  }

private:
  // The index an entry such as pair-2 names, if it is below `count`.
  static std::optional<size_t> numbered(const std::string &entry, std::string_view prefix,
                                        size_t count) {
    if (!entry.starts_with(prefix)) {
      return std::nullopt;
    }
    size_t index = 0;
    const char *digits = entry.data() + prefix.size();
    const char *end = entry.data() + entry.size();
    auto [stopped, error] = std::from_chars(digits, end, index);
    if ((error != std::errc()) || (stopped != end) || (index >= count)) {
      return std::nullopt;
    }
    return index;
  }

  // The first controller that is up, which scans and pairs.
  std::shared_ptr<Adapter> controller() const {
    for (const auto &adapter : manager_.adapters()) {
      if (adapter->up()) {
        return adapter;
      }
    }
    return nullptr;
  }

  // Shows what the service reports.
  void read() {
    auto &picker = picker_;
    auto adapters = manager_.adapters();
    picker.controller = !adapters.empty();
    picker.up = std::ranges::any_of(adapters, [](const auto &adapter) { return adapter->up(); });
    picker.off = manager_.off();
    picker.devices.clear();
    for (const auto &paired : manager_.settings().devices()) {
      Picker::Device device{text(paired.address.bytes), paired.name, false, paired.address.random};
      if (auto adapter = manager_.holding(paired.controller)) {
        for (const auto &seen : adapter->devices()) {
          if (seen.address == paired.address) {
            device.connected = device.connected || seen.connected;
            device.audio = device.audio || (adapter->up() && seen.audio);
            if (seen.connected) {
              device.battery = seen.battery;
            }
          }
        }
      }
      picker.devices.push_back(std::move(device));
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

  // Lists the devices the first controller up hears that can be paired with.
  base::Task scan() {
    auto &picker = picker_;
    auto adapter = controller();
    if (picker.scanning || picker.busy || !adapter || picker.off) {
      co_return;
    }
    picker.scanning = true;
    picker.message.clear();
    publisher_.publish(picker.state());
    auto request = adapter->client().scanRequest();
    request.setMilliseconds(Picker::kScan);
    auto answered = co_await request.send();
    if (answered.ok()) {
      std::vector<Picker::Found> peers;
      for (auto heard : answered.results().getPeers()) {
        auto address = addressOf(heard.getAddress());
        if (!address) {
          continue;
        }
        bool hidService = false;
        for (auto service : heard.getServices()) {
          hidService = hidService || (service == kHidService);
        }
        peers.push_back({address->bytes, address->random, heard.getName().cStr(), heard.getRssi(),
                         heard.getAppearance(), heard.getConnectable(), hidService,
                         heard.getDeviceClass()});
      }
      scannedWith_ = adapter->name();
      picker.heard(std::move(peers));
    } else {
      picker.found.clear();
      picker.message = "Could not look for devices";
    }
    picker.scanning = false;
    read();
  }

  // Pairs with a device the scan heard, through the controller that heard it.
  base::Task pair(Picker::Found peer) {
    auto &picker = picker_;
    auto name = Picker::printable(peer.name);
    begin();
    picker.pairing = name;
    publisher_.publish(picker.state());
    auto adapter = manager_.find(scannedWith_);
    auto status = adapter ? co_await manager_.pair(adapter, Address{peer.address, peer.random})
                          : SystemCallError::kNotFound;
    picker.pairing.clear();
    if (status == SystemCallError::kSuccess) {
      picker.message = "Paired with " + name;
      std::erase_if(picker.found,
                    [&](const Picker::Found &each) { return each.address == peer.address; });
    } else {
      picker.message = pairFailure(status, name);
    }
    end();
  }

  // Connects to an audio device, or disconnects it.
  base::Task link(Picker::Device device, bool on) {
    begin();
    if (on) {
      picker_.connecting = device.address;
      publisher_.publish(picker_.state());
    }
    auto address = parse(device.address);
    auto status = address ? co_await manager_.link(Address{*address, device.random}, on)
                          : SystemCallError::kInvalid;
    picker_.connecting.clear();
    if (status != SystemCallError::kSuccess) {
      picker_.message = std::string(on ? "Could not connect to " : "Could not disconnect ") +
                        Picker::nameOf(device);
    }
    end();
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

  Manager &manager_;
  Picker picker_;
  bar::Publisher publisher_;
  bool following_ = false;

  // The controller whose scan the devices to pair with came from.
  std::string scannedWith_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(Manager &manager, BluetoothItem &item) : manager_(manager), item_(item) {}

  base::rpc::Handled connect(ConnectContext context) override {
    if (context.params().getService() == "bar.bluetooth") {
      item_.connect(context.paramHandles.client.take());
      context.reply();
      co_return;
    }
    // Callers that have gone, with no call still being answered.
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle();
    });
    std::erase_if(passkeyCallers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle();
    });

    if (context.params().getService() == "bluetooth.passkeys") {
      auto caller = std::make_unique<PasskeyCaller>(manager_);
      caller->server = std::make_unique<rpc::BluetoothPasskeys::Server>(
          manager_.executor(), context.paramHandles.client.take(), caller->service);
      caller->server->start();
      passkeyCallers_.push_back(std::move(caller));
      context.reply();
      co_return;
    }

    auto caller = std::make_unique<Caller>(manager_, context.params().getRemote() != 0);
    caller->server = std::make_unique<rpc::BluetoothDevices::Server>(
        manager_.executor(), context.paramHandles.client.take(), caller->service);
    caller->server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

private:
  struct Caller {
    Caller(Manager &manager, bool remote) : service(manager, remote) {}
    DevicesService service;
    std::unique_ptr<rpc::BluetoothDevices::Server> server;
  };
  struct PasskeyCaller {
    explicit PasskeyCaller(Manager &manager) : service(manager) {}
    PasskeysService service;
    std::unique_ptr<rpc::BluetoothPasskeys::Server> server;
  };

  Manager &manager_;
  BluetoothItem &item_;
  std::vector<std::unique_ptr<Caller>> callers_;
  std::vector<std::unique_ptr<PasskeyCaller>> passkeyCallers_;
};
} // namespace
} // namespace desktop::bluetooth_service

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
    bluetooth_service::Manager manager(executor);
    bluetooth_service::BluetoothItem item(manager);
    bluetooth_service::ProviderImplementation provided(manager, item);
    rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();
    executor.spawn(manager.follow());
    executor.run();
  } catch (const std::exception &thrown) {
    base::logError("The bluetooth service stopped: %s.", thrown.what());
    return 1;
  }

  base::logError("Executor returned unexpectedly.");
  return 1;
}
