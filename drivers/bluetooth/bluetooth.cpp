/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth driver
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/firmware.h"
#include "../hid/report.h"
#include "a2dp.h"
#include "answer.h"
#include "broadcom.h"
#include "dispatcher.h"
#include "h4.h"
#include "hogp.h"
#include "intel.h"
#include "intelpcie.h"
#include "pcie.h"
#include "pw_assert/check.h"
#include "pw_bluetooth_sapphire/internal/host/common/random.h"
#include "pw_bluetooth_sapphire/internal/host/gap/adapter.h"
#include "pw_bluetooth_sapphire/internal/host/gap/bonding_data.h"
#include "pw_bluetooth_sapphire/internal/host/gap/bredr_discovery_manager.h"
#include "pw_bluetooth_sapphire/internal/host/gap/low_energy_discovery_manager.h"
#include "pw_bluetooth_sapphire/internal/host/gatt/gatt.h"
#include "pw_bluetooth_sapphire/internal/host/hci-spec/protocol.h"
#include "pw_bluetooth_sapphire/internal/host/l2cap/l2cap_defs.h"
#include "pw_bluetooth_sapphire/internal/host/sdp/sdp.h"
#include "pw_bluetooth_sapphire/internal/host/transport/command_channel.h"
#include "pw_bluetooth_sapphire/internal/host/transport/transport.h"
#include "pw_bluetooth_sapphire/null_lease_provider.h"
#include "pw_random/random.h"
#include "usb.h"

#include <algorithm>
#include <array>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <bluetooth.capnp.h>
#include <bluetooth.rpc.h>
#include <chrono>
#include <climits>
#include <cstdio>
#include <device.capnp.h>
#include <device.rpc.h>
#include <hid.capnp.h>
#include <hid.rpc.h>
#include <map>
#include <memory>
#include <optional>
#include <pw_bluetooth/hci_commands.emb.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

// The Bluetooth driver: Sapphire, Pigweed's host stack, over each controller it binds. A controller
// on a serial port speaks H4 (h4.cpp), one on USB the HCI USB transport (usb.cpp), one in an Intel
// chipset Intel's PCIe transport (intelpcie.cpp), and one in an Apple silicon Mac Broadcom's
// (broadcom.cpp), each after the Intel loader (intel.cpp) for Intel's. See drivers/bluetooth.md.
namespace desktop::bluetooth {
namespace {
// Scans are bounded, so a caller cannot leave the radio scanning.
constexpr uint32_t kLongestScan = 60 * 1000;

// How long `serviceData`'s scan runs after a call replies, for the caller to ask again, and how
// much it keeps: service data from at most this many peers and UUIDs, asked for by at most this
// many UUIDs a call.
constexpr auto kListenLinger = std::chrono::seconds(5);
constexpr size_t kMostHeard = 32;
constexpr unsigned kMostListenedUuids = 8;

// How long pairing with a Classic peer waits for its services, which Sapphire asks for as it
// connects.
constexpr auto kServicesWait = std::chrono::seconds(10);

// What the computer says it is to Classic peers: a laptop, with audio.
constexpr uint32_t kLaptopClass = 0x20010c;

// The buttons kept for `buttons`, and the attribute of an SDP record that says what a remote
// control does.
constexpr size_t kMostButtons = 16;
constexpr bt::sdp::AttributeId kRemoteFeatures = 0x0311;

// What a hands-free gateway's SDP record calls itself besides one (Bluetooth SIG Assigned Numbers).
constexpr bt::UUID kGenericAudio(uint16_t{0x1203});

// The attributes of a hands-free gateway's SDP record that say whether it belongs to a phone's
// network, which this one does not, and what it does: mSBC.
constexpr bt::sdp::AttributeId kGatewayNetwork = 0x0301, kGatewayFeatures = 0x0311;
constexpr uint16_t kGatewayWide = 1 << 5;

// How long a paired sink has to answer when this side connects to it. Sapphire goes on paging it
// for half a minute, and a sink that answers then is taken as one that connected by itself.
constexpr auto kConnectWait = std::chrono::seconds(10);

// How long a sink has to disconnect when it is asked to.
constexpr auto kDisconnectWait = std::chrono::seconds(2);

// How long turning a controller off waits for it to answer its reset.
constexpr auto kResetWait = std::chrono::seconds(2);

// Intel's USB vendor, whose controllers start in a bootloader (intel.cpp).
constexpr uint16_t kIntel = 0x8087;

// The UEFI variable that sets an Intel controller's link drive strength, and its vendor (Linux's
// btintel): a byte, then the value the loader takes.
constexpr const char *kDsbrVariable = "UefiCnvCommonDSBR";
constexpr const char *kDsbrVendor = "e65d8884-d4af-4b20-8d03-772ecc3da531";

// A PCIe controller that faults while up is brought up again, unless it faulted this soon after
// the last time, when it is left off, as Linux allows one recovery in five seconds.
constexpr auto kRecoveryWindow = std::chrono::seconds(5);

// The channels an audio device takes, of its stream's signaling and its media, of its buttons and
// volume, and of its hands-free service: this side receives little on any, and sends what the
// peer's own limit allows.
const bt::l2cap::ChannelParameters kStreamChannel{
    bt::l2cap::RetransmissionAndFlowControlMode::kBasic, std::nullopt, std::nullopt};

// The classes an audio device is published in.
constexpr const char *kOutputClass = "audio-output", *kInputClass = "audio-input";

using Leases = pw::bluetooth_sapphire::NullLeaseProvider;

// Sapphire's random numbers, for addresses, keys and nonces: the kernel's generator.
class SystemRandom final : public pw::random::RandomGenerator {
public:
  void Get(pw::ByteSpan destination) override {
    size_t at = 0;
    while (at < destination.size()) {
      auto count = std::min<size_t>(destination.size() - at, 256);
      if (getentropy(destination.data() + at, count) != 0) {
        PW_CRASH("getentropy failed");
      }
      at += count;
    }
  }
  void InjectEntropyBits(uint32_t, uint_fast8_t) override {}
};

// Logs each HCI packet, when the boot command line says `bthci=1`, as lines tools/btsnoop.py turns
// into a btsnoop file: `hci`, the time in microseconds, `<` for a packet to the controller or `>`
// for one from it, its kind (c, e, a, s or i: command, event, ACL, SCO or ISO), and its bytes in
// hexadecimal, a packet longer than a line continuing on lines whose kind ends in `+`. Off by
// default, since pairing carries keys. See drivers/bluetooth.md#one-driver-every-controller.
class HciDump {
public:
  static bool on() {
    static const bool dumping = base::commandLineOption("bthci") == "1";
    return dumping;
  }

  static void packet(char direction, char kind, pw::span<const std::byte> bytes) {
    // A log line holds kMaxLogLength bytes; this leaves room for its level, tag and header.
    constexpr size_t kPerLine = 400;
    uint64_t nanoseconds = 0;
    (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
    const auto *data = reinterpret_cast<const uint8_t *>(bytes.data());
    size_t at = 0;
    do {
      auto count = std::min(bytes.size() - at, kPerLine);
      std::string hex;
      hex.reserve(count * 2);
      static constexpr char kDigits[] = "0123456789abcdef";
      for (size_t i = 0; i < count; ++i) {
        hex += kDigits[data[at + i] >> 4];
        hex += kDigits[data[at + i] & 15];
      }
      base::logInfo("hci %llu %c %c%s %s", static_cast<unsigned long long>(nanoseconds / 1000),
                    direction, kind, at ? "+" : "", hex.c_str());
      at += count;
    } while (at < bytes.size());
  }

  static pw::bluetooth::Controller::DataFunction
  received(char kind, pw::bluetooth::Controller::DataFunction function) {
    if (!on() || !function) {
      return function;
    }
    return [kind, function = std::move(function)](pw::span<const std::byte> bytes) {
      packet('>', kind, bytes);
      function(bytes);
    };
  }
};

// Lends a controller's link to one Sapphire transport at a time, so that the link, and the reader
// running on it, outlive each time the controller is brought up. What passes through it is what
// HciDump logs.
class LentController final : public pw::bluetooth::Controller {
public:
  explicit LentController(pw::bluetooth::Controller &link) : link_(link) {}

  void SetEventFunction(DataFunction function) override {
    link_.SetEventFunction(HciDump::received('e', std::move(function)));
  }
  void SetReceiveAclFunction(DataFunction function) override {
    link_.SetReceiveAclFunction(HciDump::received('a', std::move(function)));
  }
  void SetReceiveScoFunction(DataFunction function) override {
    link_.SetReceiveScoFunction(HciDump::received('s', std::move(function)));
  }
  void SetReceiveIsoFunction(DataFunction function) override {
    link_.SetReceiveIsoFunction(HciDump::received('i', std::move(function)));
  }
  void Initialize(pw::Callback<void(pw::Status)> complete,
                  pw::Callback<void(pw::Status)> error) override {
    link_.Initialize(std::move(complete), std::move(error));
  }
  void Close(pw::Callback<void(pw::Status)> callback) override { link_.Close(std::move(callback)); }
  void SendCommand(pw::span<const std::byte> command) override {
    sent('c', command);
    link_.SendCommand(command);
  }
  void SendAclData(pw::span<const std::byte> data) override {
    sent('a', data);
    link_.SendAclData(data);
  }
  void SendScoData(pw::span<const std::byte> data) override {
    sent('s', data);
    link_.SendScoData(data);
  }
  void SendIsoData(pw::span<const std::byte> data) override {
    sent('i', data);
    link_.SendIsoData(data);
  }
  void ConfigureSco(ScoCodingFormat format, ScoEncoding encoding, ScoSampleRate rate,
                    pw::Callback<void(pw::Status)> callback) override {
    link_.ConfigureSco(format, encoding, rate, std::move(callback));
  }
  void ResetSco(pw::Callback<void(pw::Status)> callback) override {
    link_.ResetSco(std::move(callback));
  }
  void GetFeatures(pw::Callback<void(FeaturesBits)> callback) override {
    link_.GetFeatures(std::move(callback));
  }
  void
  EncodeVendorCommand(pw::bluetooth::VendorCommandParameters parameters,
                      pw::Callback<void(pw::Result<pw::span<const std::byte>>)> callback) override {
    link_.EncodeVendorCommand(std::move(parameters), std::move(callback));
  }

private:
  static void sent(char kind, pw::span<const std::byte> bytes) {
    if (HciDump::on()) {
      HciDump::packet('<', kind, bytes);
    }
  }

  pw::bluetooth::Controller &link_;
};

struct Controller;
base::Task keepBackgroundScan(Controller &controller);
void keepConnectable(Controller &controller);

// Accepts a pairing only while `pair` asked for one with that peer. It declares a display and a
// yes or no, the service's pairing sheet, so a keyboard is given a passkey to type and a peer with
// a display one to compare; `prompts` hands each passkey to the service, and `answer` takes the
// person's answer. It never takes a passkey typed here, which only a peer with a display and no
// keys would ask for. See drivers/bluetooth.md#pairing.
class PairingAgent final : public bt::gap::PairingDelegate {
public:
  explicit PairingAgent(Controller &controller) : controller_(controller) {}

  bt::sm::IOCapability io_capability() const override {
    return bt::sm::IOCapability::kDisplayYesNo;
  }
  void CompletePairing(bt::PeerId peer, bt::sm::Result<>) override;
  void ConfirmPairing(bt::PeerId peer, ConfirmCallback confirm) override;
  void DisplayPasskey(bt::PeerId peer, uint32_t passkey, DisplayMethod method,
                      ConfirmCallback confirm) override;
  void RequestPasskey(bt::PeerId, PasskeyResponseCallback respond) override { respond(-1); }

private:
  Controller &controller_;
};

// A pairing `pair` asked for, until it answers.
struct Pairing {
  // The peer, by the address `pair` was given, and its name.
  bt::DeviceAddress address;
  std::string name;

  // The passkey shown to the person while one is, and whether it is compared; a comparison's
  // answer goes to `confirm`.
  std::optional<uint32_t> passkey;
  bool compare = false;
  bt::gap::PairingDelegate::ConfirmCallback confirm;

  // Whether the person refused it.
  bool refused = false;
};

// Service data `serviceData`'s scan heard one peer advertise for one UUID.
struct HeardData {
  bt::DeviceAddress address;
  std::vector<uint8_t> data;
  int8_t rssi = 0;

  // The generation at which the data last changed, which orders the list.
  uint64_t changed = 0;
};

// The active scan `serviceData` runs, while a call waits and for kListenLinger after one replies,
// and what it heard for the UUIDs asked for since it started, by peer identifier and UUID.
struct Listening {
  bt::gap::LowEnergyDiscoverySessionPtr session;
  bool starting = false;

  // Calls waiting now, and replies given, so an ending scan knows whether a call came since.
  unsigned waiting = 0;
  uint64_t replies = 0;

  std::set<uint16_t> uuids;
  std::map<std::pair<uint64_t, uint16_t>, HeardData> heard;

  void stop() {
    session.reset();
    uuids.clear();
    heard.clear();
  }
};

// An A2DP sink over Classic, such as headphones, paired with or restored.
struct Sink {
  // Its address, as devices are named by it.
  std::string name;

  // Its stream, and the audio device it is published as, under the name `device` once it is.
  std::shared_ptr<AudioPeer> audio;
  std::string device;

  // Its link is up and encrypted, or is being encrypted.
  bool connected = false;
  bool securing = false;
};

struct Controller {
  Controller(base::Executor &executor, Dispatcher &dispatcher, Leases &leases)
      : executor(executor), dispatcher(dispatcher), leases(leases), ready(executor), idle(executor),
        changes(executor), agent(*this), buttonPressed(executor), prompts(executor),
        services(executor), published(executor), hearing(executor) {}

  base::Executor &executor;
  Dispatcher &dispatcher;
  Leases &leases;

  std::string name;

  // The link to the controller, kept for as long as the driver has the controller. Each time it is
  // brought up, Sapphire's transport, GATT and adapter are made afresh over it. A USB or PCIe link
  // is also reached as itself, which suspend, resume and starting it need, and an Intel
  // controller's link as the one its firmware loader (intel.h) takes, with what the loader needs to
  // know of the machine.
  std::unique_ptr<pw::bluetooth::Controller> link;
  UsbController *usb = nullptr;
  PcieLink *pcie = nullptr;
  IntelLink *intel = nullptr;
  IntelSetup intelSetup;

  // When a PCIe controller that faulted was last brought up again.
  std::optional<std::chrono::steady_clock::time_point> recovered;
  std::unique_ptr<bt::hci::Transport> hci;
  std::unique_ptr<bt::gatt::GATT> gatt;
  std::unique_ptr<bt::gap::Adapter> adapter;

  // Up: brought up and not on its way off. Failed: the last bring-up failed. Changing: being
  // turned on or off. `ready` hears each of them change.
  bool initialized = false;
  bool failed = false;
  bool changing = false;
  base::Waiters ready;

  // Work holding Sapphire's objects across a wait, which turning the controller off waits for.
  unsigned busy = 0;
  base::Waiters idle;

  // Counts changes to the controller's peers, for `devices` and `bonds`: a bond made, changed,
  // restored or forgotten, a peer connecting, disconnecting or being published, and its battery's
  // charge changing.
  uint64_t generation = 1;
  base::Waiters changes;

  // Where the controller's peers are published: under it, through its bus channel.
  uint32_t node = 0;
  std::unique_ptr<base::rpc::Client> managerTransport;
  std::unique_ptr<rpc::DeviceManager::Client> manager;

  // The HID peers paired with or restored, by Sapphire's peer identifier; those forgotten whose
  // devices' calls may still be in flight; and the pairings `pair` asked for, until it answers.
  std::map<uint64_t, std::unique_ptr<HidPeer>> peers;
  std::vector<std::unique_ptr<HidPeer>> retired;
  std::map<uint64_t, Pairing> pairing;
  PairingAgent agent;

  // The Classic audio sinks paired with or restored, by Sapphire's peer identifier, and those
  // forgotten, retired as the HID peers are. A sink connects again by paging the controller, which
  // answers only while `connectable`.
  std::map<uint64_t, Sink> sinks;
  std::vector<std::shared_ptr<AudioPeer>> retiredSinks;
  bool connectable = false;
  bool connectableChanging = false;

  // Suspended, or about to be, when no sink is to connect.
  bool suspended = false;

  // The last buttons pressed on its audio devices, the generation the presses so far make, and
  // whether something plays, as `setPlaying` last said.
  std::deque<avrcp::Button> buttons;
  uint64_t pressed = 1;
  base::Waiters buttonPressed;
  bool playing = false;

  // Counts prompts appearing and going, for `prompts`.
  uint64_t prompted = 1;
  base::Waiters prompts;

  // Hears each Classic peer found to offer an A2DP sink, and the wait for one ending.
  base::Waiters services;

  // Sinks being published, whose names may be opened before their identities are known here, and
  // what hears each finish.
  unsigned publishing = 0;
  base::Waiters published;

  // A passive scan, kept while a bonded peer is disconnected: how Sapphire hears one advertising,
  // to connect to it again. The controller reports only bonded peers to it.
  bt::gap::LowEnergyDiscoverySessionPtr background;
  bool backgroundStarting = false;

  // `serviceData`'s scan. `heard` counts changes to what it heard, across scans, and `hearing`
  // hears each, the scan starting or failing, and the controller going off.
  Listening listening;
  uint64_t heard = 1;
  base::Waiters hearing;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Bluetooth::Server>> callers;

  // Every change to the peers may start or end the background scan, and listening for sinks.
  void changed() {
    ++generation;
    changes.notify();
    keepConnectable(*this);
    executor.spawn(keepBackgroundScan(*this));
  }

  // A HID peer of this controller, whose battery's changes count as changes to the peers.
  std::unique_ptr<HidPeer> peerFor(bt::PeerId id, std::string peerName) {
    return std::make_unique<HidPeer>(executor, *gatt, id, std::move(peerName),
                                     [this] { changed(); });
  }

  void promptsChanged() {
    ++prompted;
    prompts.notify();
  }

  // Ends a pairing `pair` asked for, answering whether the person refused it.
  bool endPairing(bt::PeerId id) {
    auto found = pairing.find(id.value());
    if (found == pairing.end()) {
      return false;
    }
    auto refused = found->second.refused;
    auto prompted = found->second.passkey.has_value();
    pairing.erase(found);
    if (prompted) {
      promptsChanged();
    }
    return refused;
  }

  // Destroys the forgotten peers no call reaches any longer.
  void reap() {
    std::erase_if(retired, [](const std::unique_ptr<HidPeer> &hid) { return hid->finished(); });
    std::erase_if(retiredSinks,
                  [](const std::shared_ptr<AudioPeer> &audio) { return audio->finished(); });
  }
};

// Counts work that holds Sapphire's objects across waits, for turning the controller off.
class Busy {
public:
  explicit Busy(Controller &controller) : controller_(controller) { ++controller_.busy; }
  ~Busy() {
    if (--controller_.busy == 0) {
      controller_.idle.notify();
    }
  }
  Busy(const Busy &) = delete;
  Busy &operator=(const Busy &) = delete;

private:
  Controller &controller_;
};

// A Just Works pairing goes ahead without the person, who asked for it by choosing the peer.
void PairingAgent::ConfirmPairing(bt::PeerId peer, ConfirmCallback confirm) {
  auto asked = controller_.pairing.contains(peer.value());
  if (!asked) {
    base::logWarning("%s refused a pairing nothing asked for, from peer %s.",
                     controller_.name.c_str(), bt_str(peer));
  }
  confirm(asked);
}

void PairingAgent::DisplayPasskey(bt::PeerId peer, uint32_t passkey, DisplayMethod method,
                                  ConfirmCallback confirm) {
  auto found = controller_.pairing.find(peer.value());
  if (found == controller_.pairing.end()) {
    base::logWarning("%s refused a pairing nothing asked for, from peer %s.",
                     controller_.name.c_str(), bt_str(peer));
    confirm(false);
    return;
  }
  auto &pairing = found->second;
  pairing.passkey = passkey;
  pairing.compare = method == DisplayMethod::kComparison;
  base::logInfo("%s: %s has a passkey to %s.", controller_.name.c_str(), pairing.name.c_str(),
                pairing.compare ? "compare" : "type on it");
  if (pairing.compare) {
    pairing.confirm = std::move(confirm);
  } else {
    // Typed on the peer, which answers for itself; refusing disconnects it.
    confirm(true);
  }
  controller_.promptsChanged();
}

void PairingAgent::CompletePairing(bt::PeerId peer, bt::sm::Result<>) {
  auto found = controller_.pairing.find(peer.value());
  if ((found != controller_.pairing.end()) && found->second.passkey) {
    found->second.passkey.reset();
    found->second.confirm = nullptr;
    controller_.promptsChanged();
  }
}

// The appearance a peer gave, from the GAP service once connected, else from its advertisement;
// zero if it has not said.
uint16_t appearanceOf(const bt::gap::Peer &peer) {
  auto appearance = peer.appearance();
  if (!appearance && peer.le() && peer.le()->parsed_advertising_data()) {
    appearance = peer.le()->parsed_advertising_data()->get().appearance();
  }
  return appearance.value_or(0);
}

// The GAP appearance of a keyboard.
constexpr uint16_t kKeyboardAppearance = 0x03c1;

void fillAddress(::BluetoothAddress::Builder into, const bt::DeviceAddressBytes &address,
                 bool random) {
  // Sapphire keeps addresses as they travel, least significant byte first.
  auto bytes = address.bytes();
  auto data = into.initBytes(static_cast<unsigned>(bytes.size()));
  std::reverse_copy(bytes.begin(), bytes.end(), data.begin());
  into.setType(random ? ::BluetoothAddressType::RANDOM : ::BluetoothAddressType::PUBLIC);
}

void fillAddress(::BluetoothAddress::Builder into, const bt::DeviceAddress &address) {
  fillAddress(into, address.value(), address.type() == bt::DeviceAddress::Type::kLERandom);
}

// An LE peer's address as a caller gives it, or nothing for one that cannot be an address.
std::optional<bt::DeviceAddress> peerAddress(::BluetoothAddress::Reader address) {
  auto bytes = address.getBytes();
  if (bytes.size() != bt::kDeviceAddressSize) {
    return std::nullopt;
  }
  std::array<uint8_t, bt::kDeviceAddressSize> leastFirst;
  std::reverse_copy(bytes.begin(), bytes.end(), leastFirst.begin());
  return bt::DeviceAddress(address.getType() == ::BluetoothAddressType::RANDOM
                               ? bt::DeviceAddress::Type::kLERandom
                               : bt::DeviceAddress::Type::kLEPublic,
                           bt::DeviceAddressBytes(leastFirst));
}

// The address as written, most significant byte first and without separators, for device names.
std::string addressName(const bt::DeviceAddress &address) {
  auto bytes = address.value().bytes();
  std::string text;
  char digits[3];
  for (size_t i = bytes.size(); i-- > 0;) {
    snprintf(digits, sizeof(digits), "%02x", bytes[i]);
    text += digits;
  }
  return text;
}

void fillKey(::BluetoothKey::Builder into, const bt::sm::SecurityProperties &security,
             const bt::UInt128 &value) {
  into.setValue(capnp::Data::Reader(value.data(), value.size()));
  into.setAuthenticated(security.authenticated());
  into.setSecureConnections(security.secure_connections());
  into.setSize(static_cast<uint8_t>(security.enc_key_size()));
}

void fillKey(::BluetoothKey::Builder into, const bt::sm::LTK &key) {
  fillKey(into, key.security(), key.key().value());
  into.setEdiv(key.key().ediv());
  into.setRand(key.key().rand());
}

void fillKey(::BluetoothKey::Builder into, const bt::sm::Key &key) {
  fillKey(into, key.security(), key.value());
}

// A key as a caller gives it back, or nothing for one that cannot be a key.
std::optional<std::pair<bt::sm::SecurityProperties, bt::UInt128>>
readKey(::BluetoothKey::Reader key) {
  bt::UInt128 value;
  auto bytes = key.getValue();
  if ((bytes.size() != value.size()) || (key.getSize() < bt::hci_spec::kMinEncryptionKeySize) ||
      (key.getSize() > value.size())) {
    return std::nullopt;
  }
  std::copy(bytes.begin(), bytes.end(), value.begin());
  auto level = key.getAuthenticated() ? bt::sm::SecurityLevel::kAuthenticated
                                      : bt::sm::SecurityLevel::kEncrypted;
  return std::pair(bt::sm::SecurityProperties(level, key.getSize(), key.getSecureConnections()),
                   value);
}

std::optional<bt::sm::LTK> readLongTermKey(::BluetoothKey::Reader key) {
  auto read = readKey(key);
  if (!read) {
    return std::nullopt;
  }
  return bt::sm::LTK(read->first,
                     bt::hci_spec::LinkKey(read->second, key.getRand(), key.getEdiv()));
}

std::optional<bt::sm::Key> readPlainKey(::BluetoothKey::Reader key) {
  auto read = readKey(key);
  if (!read) {
    return std::nullopt;
  }
  return bt::sm::Key(read->first, read->second);
}

// Whether a peer said, answering an inquiry or connecting, that it is an audio device.
bool isAudio(const bt::gap::Peer &peer) {
  return peer.bredr() && peer.bredr()->device_class() &&
         (peer.bredr()->device_class()->major_class() == bt::DeviceClass::MajorClass::kAudioVideo);
}

// Whether a Classic peer holds a link key that has encrypted a link, which gives its size.
bool hasLinkKey(const bt::gap::Peer &peer) {
  return peer.bredr() && peer.bredr()->link_key() &&
         (peer.bredr()->link_key()->security().enc_key_size() >=
          bt::hci_spec::kMinEncryptionKeySize);
}

bool hasLongTermBond(const bt::gap::Peer &peer) { return peer.le() && peer.le()->bond_data(); }

// A peer's bond as `bonds` gives it. A Classic peer's is its link key alone: the LE keys pairing
// may have derived from it are for a link nothing here makes.
void fillBond(::BluetoothBond::Builder into, const bt::gap::Peer &peer) {
  fillAddress(into.initAddress(), peer.address());
  if (auto name = peer.name()) {
    into.setName(name->c_str());
  }
  if (hasLinkKey(peer)) {
    fillKey(into.initLinkKey(), *peer.bredr()->link_key());
    if (peer.bredr()->device_class()) {
      into.setDeviceClass(peer.bredr()->device_class()->to_int());
    }
    return;
  }
  const auto &data = *peer.le()->bond_data();
  if (data.peer_ltk) {
    fillKey(into.initPeerLongTermKey(), *data.peer_ltk);
  }
  if (data.local_ltk) {
    fillKey(into.initLocalLongTermKey(), *data.local_ltk);
  }
  if (data.irk) {
    fillKey(into.initIdentityResolvingKey(), *data.irk);
  }
  if (data.csrk) {
    fillKey(into.initSignatureKey(), *data.csrk);
  }
}

// A bond as a caller hands it back, under a new peer identifier, or nothing for one that cannot be
// restored.
std::optional<bt::gap::BondingData> readBond(::BluetoothBond::Reader bond) {
  auto address = peerAddress(bond.getAddress());
  if (!address) {
    return std::nullopt;
  }
  bt::gap::BondingData data;
  data.identifier = bt::RandomPeerId();
  data.address = *address;
  if (bond.hasName() && bond.getName().size()) {
    data.name = std::string(bond.getName().cStr());
  }
  if (bond.hasLinkKey()) {
    data.address = bt::DeviceAddress(bt::DeviceAddress::Type::kBREDR, address->value());
    if (!(data.bredr_link_key = readLongTermKey(bond.getLinkKey()))) {
      return std::nullopt;
    }
    if (bond.getDeviceClass()) {
      data.device_class = bt::DeviceClass(bond.getDeviceClass());
    }
    return data;
  }
  auto &pairing = data.le_pairing_data;
  if (bond.hasPeerLongTermKey() &&
      !(pairing.peer_ltk = readLongTermKey(bond.getPeerLongTermKey()))) {
    return std::nullopt;
  }
  if (bond.hasLocalLongTermKey() &&
      !(pairing.local_ltk = readLongTermKey(bond.getLocalLongTermKey()))) {
    return std::nullopt;
  }
  if (bond.hasIdentityResolvingKey()) {
    if (!(pairing.irk = readPlainKey(bond.getIdentityResolvingKey()))) {
      return std::nullopt;
    }
    // A bond with a resolving key names the identity it resolves to: the bond's address.
    pairing.identity_address = *address;
  }
  if (bond.hasSignatureKey() && !(pairing.csrk = readPlainKey(bond.getSignatureKey()))) {
    return std::nullopt;
  }
  if (!pairing.peer_ltk && !pairing.local_ltk && !pairing.csrk) {
    return std::nullopt;
  }
  return data;
}

// Whether a bonded peer this serves is disconnected, and so may advertise to reconnect.
bool awaitingReconnection(Controller &controller) {
  auto *cache = controller.adapter->peer_cache();
  return std::ranges::any_of(controller.peers, [cache](const auto &entry) {
    auto *peer = cache->FindById(bt::PeerId(entry.first));
    return peer && peer->le() && peer->le()->bonded() && !entry.second->connected();
  });
}

// Runs the passive scan a bonded peer reconnects through while one is disconnected, and ends it
// once none is, so the radio listens only while there is something to hear.
base::Task keepBackgroundScan(Controller &controller) {
  if (!controller.initialized || controller.backgroundStarting) {
    co_return;
  }
  if (!awaitingReconnection(controller)) {
    controller.background.reset();
    co_return;
  }
  if (controller.background) {
    co_return;
  }
  Busy busy(controller);
  controller.backgroundStarting = true;
  auto started =
      std::make_shared<Answer<bt::gap::LowEnergyDiscoverySessionPtr>>(controller.executor);
  controller.adapter->le()->StartDiscovery(
      /*active=*/false, {}, [started](bt::gap::LowEnergyDiscoverySessionPtr session) {
        started->set(std::move(session));
      });
  controller.background = co_await started->wait();
  controller.backgroundStarting = false;
  if (!controller.background) {
    base::logWarning("%s could not scan for its bonded peers; they will not reconnect.",
                     controller.name.c_str());
  } else if (!controller.initialized || !awaitingReconnection(controller)) {
    // Every peer connected while the scan started.
    controller.background.reset();
  }
}

// Has the controller answer pages while a sink is disconnected, which is how one switched on
// connects again, and not otherwise.
void keepConnectable(Controller &controller) {
  if (!controller.initialized || controller.connectableChanging || !controller.adapter->bredr()) {
    return;
  }
  auto want = !controller.suspended && std::ranges::any_of(controller.sinks, [](const auto &entry) {
    return !entry.second.connected;
  });
  if (want == controller.connectable) {
    return;
  }
  controller.connectableChanging = true;
  controller.adapter->bredr()->SetConnectable(
      want, [&controller, want](const bt::hci::Result<> &status) {
        controller.connectableChanging = false;
        controller.changes.notify();
        if (status.is_error()) {
          base::logWarning("%s could not %s listening for its audio devices.",
                           controller.name.c_str(), want ? "start" : "stop");
          return;
        }
        controller.connectable = want;
        keepConnectable(controller);
      });
}

// Answers false after `delay`, unless something answered before.
base::Task giveUp(base::Executor &executor, std::shared_ptr<Answer<bool>> answer,
                  std::chrono::nanoseconds delay) {
  auto timer = base::Timer::create();
  timer.setAfter(delay);
  (void)co_await base::Awaitable(executor, timer.handle());
  answer->offer(false);
}

// Connects to a Classic peer, waiting for as long as Sapphire tries, or for `limit`.
base::Async<bool> connectClassic(Controller &controller, bt::PeerId id,
                                 std::optional<std::chrono::nanoseconds> limit = std::nullopt) {
  auto connected = std::make_shared<Answer<bool>>(controller.executor);
  if (!controller.adapter->bredr()->Connect(
          id, [connected](auto status, auto) { connected->offer(status.is_ok()); })) {
    co_return false;
  }
  if (limit) {
    controller.executor.spawn(giveUp(controller.executor, connected, *limit));
  }
  co_return co_await connected->wait();
}

// Encrypts a connected Classic peer's link, with the bond's link key, or by pairing if `pair` asked
// for that. Sapphire confirms a pairing by itself only on a link this side made, and the agent
// refuses any nothing asked for.
base::Async<bool> encryptClassic(Controller &controller, bt::PeerId id) {
  auto secured = std::make_shared<Answer<bool>>(controller.executor);
  controller.adapter->bredr()->Pair(
      id, bt::gap::kNoSecurityRequirements,
      [secured](bt::hci::Result<> status) { secured->offer(status.is_ok()); });
  co_return co_await secured->wait();
}

// Sets `expired`, which it gives, after `delay`, and wakes `waiters` to see it.
std::shared_ptr<bool> expireAfter(Controller &controller, base::Waiters &waiters,
                                  std::chrono::nanoseconds delay) {
  auto expired = std::make_shared<bool>(false);
  controller.executor.spawn([](Controller &controller, base::Waiters &waiters,
                               std::chrono::nanoseconds delay,
                               std::shared_ptr<bool> expired) -> base::Task {
    auto timer = base::Timer::create();
    timer.setAfter(delay);
    (void)co_await base::Awaitable(controller.executor, timer.handle());
    *expired = true;
    waiters.notify();
  }(controller, waiters, delay, expired));
  return expired;
}

// Connects a sink, answering whether it is: one that connected by itself, or, as `ours` says, one
// this side connects to. It is connected once its link is encrypted with its bond.
base::Async<bool> join(Controller &controller, bt::PeerId id, bool ours) {
  Busy busy(controller);
  if (ours) {
    for (;;) {
      auto held = controller.sinks.find(id.value());
      if (!controller.initialized || controller.suspended || (held == controller.sinks.end())) {
        co_return false;
      }
      if (held->second.connected) {
        co_return true;
      }
      if (!std::exchange(held->second.securing, true)) {
        break;
      }
      // It is connecting already.
      co_await controller.changes;
    }
  }
  auto secured = (co_await connectClassic(controller, id, kConnectWait)) &&
                 (co_await encryptClassic(controller, id));
  auto found = controller.sinks.find(id.value());
  if (found == controller.sinks.end()) {
    co_return false;
  }
  auto &sink = found->second;
  sink.securing = false;
  auto *peer = controller.adapter->peer_cache()->FindById(id);
  if (secured && !controller.suspended && peer && peer->bredr() && peer->bredr()->connected()) {
    sink.connected = true;
    base::logInfo("%s: %s connected again.", controller.name.c_str(), sink.name.c_str());
    if (auto name = peer->name()) {
      sink.audio->setLabel(*name);
    }
    sink.audio->attach(ours);
  } else {
    base::logWarning("%s: %s %s.", controller.name.c_str(), sink.name.c_str(),
                     ours ? "did not connect, or would not encrypt with its bond"
                          : "connected, but would not encrypt with its bond");
    (void)controller.adapter->bredr()->Disconnect(id, bt::gap::DisconnectReason::kPairingFailed);
  }
  controller.changed();
  co_return sink.connected;
}

base::Task welcome(Controller &controller, bt::PeerId id) {
  (void)co_await join(controller, id, /*ours=*/false);
}

// Connects again to the sinks a controller had before it was brought up afresh.
base::Task rejoin(Controller &controller, std::vector<bt::PeerId> ids) {
  for (auto id : ids) {
    (void)co_await join(controller, id, /*ours=*/true);
  }
}

// Waits until `settled`, which a change of the controller's may bring about, for as long as a
// disconnection may take, and answers whether it is.
base::Async<bool> settle(Controller &controller, std::function<bool()> settled) {
  if (settled()) {
    co_return true;
  }
  auto expired = expireAfter(controller, controller.changes, kDisconnectWait);
  while (!settled() && !*expired) {
    co_await controller.changes;
  }
  co_return settled();
}

// Disconnects a sink, keeping its bond, and answers whether it went.
base::Async<bool> part(Controller &controller, bt::PeerId id) {
  Busy busy(controller);
  (void)controller.adapter->bredr()->Disconnect(id, bt::gap::DisconnectReason::kApiRequest);
  co_return co_await settle(controller, [&controller, id] {
    auto held = controller.sinks.find(id.value());
    return (held == controller.sinks.end()) || !held->second.connected;
  });
}

// Disconnects every sink and stops answering pages, before the computer sleeps.
base::Async<bool> release(Controller &controller) {
  Busy busy(controller);
  controller.suspended = true;
  keepConnectable(controller);
  for (const auto &[identifier, sink] : controller.sinks) {
    if (sink.connected) {
      (void)controller.adapter->bredr()->Disconnect(bt::PeerId(identifier),
                                                    bt::gap::DisconnectReason::kApiRequest);
    }
  }
  co_return co_await settle(controller, [&controller] {
    return !controller.connectableChanging &&
           std::ranges::none_of(controller.sinks,
                                [](const auto &entry) { return entry.second.connected; });
  });
}

// Drops the link of a Classic peer that is not paired, which any device in range can make while the
// controller listens for its sinks.
base::Task turnAway(Controller &controller, bt::PeerId id) {
  if (controller.initialized && !controller.sinks.contains(id.value()) &&
      !controller.pairing.contains(id.value())) {
    base::logInfo("%s turned away a device it is not paired with.", controller.name.c_str());
    (void)controller.adapter->bredr()->Disconnect(id, bt::gap::DisconnectReason::kApiRequest);
  }
  co_return;
}

// Follows a Classic peer's link, from Sapphire's peer cache. Sapphire is in the middle of the
// change, so what acts on it runs after.
void classicChanged(Controller &controller, const bt::gap::Peer &peer) {
  if (!controller.initialized || !peer.bredr()) {
    return;
  }
  auto id = peer.identifier();
  auto connected = peer.bredr()->connected();
  auto found = controller.sinks.find(id.value());
  if (found == controller.sinks.end()) {
    if (connected && !controller.pairing.contains(id.value())) {
      controller.executor.spawn(turnAway(controller, id));
    }
    return;
  }
  auto &sink = found->second;
  if (!connected && sink.connected) {
    sink.connected = false;
    sink.audio->detach();
    base::logInfo("%s: %s disconnected.", controller.name.c_str(), sink.name.c_str());
    controller.changed();
  } else if (connected && !sink.connected && !sink.securing) {
    sink.securing = true;
    controller.executor.spawn(welcome(controller, id));
  }
}

// Waits for a connected Classic peer's services, answering whether it offers an A2DP sink.
base::Async<bool> offersSink(Controller &controller, bt::PeerId id) {
  auto expired = expireAfter(controller, controller.services, kServicesWait);
  for (;;) {
    auto *peer = controller.initialized ? controller.adapter->peer_cache()->FindById(id) : nullptr;
    if (!peer || !peer->bredr()) {
      co_return false;
    }
    if (peer->bredr()->services().contains(bt::sdp::profile::kAudioSink)) {
      co_return true;
    }
    if (*expired || !peer->bredr()->connected()) {
      co_return false;
    }
    co_await controller.services;
  }
}

avrcp::Playback playbackOf(const Controller &controller) {
  return controller.playing ? avrcp::Playback::kPlaying : avrcp::Playback::kPaused;
}

// Asks for a voice link to a Classic peer, which is tried for while what this returns is held.
std::shared_ptr<void> openVoiceLink(Controller &controller, bt::PeerId id,
                                    const HeadsetPeer::Parameters &parameters,
                                    std::function<void(HeadsetPeer::Link)> opened) {
  if (controller.initialized) {
    auto request = controller.adapter->bredr()->OpenScoConnection(
        id, parameters, [opened](bt::sco::ScoConnectionManager::OpenConnectionResult result) {
          opened(result.is_ok() ? result.value() : HeadsetPeer::Link());
        });
    if (request) {
      return std::make_shared<bt::gap::Adapter::BrEdr::ScoRequestHandle>(std::move(*request));
    }
  }
  opened({});
  return nullptr;
}

// Makes the sink a Classic peer is served as, or gives the one it has.
Sink &sinkFor(Controller &controller, bt::PeerId id, const std::string &name) {
  auto &sink = controller.sinks[id.value()];
  if (!sink.audio) {
    sink.name = name;
    auto opener = [&controller, id](bt::l2cap::Psm service) {
      return [&controller, id, service](bt::l2cap::ChannelCallback opened) {
        if (!controller.initialized) {
          opened({});
          return;
        }
        controller.adapter->bredr()->OpenL2capChannel(id, service, bt::gap::kNoSecurityRequirements,
                                                      kStreamChannel, std::move(opened));
      };
    };
    sink.audio = std::make_shared<AudioPeer>(
        controller.executor, name,
        AudioPeer::Openers{.stream = opener(bt::l2cap::kAVDTP),
                           .control = opener(bt::l2cap::kAVCTP),
                           .headset = opener(bt::l2cap::kRFCOMM),
                           .voice =
                               [&controller, id](const auto &parameters, auto opened) {
                                 return openVoiceLink(controller, id, parameters,
                                                      std::move(opened));
                               }},
        [&controller](avrcp::Button button) {
          if (controller.buttons.size() == kMostButtons) {
            controller.buttons.pop_front();
          }
          controller.buttons.push_back(button);
          ++controller.pressed;
          controller.buttonPressed.notify();
        });
    sink.audio->remote().setPlayback(playbackOf(controller));
    if (auto *peer = controller.adapter->peer_cache()->FindById(id); peer && peer->name()) {
      sink.audio->setLabel(*peer->name());
    }
  }
  return sink;
}

// Publishes a sink's audio device under the controller, once; it stays through disconnections.
base::Task publishSink(Controller &controller, bt::PeerId id) {
  auto found = controller.sinks.find(id.value());
  if ((found == controller.sinks.end()) || !found->second.device.empty()) {
    co_return;
  }
  auto audio = found->second.audio;
  auto name = controller.name + "/" + found->second.name;
  found->second.device = name;
  auto request = controller.manager->publishRequest();
  request.setParent(controller.node);
  request.setName(name.c_str());
  request.setMessageRequester(0xffffffffu);
  auto presents = request.initPresents(2);
  presents.set(0, kOutputClass);
  presents.set(1, kInputClass);
  ++controller.publishing;
  auto response = co_await request.send();
  if (response.ok()) {
    audio->device = response.results().getDeviceId();
  } else {
    base::logError("Publishing %s failed with %ld.", name.c_str(),
                   static_cast<long>(response.status()));
  }
  --controller.publishing;
  controller.published.notify();
  controller.changed();
}

// Withdraws a sink's audio device and ends it, once a publish under way has given its identity.
base::Async<bool> withdraw(Controller &controller, Sink sink) {
  sink.audio->end();
  while (!sink.device.empty() && !sink.audio->device && controller.publishing) {
    co_await controller.published;
  }
  if (sink.audio->device) {
    auto request = controller.manager->removeRequest();
    request.setDeviceId(sink.audio->device);
    auto response = co_await request.send();
    if (!response.ok()) {
      base::logWarning("Withdrawing %s failed with %ld.", sink.name.c_str(),
                       static_cast<long>(response.status()));
    }
  }
  controller.retiredSinks.push_back(std::move(sink.audio));
  co_return true;
}

// The sink a Classic peer that opened `channel` to this side is, or null, having closed it.
AudioPeer *openedBy(Controller &controller, const bt::l2cap::Channel::WeakPtr &channel) {
  if (!controller.initialized || !channel.is_alive()) {
    return nullptr;
  }
  auto id = controller.adapter->bredr()->GetPeerId(channel->link_handle());
  if (auto found = controller.sinks.find(id.value()); found != controller.sinks.end()) {
    return found->second.audio.get();
  }
  AudioPeer::drop(channel);
  return nullptr;
}

// The record headphones find this side's audio source by, when they connect by themselves.
bt::sdp::ServiceRecord sourceRecord() {
  using bt::sdp::DataElement;
  using bt::sdp::ServiceRecord;
  bt::sdp::ServiceRecord record;
  record.SetServiceClassUUIDs({bt::sdp::profile::kAudioSource});
  record.AddProtocolDescriptor(ServiceRecord::kPrimaryProtocolList, bt::sdp::protocol::kL2CAP,
                               DataElement(bt::l2cap::kAVDTP));
  record.AddProtocolDescriptor(ServiceRecord::kPrimaryProtocolList, bt::sdp::protocol::kAVDTP,
                               DataElement(uint16_t{0x0103}));
  record.AddProfile(bt::sdp::profile::kAdvancedAudioDistribution, 1, 3);
  // A player.
  record.SetAttribute(bt::sdp::kA2DP_SupportedFeatures, DataElement(uint16_t{0x0001}));
  return record;
}

// The records headphones find this side's buttons and volume by: the player their buttons control,
// and the controller of the volume they keep.
bt::sdp::ServiceRecord remoteRecord(bool target) {
  using bt::sdp::DataElement;
  using bt::sdp::ServiceRecord;
  bt::sdp::ServiceRecord record;
  if (target) {
    record.SetServiceClassUUIDs({bt::sdp::profile::kAVRemoteControlTarget});
  } else {
    record.SetServiceClassUUIDs(
        {bt::sdp::profile::kAVRemoteControl, bt::sdp::profile::kAVRemoteControlController});
  }
  record.AddProtocolDescriptor(ServiceRecord::kPrimaryProtocolList, bt::sdp::protocol::kL2CAP,
                               DataElement(bt::l2cap::kAVCTP));
  record.AddProtocolDescriptor(ServiceRecord::kPrimaryProtocolList, bt::sdp::protocol::kAVCTP,
                               DataElement(uint16_t{0x0104}));
  record.AddProfile(bt::sdp::profile::kAVRemoteControl, 1, 6);
  // Category 1, a player, and as a controller category 2, an amplifier's volume, too.
  record.SetAttribute(kRemoteFeatures,
                      DataElement(static_cast<uint16_t>(target ? 0x0001 : 0x0003)));
  return record;
}

// The record a headset finds this side's hands-free gateway by.
bt::sdp::ServiceRecord gatewayRecord() {
  using bt::sdp::DataElement;
  using bt::sdp::ServiceRecord;
  bt::sdp::ServiceRecord record;
  record.SetServiceClassUUIDs({bt::sdp::profile::kHandsfreeAudioGateway, kGenericAudio});
  record.AddProtocolDescriptor(ServiceRecord::kPrimaryProtocolList, bt::sdp::protocol::kL2CAP,
                               DataElement());
  record.AddProtocolDescriptor(ServiceRecord::kPrimaryProtocolList, bt::sdp::protocol::kRFCOMM,
                               DataElement(HeadsetPeer::kServer));
  record.AddProfile(bt::sdp::profile::kHandsfree, 1, 8);
  record.SetAttribute(kGatewayNetwork, DataElement(uint8_t{0}));
  record.SetAttribute(kGatewayFeatures, DataElement(kGatewayWide));
  return record;
}

// The serial channel a service is on, from its record's list of protocols: each is its identifier
// and what it needs, which for RFCOMM is the channel.
std::optional<uint8_t>
serialChannel(const std::map<bt::sdp::AttributeId, bt::sdp::DataElement> &record) {
  auto protocols = record.find(bt::sdp::kProtocolDescriptorList);
  if (protocols == record.end()) {
    return std::nullopt;
  }
  const bt::sdp::DataElement *protocol = nullptr;
  for (size_t index = 0; (protocol = protocols->second.At(index)); ++index) {
    const auto *name = protocol->At(0);
    const auto *channel = protocol->At(1);
    if (name && channel && (name->Get<bt::UUID>() == bt::sdp::protocol::kRFCOMM)) {
      return channel->Get<uint8_t>();
    }
  }
  return std::nullopt;
}

// Notes the service data a peer `serviceData`'s scan heard advertises for the UUIDs asked for.
void hear(Controller &controller, const bt::gap::Peer &peer) {
  if (!peer.le() || !peer.le()->parsed_advertising_data()) {
    return;
  }
  const auto &advertised = peer.le()->parsed_advertising_data()->get();
  auto carried = advertised.service_data_uuids();
  auto &listening = controller.listening;
  bool changed = false;
  for (auto uuid : listening.uuids) {
    bt::UUID full(uuid);
    if (!carried.contains(full)) {
      continue;
    }
    auto data = advertised.service_data(full).ToVector();
    auto &entry = listening.heard[{peer.identifier().value(), uuid}];
    entry.address = peer.address();
    entry.rssi = peer.rssi();
    if (entry.changed && (entry.data == data)) {
      continue;
    }
    entry.data = std::move(data);
    entry.changed = ++controller.heard;
    changed = true;
  }
  if (!changed) {
    return;
  }
  while (listening.heard.size() > kMostHeard) {
    listening.heard.erase(std::ranges::min_element(
        listening.heard, {}, [](const auto &entry) { return entry.second.changed; }));
  }
  controller.hearing.notify();
}

// Starts `serviceData`'s scan unless it runs, answering whether it does. Unlike the background
// scan, it is active and unfiltered, so it hears every advertiser.
base::Async<bool> listen(Controller &controller) {
  auto &listening = controller.listening;
  while (listening.starting) {
    co_await controller.hearing;
  }
  if (listening.session && listening.session->alive()) {
    co_return true;
  }
  if (!controller.initialized) {
    co_return false;
  }
  Busy busy(controller);
  listening.stop();
  listening.starting = true;
  auto started =
      std::make_shared<Answer<bt::gap::LowEnergyDiscoverySessionPtr>>(controller.executor);
  controller.adapter->le()->StartDiscovery(
      /*active=*/true, {}, [started](bt::gap::LowEnergyDiscoverySessionPtr session) {
        started->set(std::move(session));
      });
  auto session = co_await started->wait();
  listening.starting = false;
  controller.hearing.notify();
  if (!session || !controller.initialized) {
    co_return false;
  }
  session->SetResultCallback([&controller](const bt::gap::Peer &peer) { hear(controller, peer); });
  session->set_error_callback([&controller] { controller.hearing.notify(); });
  listening.session = std::move(session);
  co_return true;
}

// Ends `serviceData`'s scan once it has run kListenLinger past a reply, unless a call came since.
base::Task linger(Controller &controller, uint64_t replies) {
  auto timer = base::Timer::create();
  timer.setAfter(kListenLinger);
  (void)co_await base::Awaitable(controller.executor, timer.handle());
  auto &listening = controller.listening;
  if (!listening.waiting && (listening.replies == replies) && !listening.starting) {
    listening.stop();
  }
}

// Marks `expired` and wakes the calls waiting on `serviceData` once `wait` passes.
base::Task expire(Controller &controller, std::shared_ptr<bool> expired,
                  std::chrono::milliseconds wait) {
  auto timer = base::Timer::create();
  timer.setAfter(wait);
  (void)co_await base::Awaitable(controller.executor, timer.handle());
  *expired = true;
  controller.hearing.notify();
}

enum class Served { kServed, kInsecure, kNoHid };

// Takes a link to a peer: encrypts it, pairing at `level` if `pair` asked for that or else with the
// bond's key, then reads and subscribes to its HID service. A link it cannot serve is dropped,
// which disconnects it.
base::Async<Served> serve(Controller &controller, HidPeer &hid,
                          std::unique_ptr<bt::gap::LowEnergyConnectionHandle> link,
                          bt::sm::SecurityLevel level = bt::sm::SecurityLevel::kEncrypted) {
  auto id = hid.peer();
  hid.connection = std::move(link);
  hid.connection->set_closed_callback([&controller, &hid] {
    hid.detach();
    controller.changed();
    base::logInfo("%s: %s disconnected.", controller.name.c_str(), hid.name().c_str());
  });

  // What it calls itself, which its HID devices are described by, once the cache knows it.
  if (auto *peer = controller.adapter->peer_cache()->FindById(id); peer && peer->name()) {
    hid.setLabel(*peer->name());
  }

  auto secured = std::make_shared<Answer<bool>>(controller.executor);
  controller.adapter->le()->Pair(
      id, level, bt::sm::BondableMode::Bondable,
      [secured](bt::sm::Result<> status) { secured->set(status.is_ok()); });
  auto encrypted = co_await secured->wait();
  auto served = !encrypted                ? Served::kInsecure
                : (co_await hid.attach()) ? Served::kServed
                                          : Served::kNoHid;
  if (served != Served::kServed) {
    hid.detach();
    hid.connection.reset();
  }
  controller.changed();
  co_return served;
}

// Publishes a peer's HID devices under the controller, one for each function, once; they stay
// through disconnections.
base::Async<bool> publish(Controller &controller, HidPeer &hid) {
  if (!hid.device.empty()) {
    co_return true;
  }
  if (!hid.functions().started() || hid.functions().functions().empty()) {
    co_return false;
  }

  auto base = controller.name + "/" + hid.name();
  if (!(co_await hid.functions().publish(*controller.manager, controller.node, base))) {
    co_return false;
  }
  hid.device = base;
  controller.changed();
  co_return true;
}

// Withdraws a peer's published devices, so their class drivers let go of them, and ends the peer.
base::Async<bool> withdraw(Controller &controller, std::unique_ptr<HidPeer> hid) {
  bool withdrawn = true;
  for (auto deviceId : hid->functions().published()) {
    auto request = controller.manager->removeRequest();
    request.setDeviceId(deviceId);
    auto response = co_await request.send();
    if (!response.ok()) {
      withdrawn = false;
      base::logWarning("Withdrawing %s failed with %ld.", hid->name().c_str(),
                       static_cast<long>(response.status()));
    }
  }
  hid->end();
  controller.retired.push_back(std::move(hid));
  co_return withdrawn;
}

// A bonded peer Sapphire connected to again because it advertised. One whose bond was restored is
// published once it first connects.
base::Task reconnect(Controller &controller,
                     std::unique_ptr<bt::gap::LowEnergyConnectionHandle> link) {
  if (!controller.initialized) {
    co_return;
  }
  auto found = controller.peers.find(link->peer_identifier().value());
  if (found == controller.peers.end()) {
    // Not one this serves; disconnected, it is left alone when it next advertises.
    controller.adapter->le()->Disconnect(link->peer_identifier());
    co_return;
  }
  Busy busy(controller);
  auto &hid = *found->second;
  auto served = co_await serve(controller, hid, std::move(link));
  if (served == Served::kServed) {
    if (!hid.device.empty()) {
      base::logInfo("%s: %s connected again.", controller.name.c_str(), hid.name().c_str());
    } else if (co_await publish(controller, hid)) {
      base::logInfo("%s: %s connected with its restored bond, published as %s.",
                    controller.name.c_str(), hid.name().c_str(), hid.device.c_str());
    }
  } else {
    base::logWarning("%s: %s reconnected, but %s.", controller.name.c_str(), hid.name().c_str(),
                     served == Served::kInsecure ? "would not encrypt with its bond"
                                                 : "its HID service could not be read");
  }
}

// Gives Sapphire bonds made before it was last brought up, and serves each peer when it reconnects.
// A peer a scan heard is in the cache unbonded, and makes way for its bond; one already bonded is
// left alone. Answers how many were restored.
unsigned restoreBonds(Controller &controller, std::vector<bt::gap::BondingData> bonds) {
  auto *cache = controller.adapter->peer_cache();
  unsigned restored = 0;
  for (auto &data : bonds) {
    if (auto *held = cache->FindByAddress(data.address)) {
      if (held->bonded() || !cache->RemoveDisconnectedPeer(held->identifier())) {
        continue;
      }
    }
    auto id = data.identifier;
    auto name = addressName(data.address);
    auto classic = data.bredr_link_key.has_value();
    if (!controller.adapter->AddBondedPeer(std::move(data))) {
      base::logWarning("%s would not take back its bond with %s.", controller.name.c_str(),
                       name.c_str());
      continue;
    }
    if (classic) {
      (void)sinkFor(controller, id, name);
      controller.executor.spawn(publishSink(controller, id));
    } else {
      controller.peers[id.value()] = controller.peerFor(id, std::move(name));
    }
    ++restored;
  }
  if (restored) {
    base::logInfo("%s: restored %u bond(s).", controller.name.c_str(), restored);
    controller.changed();
  }
  return restored;
}

// Gets a controller's firmware running. A PCIe controller is started, unless its firmware runs
// healthy, and an Intel one's firmware is loaded, unless it already runs. Where that fails, a PCIe
// controller is started and loaded once more, as Linux does for Intel's.
base::Async<bool> startFirmware(Controller &controller) {
  for (int tries = 0; tries < (controller.pcie ? 2 : 1); ++tries) {
    auto runs = !controller.pcie || ((tries == 0) && controller.pcie->running()) ||
                co_await controller.pcie->start();
    if (runs && (!controller.intel ||
                 co_await loadIntelFirmware(*controller.intel, controller.intelSetup))) {
      co_return true;
    }
  }
  co_return false;
}

// Tells Classic peers what this is: the computer's name, and that it is a laptop.
void introduce(Controller &controller) {
  char name[HOST_NAME_MAX + 1] = {};
  if ((gethostname(name, sizeof(name) - 1) == 0) && name[0]) {
    controller.adapter->SetLocalName(name, [](const bt::hci::Result<> &) {});
  }
  controller.adapter->SetDeviceClass(bt::DeviceClass(kLaptopClass),
                                     [](const bt::hci::Result<> &) {});
}

// Makes Sapphire's transport, GATT and adapter over the controller's link, and has Sapphire reset
// the controller, read what it supports and bring up L2CAP, GATT and the LE and BR/EDR managers.
// Its firmware is running first.
base::Async<bool> bringUp(Controller &controller) {
  controller.failed = false;
  if (!(co_await startFirmware(controller))) {
    base::logError("%s has no firmware running; it is left alone.", controller.name.c_str());
    controller.failed = true;
    co_return false;
  }
  controller.hci = std::make_unique<bt::hci::Transport>(
      std::make_unique<LentController>(*controller.link), controller.dispatcher, controller.leases);
  controller.gatt = bt::gatt::GATT::Create();
  controller.adapter = bt::gap::Adapter::Create(
      controller.dispatcher, controller.hci->GetWeakPtr(), controller.gatt->GetWeakPtr(),
      bt::gap::Adapter::Config(), controller.leases, std::nullopt);
  if (!controller.adapter) {
    base::logError("Sapphire would not make an adapter for %s.", controller.name.c_str());
    controller.failed = true;
    co_return false;
  }

  auto *bound = &controller;
  auto started = controller.adapter->Initialize(
      [bound](bool success) {
        if (!success) {
          bound->failed = true;
          base::logError("%s did not come up.", bound->name.c_str());
          bound->ready.notify();
          return;
        }
        bound->initialized = true;
        bound->adapter->SetPairingDelegate(bound->agent.GetWeakPtr());
        bound->adapter->set_auto_connect_callback(
            [bound](std::unique_ptr<bt::gap::LowEnergyConnectionHandle> link) {
              bound->executor.spawn(reconnect(*bound, std::move(link)));
            });
        bound->adapter->peer_cache()->set_peer_bonded_callback(
            [bound](const bt::gap::Peer &) { bound->changed(); });
        bound->adapter->peer_cache()->add_peer_updated_callback(
            [bound](const bt::gap::Peer &peer) { classicChanged(*bound, peer); });
        if (auto *classic = bound->adapter->bredr()) {
          introduce(*bound);
          classic->AddServiceSearch(
              bt::sdp::profile::kAudioSink, {bt::sdp::kServiceClassIdList},
              [bound](bt::PeerId, const auto &) { bound->services.notify(); });
          // Without a way to carry voice, a headset's microphone is not looked for.
          auto voice = bound->hci->sco_data_channel() != nullptr;
          if (voice) {
            classic->AddServiceSearch(
                bt::sdp::profile::kHandsfree,
                {bt::sdp::kServiceClassIdList, bt::sdp::kProtocolDescriptorList},
                [bound](bt::PeerId id, const auto &record) {
                  auto sink = bound->sinks.find(id.value());
                  if (auto channel = serialChannel(record);
                      channel && (sink != bound->sinks.end())) {
                    sink->second.audio->headset().found(*channel);
                  }
                });
          } else {
            base::logWarning("%s carries no voice; headsets' microphones will not work.",
                             bound->name.c_str());
          }
          std::vector<bt::sdp::ServiceRecord> records;
          records.push_back(sourceRecord());
          if (!classic->RegisterService(std::move(records), kStreamChannel,
                                        [bound](bt::l2cap::Channel::WeakPtr channel, const auto &) {
                                          if (auto *audio = openedBy(*bound, channel)) {
                                            audio->take(std::move(channel));
                                          }
                                        })) {
            base::logWarning("%s cannot offer its audio source; headphones that connect by "
                             "themselves may not find it.",
                             bound->name.c_str());
          }
          records.clear();
          records.push_back(remoteRecord(/*target=*/true));
          records.push_back(remoteRecord(/*target=*/false));
          if (!classic->RegisterService(std::move(records), kStreamChannel,
                                        [bound](bt::l2cap::Channel::WeakPtr channel, const auto &) {
                                          if (auto *audio = openedBy(*bound, channel)) {
                                            audio->remote().take(std::move(channel));
                                          }
                                        })) {
            base::logWarning(
                "%s cannot offer its remote control; headphones' buttons may not work.",
                bound->name.c_str());
          }
          records.clear();
          records.push_back(gatewayRecord());
          if (voice &&
              !classic->RegisterService(std::move(records), kStreamChannel,
                                        [bound](bt::l2cap::Channel::WeakPtr channel, const auto &) {
                                          if (auto *audio = openedBy(*bound, channel)) {
                                            audio->headset().take(std::move(channel));
                                          }
                                        })) {
            base::logWarning("%s cannot offer its hands-free service; headsets that connect by "
                             "themselves may not find it.",
                             bound->name.c_str());
          }
        }
        const auto &state = bound->adapter->state();
        base::logInfo("Took %s: Bluetooth controller %s, HCI version %u%s%s.", bound->name.c_str(),
                      bt::DeviceAddress(bt::DeviceAddress::Type::kBREDR, state.controller_address)
                          .ToString()
                          .c_str(),
                      static_cast<unsigned>(state.hci_version),
                      state.IsLowEnergySupported() ? ", LE" : "",
                      state.IsBREDRSupported() ? ", BR/EDR" : "");
        bound->ready.notify();
      },
      [bound] { base::logWarning("%s's transport closed.", bound->name.c_str()); });
  if (!started) {
    base::logError("Sapphire would not start %s.", controller.name.c_str());
    controller.failed = true;
    co_return false;
  }
  while (!controller.initialized && !controller.failed) {
    co_await controller.ready;
  }
  co_return controller.initialized;
}

// Turns the controller off: withdraws its peers' devices, resets it, which ends its scans and drops
// its links, and drops Sapphire's objects, and with them every bond. The link stays, for the next
// bring-up. `reset` is false for a controller something else already reset.
base::Async<bool> bringDown(Controller &controller, bool reset = true) {
  controller.initialized = false;
  controller.ready.notify();
  while (controller.busy) {
    co_await controller.idle;
  }

  for (auto &entry : std::exchange(controller.peers, {})) {
    (void)co_await withdraw(controller, std::move(entry.second));
  }
  for (auto &entry : std::exchange(controller.sinks, {})) {
    (void)co_await withdraw(controller, std::move(entry.second));
  }
  controller.connectable = false;
  controller.connectableChanging = false;
  if (!controller.pairing.empty()) {
    controller.pairing.clear();
    controller.promptsChanged();
  }
  controller.background.reset();
  controller.listening.stop();
  controller.hearing.notify();

  if (reset && controller.hci && controller.hci->command_channel()) {
    auto reset = std::make_shared<Answer<bool>>(controller.executor);
    auto sent = controller.hci->command_channel()->SendCommand(
        bt::hci::CommandPacket::New<pw::bluetooth::emboss::ResetCommandWriter>(
            bt::hci_spec::kReset),
        [reset](auto, const bt::hci::EventPacket &) { reset->offer(true); });
    if (sent.ok()) {
      controller.executor.spawn(giveUp(controller.executor, reset, kResetWait));
      if (!co_await reset->wait()) {
        base::logWarning("%s did not answer its reset.", controller.name.c_str());
      }
    }
  }

  controller.adapter.reset();
  controller.gatt.reset();
  controller.link->Close([](pw::Status) {});
  controller.hci.reset();
  controller.failed = false;
  controller.changed();
  controller.reap();
  base::logInfo("%s is off.", controller.name.c_str());
  co_return true;
}

// A controller something else reset, as waking resets a USB controller, or that lost its firmware:
// Sapphire is made afresh over it, its firmware loaded again, and the bonds
// Sapphire held handed back, so its peers reconnect as they would have, under devices published
// anew. `why` says what happened, after the controller's name. Nothing is brought up for one that
// was off.
base::Task bringUpAgain(Controller &controller, const char *why) {
  while (controller.changing) {
    co_await controller.ready;
  }
  if (!controller.adapter) {
    co_return;
  }
  std::vector<bt::gap::BondingData> bonds;
  std::vector<bt::PeerId> joined;
  if (controller.initialized) {
    for (const auto &[identifier, sink] : controller.sinks) {
      if (sink.connected) {
        joined.push_back(bt::PeerId(identifier));
      }
    }
    controller.adapter->peer_cache()->ForEach([&bonds](const bt::gap::Peer &peer) {
      if (hasLinkKey(peer) || hasLongTermBond(peer)) {
        bt::gap::BondingData data;
        data.identifier = peer.identifier();
        data.address = peer.address();
        if (auto name = peer.name()) {
          data.name = *name;
        }
        if (hasLinkKey(peer)) {
          data.address = peer.bredr()->address();
          data.device_class = peer.bredr()->device_class();
          data.bredr_link_key = peer.bredr()->link_key();
        } else {
          data.le_pairing_data = *peer.le()->bond_data();
        }
        bonds.push_back(std::move(data));
      }
    });
  }
  base::logInfo("%s %s; bringing it up again with %zu bond(s).", controller.name.c_str(), why,
                bonds.size());

  controller.changing = true;
  (void)co_await bringDown(controller, /*reset=*/false);
  if (co_await bringUp(controller)) {
    (void)restoreBonds(controller, std::move(bonds));
    controller.executor.spawn(rejoin(controller, std::move(joined)));
  }
  controller.changing = false;
  controller.ready.notify();
}

// A PCIe controller's fault while it was up. One in a bring-up fails that bring-up instead.
void faulted(Controller &controller) {
  if (!controller.initialized || controller.changing) {
    return;
  }
  auto now = std::chrono::steady_clock::now();
  if (controller.recovered && (now - *controller.recovered < kRecoveryWindow)) {
    base::logError("%s faulted again; it is left off.", controller.name.c_str());
    controller.executor.spawn([](Controller &controller) -> base::Task {
      while (controller.changing) {
        co_await controller.ready;
      }
      controller.changing = true;
      (void)co_await bringDown(controller, /*reset=*/false);
      controller.changing = false;
      controller.ready.notify();
    }(controller));
    return;
  }
  controller.recovered = now;
  controller.executor.spawn(bringUpAgain(controller, "faulted"));
}

// Answers whether a PCIe controller came back from a suspend, or else brings it up again.
base::Task wakePcie(Controller &controller) {
  auto woke = co_await controller.pcie->wake();
  controller.suspended = false;
  if (woke) {
    keepConnectable(controller);
  } else {
    controller.executor.spawn(bringUpAgain(controller, "did not come back from the suspend"));
  }
}

// The link drive strength the machine's firmware sets for an Intel controller in its chipset, or
// zero, which leaves the controller's own, where it sets none.
base::Async<uint32_t> readDsbr(base::Executor &executor) {
  auto channel = co_await drivers::openFirmware(executor);
  if (!channel.valid()) {
    co_return 0;
  }
  base::rpc::Client transport(executor, std::move(channel), rpc::Acpi::kInterfaceId);
  rpc::Acpi::Client firmware(transport);
  transport.start();
  auto request = firmware.variableRequest();
  request.setName(kDsbrVariable);
  request.setVendor(kDsbrVendor);
  auto answer = co_await request.send();
  transport.stop();
  if (!answer.ok()) {
    co_return 0;
  }
  auto value = answer.results().getValue();
  if (value.size() != 5) {
    base::logWarning("Not using %s: it is %zu bytes.", kDsbrVariable, value.size());
    co_return 0;
  }
  co_return static_cast<uint32_t>(value[1] | (value[2] << 8) | (value[3] << 16) |
                                  (static_cast<uint32_t>(value[4]) << 24));
}
} // namespace

// The controller, as the class `bluetooth` reaches it.
class BluetoothService : public rpc::Bluetooth::Service {
public:
  explicit BluetoothService(Controller &controller) : controller_(controller) {}

  base::rpc::Handled describe(DescribeContext context) override {
    while (controller_.changing ||
           (controller_.adapter && !controller_.initialized && !controller_.failed)) {
      co_await controller_.ready;
    }
    if (!controller_.initialized) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    const auto &state = controller_.adapter->state();
    fillAddress(context.results().initAddress(), state.controller_address, false);
    context.results().setVersion(static_cast<uint8_t>(state.hci_version));
    context.results().setLowEnergy(state.IsLowEnergySupported());
    context.results().setClassic(state.IsBREDRSupported());
    context.reply();
    co_return;
  }

  base::rpc::Handled scan(ScanContext context) override {
    if (!controller_.initialized) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    // The session lives as long as this request; dropping it stops discovery, and turning the
    // controller off ends it. Peers heard are kept by identifier, so a peer advertising many times
    // is one result.
    struct Scan {
      bt::gap::LowEnergyDiscoverySessionPtr session;
      std::unique_ptr<bt::gap::BrEdrDiscoverySession> inquiry;
      bool over = false;
      bool answered = false;
      std::set<uint64_t> heard;
    };
    auto scan = std::make_shared<Scan>();
    base::Waiters started(controller_.executor);
    controller_.adapter->le()->StartDiscovery(
        /*active=*/true, {}, [scan, &started](bt::gap::LowEnergyDiscoverySessionPtr session) {
          scan->session = std::move(session);
          scan->answered = true;
          started.notify();
        });
    while (!scan->answered) {
      co_await started;
    }
    if (!scan->session) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    scan->session->SetResultCallback(
        [scan](const bt::gap::Peer &peer) { scan->heard.insert(peer.identifier().value()); });
    // A controller that will not inquire while it scans still hears LE peers.
    if (auto *classic = controller_.adapter->bredr()) {
      classic->RequestDiscovery([scan](const bt::hci::Result<> &status, auto session) {
        if (status.is_error() || scan->over) {
          return;
        }
        session->set_result_callback([scan = std::weak_ptr(scan)](const bt::gap::Peer &peer) {
          if (auto held = scan.lock()) {
            held->heard.insert(peer.identifier().value());
          }
        });
        scan->inquiry = std::move(session);
      });
    }

    auto timer = base::Timer::create();
    timer.setAfter(
        std::chrono::milliseconds(std::min(context.params().getMilliseconds(), kLongestScan)));
    (void)co_await base::Awaitable(controller_.executor, timer.handle());
    scan->session.reset();
    scan->inquiry.reset();
    scan->over = true;
    if (!controller_.initialized) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    // The peer cache owns the peers; one forgotten meanwhile is left out.
    auto *cache = controller_.adapter->peer_cache();
    std::vector<const bt::gap::Peer *> peers;
    for (auto identifier : scan->heard) {
      if (auto *peer = cache->FindById(bt::PeerId(identifier))) {
        peers.push_back(peer);
      }
    }
    auto list = context.results().initPeers(static_cast<unsigned>(peers.size()));
    for (unsigned i = 0; i < peers.size(); ++i) {
      const auto &peer = *peers[i];
      fillAddress(list[i].initAddress(), peer.address());
      if (auto name = peer.name()) {
        list[i].setName(name->c_str());
      }
      list[i].setRssi(peer.rssi());
      list[i].setAppearance(appearanceOf(peer));
      list[i].setConnectable(peer.connectable());
      if (peer.bredr() && peer.bredr()->device_class()) {
        list[i].setDeviceClass(peer.bredr()->device_class()->to_int());
      }
      std::vector<uint16_t> services;
      if (peer.le() && peer.le()->parsed_advertising_data()) {
        for (const auto &uuid : peer.le()->parsed_advertising_data()->get().service_uuids()) {
          if (auto shortened = uuid.As16Bit()) {
            services.push_back(*shortened);
          }
        }
      }
      std::ranges::sort(services);
      auto listed = list[i].initServices(static_cast<unsigned>(services.size()));
      for (unsigned j = 0; j < services.size(); ++j) {
        listed.set(j, services[j]);
      }
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled pair(PairContext context) override {
    if (!controller_.initialized) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    auto address = peerAddress(context.params().getAddress());
    if (!address) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto *peer = controller_.adapter->peer_cache()->FindByAddress(*address);
    if (!peer) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto id = peer->identifier();
    auto bonded = peer->bonded();
    // A keyboard can always type a passkey, so it must: a peer that says it is one and offers Just
    // Works, which protects against eavesdropping but not impersonation, is refused.
    auto level = (appearanceOf(*peer) == kKeyboardAppearance)
                     ? bt::sm::SecurityLevel::kAuthenticated
                     : bt::sm::SecurityLevel::kEncrypted;
    auto peerName = peer->name() ? *peer->name() : addressName(*address);
    Busy busy(controller_);
    controller_.reap();
    if (isAudio(*peer)) {
      auto status = co_await pairSink(id, *address, std::move(peerName), bonded);
      if (status != SystemCallError::kSuccess) {
        context.fail(status);
        co_return;
      }
      context.reply();
      co_return;
    }

    auto connected = std::make_shared<Answer<std::unique_ptr<bt::gap::LowEnergyConnectionHandle>>>(
        controller_.executor);
    controller_.adapter->le()->Connect(
        id,
        [connected](bt::gap::Adapter::LowEnergy::ConnectionResult result) {
          connected->set(result.is_ok() ? std::move(result.value()) : nullptr);
        },
        bt::gap::LowEnergyConnectionOptions());
    auto link = co_await connected->wait();
    if (!link) {
      context.fail(SystemCallError::kTimedOut);
      co_return;
    }

    auto &slot = controller_.peers[id.value()];
    if (!slot) {
      slot = controller_.peerFor(id, addressName(*address));
    }
    auto &hid = *slot;
    controller_.pairing.insert_or_assign(id.value(), Pairing{*address, peerName});
    auto served = co_await serve(controller_, hid, std::move(link), level);
    auto refused = controller_.endPairing(id);
    if (served != Served::kServed) {
      // A peer never published is not one this serves, so it is not taken back if it reconnects.
      if (hid.device.empty()) {
        controller_.peers.erase(id.value());
      }
      // Nor is a bond the pairing made with a peer this cannot serve, such as one with no HID
      // service, kept: it would connect again whenever the peer advertised, only to be dropped.
      if (!bonded && controller_.adapter->peer_cache()->FindById(id)) {
        controller_.adapter->le()->Disconnect(id);
        if (!controller_.adapter->peer_cache()->RemoveDisconnectedPeer(id)) {
          base::logWarning("%s could not drop the bond with peer %s.", controller_.name.c_str(),
                           bt_str(id));
        }
      }
      controller_.changed();
      context.fail(refused                       ? SystemCallError::kCanceled
                   : served == Served::kInsecure ? SystemCallError::kAccessDenied
                                                 : SystemCallError::kBadFormat);
      co_return;
    }
    controller_.changed();
    if (!(co_await publish(controller_, hid))) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    base::logInfo("%s: paired with %s, published as %s.", controller_.name.c_str(),
                  hid.name().c_str(), hid.device.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled devices(DevicesContext context) override {
    auto since = context.params().getSince();
    while (since && (since == controller_.generation)) {
      co_await controller_.changes;
    }
    context.results().setGeneration(controller_.generation);
    auto *cache = controller_.initialized ? controller_.adapter->peer_cache() : nullptr;
    // One still pairing for the first time is not a device yet.
    auto held = [](const auto &entry) { return !entry.second.device.empty(); };
    auto list = context.results().initDevices(
        static_cast<unsigned>(controller_.peers.size() +
                              static_cast<size_t>(std::ranges::count_if(controller_.sinks, held))));
    unsigned i = 0;
    for (const auto &each : controller_.sinks) {
      if (!held(each)) {
        continue;
      }
      const auto &[identifier, sink] = each;
      auto entry = list[i++];
      if (auto *peer = cache ? cache->FindById(bt::PeerId(identifier)) : nullptr) {
        fillAddress(entry.initAddress(), peer->address());
        if (auto name = peer->name()) {
          entry.setName(name->c_str());
        }
        entry.setBonded(peer->bonded());
      }
      entry.setConnected(sink.connected);
      entry.setDevice(sink.device.c_str());
      entry.setAudio(true);
    }
    for (const auto &[identifier, hid] : controller_.peers) {
      auto entry = list[i++];
      if (auto *peer = cache ? cache->FindById(bt::PeerId(identifier)) : nullptr) {
        fillAddress(entry.initAddress(), peer->address());
        if (auto name = peer->name()) {
          entry.setName(name->c_str());
        }
        entry.setBonded(peer->bonded());
      }
      entry.setConnected(hid->connected());
      entry.setDevice(hid->device.c_str());
      entry.setReports(hid->received());
      entry.setBattery(static_cast<int8_t>(hid->battery()));
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled bonds(BondsContext context) override {
    auto since = context.params().getSince();
    while (since && (since == controller_.generation)) {
      co_await controller_.changes;
    }
    // A bond `pair` is still making is left out until it answers, since one with a peer it
    // cannot serve is dropped.
    std::vector<const bt::gap::Peer *> bonded;
    if (controller_.initialized) {
      controller_.adapter->peer_cache()->ForEach([this, &bonded](const bt::gap::Peer &peer) {
        if ((hasLinkKey(peer) || hasLongTermBond(peer)) &&
            !controller_.pairing.contains(peer.identifier().value())) {
          bonded.push_back(&peer);
        }
      });
    }
    context.results().setGeneration(controller_.generation);
    auto list = context.results().initBonds(static_cast<unsigned>(bonded.size()));
    for (unsigned i = 0; i < bonded.size(); ++i) {
      fillBond(list[i], *bonded[i]);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled restore(RestoreContext context) override {
    while (controller_.changing ||
           (!controller_.initialized && !controller_.failed && controller_.adapter)) {
      co_await controller_.ready;
    }
    if (!controller_.initialized) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    std::vector<bt::gap::BondingData> bonds;
    for (auto bond : context.params().getBonds()) {
      auto data = readBond(bond);
      if (!data) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
      bonds.push_back(std::move(*data));
    }

    (void)restoreBonds(controller_, std::move(bonds));
    context.reply();
    co_return;
  }

  base::rpc::Handled forget(ForgetContext context) override {
    if (!controller_.initialized) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    auto address = peerAddress(context.params().getAddress());
    if (!address) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto *peer = controller_.adapter->peer_cache()->FindByAddress(*address);
    if (!peer) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto id = peer->identifier();
    Busy busy(controller_);
    if (auto found = controller_.peers.find(id.value()); found != controller_.peers.end()) {
      auto hid = std::move(found->second);
      controller_.peers.erase(found);
      (void)co_await withdraw(controller_, std::move(hid));
    }

    if (auto found = controller_.sinks.find(id.value()); found != controller_.sinks.end()) {
      auto sink = std::move(found->second);
      controller_.sinks.erase(found);
      (void)co_await withdraw(controller_, std::move(sink));
    }

    // Turning off waits for this, so Sapphire's objects are still here.
    disconnect(id);
    if (!controller_.adapter->peer_cache()->RemoveDisconnectedPeer(id)) {
      base::logWarning("%s could not drop peer %s.", controller_.name.c_str(), bt_str(id));
    }
    base::logInfo("%s: forgot %s.", controller_.name.c_str(), addressName(*address).c_str());
    controller_.changed();
    controller_.reap();
    context.reply();
    co_return;
  }

  base::rpc::Handled connect(ConnectContext context) override {
    auto error = SystemCallError::kSuccess;
    if (auto id = sinkNamed(context.params().getAddress(), error)) {
      if (co_await join(controller_, *id, /*ours=*/true)) {
        context.reply();
        co_return;
      }
      error = SystemCallError::kTimedOut;
    }
    context.fail(error);
  }

  base::rpc::Handled disconnect(DisconnectContext context) override {
    auto error = SystemCallError::kSuccess;
    if (auto id = sinkNamed(context.params().getAddress(), error)) {
      if (co_await part(controller_, *id)) {
        context.reply();
        co_return;
      }
      error = SystemCallError::kTimedOut;
    }
    context.fail(error);
  }

  base::rpc::Handled buttons(ButtonsContext context) override {
    auto since = context.params().getSince();
    while (since == controller_.pressed) {
      co_await controller_.buttonPressed;
    }
    auto now = controller_.pressed;
    auto count =
        since && (since < now) ? std::min<uint64_t>(now - since, controller_.buttons.size()) : 0;
    context.results().setGeneration(now);
    auto list = context.results().initButtons(static_cast<unsigned>(count));
    for (unsigned i = 0; i < count; ++i) {
      // In the order of BluetoothButton.
      list.set(i, static_cast<::BluetoothButton>(
                      controller_.buttons[controller_.buttons.size() - count + i]));
    }
    context.reply();
  }

  base::rpc::Handled setPlaying(SetPlayingContext context) override {
    controller_.playing = context.params().getPlaying();
    for (auto &[identifier, sink] : controller_.sinks) {
      sink.audio->remote().setPlayback(playbackOf(controller_));
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled setPowered(SetPoweredContext context) override {
    auto on = context.params().getOn();
    while (controller_.changing) {
      co_await controller_.ready;
    }
    controller_.changing = true;
    if (!on && controller_.adapter) {
      (void)co_await bringDown(controller_);
    } else if (on && !controller_.adapter) {
      (void)co_await bringUp(controller_);
    }
    controller_.changing = false;
    controller_.ready.notify();
    if (on && !controller_.initialized) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled prompts(PromptsContext context) override {
    auto since = context.params().getSince();
    while (since && (since == controller_.prompted)) {
      co_await controller_.prompts;
    }
    std::vector<const Pairing *> waiting;
    for (const auto &[identifier, pairing] : controller_.pairing) {
      if (pairing.passkey) {
        waiting.push_back(&pairing);
      }
    }
    context.results().setGeneration(controller_.prompted);
    auto list = context.results().initPrompts(static_cast<unsigned>(waiting.size()));
    for (unsigned i = 0; i < waiting.size(); ++i) {
      fillAddress(list[i].initAddress(), waiting[i]->address);
      list[i].setName(waiting[i]->name.c_str());
      list[i].setPasskey(*waiting[i]->passkey);
      list[i].setCompare(waiting[i]->compare);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled answer(AnswerContext context) override {
    auto address = peerAddress(context.params().getAddress());
    if (!address) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto found = std::ranges::find_if(controller_.pairing, [&](const auto &entry) {
      return entry.second.passkey && (entry.second.address == *address);
    });
    if (found == controller_.pairing.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto id = bt::PeerId(found->first);
    auto &pairing = found->second;
    auto accept = context.params().getAccept();
    pairing.refused = !accept;
    base::logInfo("%s: the person %s the pairing with %s.", controller_.name.c_str(),
                  accept ? "confirmed" : "refused", pairing.name.c_str());
    if (pairing.confirm) {
      // Answered, the comparison has nothing more to show.
      auto confirm = std::move(pairing.confirm);
      pairing.confirm = nullptr;
      pairing.passkey.reset();
      controller_.promptsChanged();
      confirm(accept);
    } else if (!accept) {
      // A passkey typed on the peer has no answer here, so the pairing ends with the link, which
      // fails the pairing and drops any bond it made.
      disconnect(id);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled serviceData(ServiceDataContext context) override {
    auto uuids = context.params().getUuids();
    if (!uuids.size() || (uuids.size() > kMostListenedUuids)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (!controller_.initialized) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    // Counted while it waits; each reply, or failure, lets the scan linger for the next call.
    struct Waiting {
      explicit Waiting(Controller &controller) : controller(controller) {
        ++controller.listening.waiting;
      }
      ~Waiting() {
        --controller.listening.waiting;
        controller.executor.spawn(linger(controller, ++controller.listening.replies));
      }
      Controller &controller;
    } waiting(controller_);

    std::set<uint16_t> asked(uuids.begin(), uuids.end());
    controller_.listening.uuids.insert(asked.begin(), asked.end());
    if (!co_await listen(controller_)) {
      context.fail(controller_.initialized ? SystemCallError::kUnexpected
                                           : SystemCallError::kNotReady);
      co_return;
    }

    auto since = context.params().getSince();
    if (since && (since == controller_.heard)) {
      auto expired = std::make_shared<bool>(false);
      controller_.executor.spawn(expire(
          controller_, expired,
          std::chrono::milliseconds(std::min(context.params().getMilliseconds(), kLongestScan))));
      while ((since == controller_.heard) && !*expired && controller_.initialized &&
             controller_.listening.session && controller_.listening.session->alive()) {
        co_await controller_.hearing;
      }
    }
    if (!controller_.initialized) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    std::vector<std::pair<const HeardData *, uint16_t>> heard;
    for (const auto &[key, entry] : controller_.listening.heard) {
      if (asked.contains(key.second)) {
        heard.emplace_back(&entry, key.second);
      }
    }
    std::ranges::sort(heard, {}, [](const auto &entry) { return entry.first->changed; });
    context.results().setGeneration(controller_.heard);
    auto list = context.results().initHeard(static_cast<unsigned>(heard.size()));
    for (unsigned i = 0; i < heard.size(); ++i) {
      const auto &[entry, uuid] = heard[i];
      fillAddress(list[i].initAddress(), entry->address);
      list[i].setUuid(uuid);
      list[i].setData(kj::arrayPtr(entry->data.data(), entry->data.size()));
      list[i].setRssi(entry->rssi);
    }
    context.reply();
    co_return;
  }

  // The transport keeps it, since it holds across turning the controller off and on.
  base::rpc::Handled setSuspend(SetSuspendContext context) override {
    if (controller_.usb) {
      controller_.usb->setSuspendConnected(context.params().getWhen() ==
                                           ::Bluetooth::Suspend::WHEN_IDLE);
    }
    context.reply();
    co_return;
  }

private:
  // The sink a caller names by its address, or why there is none.
  std::optional<bt::PeerId> sinkNamed(::BluetoothAddress::Reader named, SystemCallError &error) {
    if (!controller_.initialized) {
      error = SystemCallError::kNotReady;
      return std::nullopt;
    }
    auto address = peerAddress(named);
    if (!address) {
      error = SystemCallError::kInvalid;
      return std::nullopt;
    }
    auto *peer = controller_.adapter->peer_cache()->FindByAddress(*address);
    if (!peer || !controller_.sinks.contains(peer->identifier().value())) {
      error = SystemCallError::kNotFound;
      return std::nullopt;
    }
    return peer->identifier();
  }

  void disconnect(bt::PeerId id) {
    controller_.adapter->le()->Disconnect(id);
    if (auto *classic = controller_.adapter->bredr()) {
      (void)classic->Disconnect(id, bt::gap::DisconnectReason::kApiRequest);
    }
  }

  // Pairs with an audio device over Classic and keeps it as a sink. One that fails, or offers no
  // A2DP sink, is disconnected and a bond the pairing made with it dropped.
  base::Async<SystemCallError> pairSink(bt::PeerId id, bt::DeviceAddress address, std::string name,
                                        bool bonded) {
    auto held = controller_.sinks.contains(id.value());
    controller_.pairing.insert_or_assign(id.value(), Pairing{address, std::move(name)});
    // Made first, since headphones may ask for their stream as soon as they are paired.
    sinkFor(controller_, id, addressName(address)).securing = true;
    auto status = SystemCallError::kSuccess;
    if (!(co_await connectClassic(controller_, id))) {
      status = SystemCallError::kTimedOut;
    } else if (!(co_await encryptClassic(controller_, id))) {
      status = SystemCallError::kAccessDenied;
    } else if (!(co_await offersSink(controller_, id))) {
      status = SystemCallError::kBadFormat;
    }
    if (controller_.endPairing(id)) {
      status = SystemCallError::kCanceled;
    }
    auto found = controller_.sinks.find(id.value());
    if (found == controller_.sinks.end()) {
      status = SystemCallError::kCanceled;
    } else {
      found->second.securing = false;
    }
    if (status == SystemCallError::kSuccess) {
      auto &sink = found->second;
      sink.connected = true;
      if (auto *peer = controller_.adapter->peer_cache()->FindById(id); peer && peer->name()) {
        sink.audio->setLabel(*peer->name());
      }
      base::logInfo("%s: paired with %s, an audio device.", controller_.name.c_str(),
                    sink.name.c_str());
      sink.audio->attach(/*ours=*/true);
      controller_.executor.spawn(publishSink(controller_, id));
    } else {
      if (!held && (found != controller_.sinks.end())) {
        auto sink = std::move(found->second);
        controller_.sinks.erase(found);
        (void)co_await withdraw(controller_, std::move(sink));
      }
      disconnect(id);
      if (!bonded && !controller_.adapter->peer_cache()->RemoveDisconnectedPeer(id)) {
        base::logWarning("%s could not drop the bond with peer %s.", controller_.name.c_str(),
                         bt_str(id));
      }
    }
    controller_.changed();
    co_return status;
  }

  Controller &controller_;
};

class ControllerProvider : public rpc::DeviceProvider::Service {
public:
  explicit ControllerProvider(Controller &controller)
      : controller_(controller), service_(controller) {}

  // The controller is opened as `bluetooth`, a peer's function by its `hid` name, and a sink by its
  // `audio-output` name or, for its microphone, its `audio-input` one.
  base::rpc::Handled connect(ConnectContext context) override {
    auto child = context.params().getChild();
    if (child) {
      for (auto &[id, hid] : controller_.peers) {
        if (hid->functions().publishedAs(child)) {
          (void)hid->functions().connect(child, context.paramHandles.client.take());
          context.reply();
          co_return;
        }
      }
      for (;;) {
        for (auto &[id, sink] : controller_.sinks) {
          if (sink.audio->device == child) {
            if (context.params().getClass() == kInputClass) {
              sink.audio->headset().open(context.paramHandles.client.take());
            } else {
              sink.audio->connect(context.paramHandles.client.take());
            }
            context.reply();
            co_return;
          }
        }
        if (!controller_.publishing) {
          break;
        }
        co_await controller_.published;
      }
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto server = std::make_unique<rpc::Bluetooth::Server>(
        controller_.executor, context.paramHandles.client.take(), service_);
    server->start();
    controller_.callers.push_back(std::move(server));
    context.reply();
    co_return;
  }

  // Sapphire's work waits on its transport, which holds across a suspend: a serial port's bus
  // keeps its bytes, the USB controller keeps the transport's reads pending, and the PCIe transport
  // holds its packets. Waking resets a USB controller, though, so resume brings it up again. A PCIe
  // controller is asked into D3 and back, and brought up again if it does not come back, as after
  // a suspend to RAM, which takes its power.
  //
  // Sinks are disconnected first, so headphones are free for another device while the computer
  // sleeps. They are not connected to again on waking, since they may be playing for it.
  base::rpc::Handled suspend(SuspendContext context) override {
    while (controller_.changing) {
      co_await controller_.ready;
    }
    if (controller_.initialized && !(co_await release(controller_))) {
      base::logWarning("%s: an audio device did not disconnect before the suspend.",
                       controller_.name.c_str());
    }
    if (controller_.pcie) {
      (void)co_await controller_.pcie->sleep(context.params().getIdle());
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    context.reply();
    if (controller_.pcie) {
      controller_.executor.spawn(wakePcie(controller_));
      co_return;
    }
    controller_.suspended = false;
    if (controller_.usb) {
      controller_.executor.spawn(bringUpAgain(controller_, "was reset by the resume"));
    } else {
      keepConnectable(controller_);
    }
    co_return;
  }

private:
  Controller &controller_;
  BluetoothService service_;
};

class Driver : public rpc::DriverProvider::Service {
public:
  explicit Driver(base::Executor &executor) : executor_(executor), dispatcher_(executor) {
    bt::set_random_generator(&random_);
  }

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    auto port = context.paramHandles.transport.take();
    auto told = context.paramHandles.manager.take();

    // A PCI function, which may be Broadcom's, a USB interface, or else a serial port.
    bool pci = false;
    bool broadcom = false;
    bool usb = false;
    for (auto identifier : description.getIdentifiers()) {
      pci = pci || std::string_view(identifier.cStr()).starts_with("pci:");
      broadcom = broadcom || (identifier == BroadcomController::kDevice);
      usb = usb || std::string_view(identifier.cStr()).starts_with("usb-class:");
    }
    if (!pci && !port.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto controller = std::make_unique<Controller>(executor_, dispatcher_, leases_);
    controller->name = name;
    controller->managerTransport = std::make_unique<base::rpc::Client>(
        executor_, std::move(told), rpc::DeviceManager::kInterfaceId);
    controller->manager =
        std::make_unique<rpc::DeviceManager::Client>(*controller->managerTransport);
    controller->managerTransport->start();
    if (broadcom) {
      auto link = std::make_unique<BroadcomController>(executor_, name);
      if (!(co_await link->open(base::Pageset(context.paramHandles.registers.release()),
                                static_cast<size_t>(description.getRegisterOffset()),
                                static_cast<size_t>(description.getRegisterSize()),
                                context.paramHandles.access.take(), *controller->manager,
                                std::move(port)))) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      auto *bound = controller.get();
      link->setFaulted([bound](const char *) { faulted(*bound); });
      controller->pcie = link.get();
      controller->link = std::move(link);
      context.results().setReset(true);
    } else if (pci) {
      auto link = std::make_unique<IntelPcieController>(executor_, name);
      if (!(co_await link->open(base::Pageset(context.paramHandles.registers.release()),
                                static_cast<size_t>(description.getRegisterOffset()),
                                static_cast<size_t>(description.getRegisterSize()),
                                context.paramHandles.access.take(), *controller->manager))) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      auto *bound = controller.get();
      link->setFaulted([bound](const char *) { faulted(*bound); });
      controller->pcie = link.get();
      controller->intel = link.get();
      controller->intelSetup.tlv = true;
      controller->intelSetup.dsbr = co_await readDsbr(executor_);
      controller->link = std::move(link);
      context.results().setReset(true);
    } else if (usb) {
      auto link = std::make_unique<UsbController>(executor_, name, std::move(port));
      if (!(co_await link->open())) {
        // A Bluetooth controller's other interfaces share its class, such as the one for SCO.
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      base::logInfo("%s is USB Bluetooth controller %04x:%04x.", name.c_str(), link->vendor(),
                    link->product());
      controller->usb = link.get();
      if (link->vendor() == kIntel) {
        controller->intel = link.get();
      }
      controller->link = std::move(link);
    } else {
      controller->link = std::make_unique<H4Controller>(executor_, name, std::move(port));
    }

    providers_.push_back(std::make_unique<ControllerProvider>(*controller));
    auto pair = base::Channel::create();
    controller->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *providers_.back());
    controller->providerServer->start();
    context.handles.provider = std::move(pair.second);
    context.reply();

    // A bus owes `enumerated`, and has nothing to publish until a peer is paired.
    auto &bound = *controller;
    bound.node = description.getNode();
    controllers_.push_back(std::move(controller));
    co_await bound.manager->enumeratedRequest().send();

    bound.changing = true;
    (void)co_await bringUp(bound);
    bound.changing = false;
    bound.ready.notify();
    co_return;
  }

private:
  base::Executor &executor_;
  Dispatcher dispatcher_;
  SystemRandom random_;
  Leases leases_;
  std::vector<std::unique_ptr<Controller>> controllers_;
  std::vector<std::unique_ptr<ControllerProvider>> providers_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, Driver &driver) : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Driver &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::bluetooth

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::bluetooth::Driver driver(executor);
  desktop::bluetooth::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
