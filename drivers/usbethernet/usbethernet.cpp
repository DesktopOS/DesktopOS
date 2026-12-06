/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB CDC Ethernet driver
 *   Desktop Drivers
 **********************************************************/
#include "../ethernet/device.h"
#include "ntb.h"

#include <algorithm>
#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <chrono>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <ethernet.capnp.h>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <usb.capnp.h>
#include <usb.rpc.h>
#include <vector>

// A USB network adapter speaking CDC Ethernet: ECM (CDC ECM 1.2), a frame per bulk transfer, or NCM
// (CDC NCM 1.0), frames packed into transfer blocks. The driver binds the function's communication
// interface, opens its data interface beside it, and copies frames between the ethernet pool and
// its transfer buffers. See drivers/ethernet.md#usb-adapters.
namespace desktop::usb_ethernet {
namespace {
constexpr size_t kPageSize = 0x1000;

constexpr uint8_t kClassCommunication = 0x02;
constexpr uint8_t kSubclassEcm = 0x06;
constexpr uint8_t kSubclassNcm = 0x0d;

// Functional descriptors (CDC 1.2, 5.2.3), class-specific interface descriptors after the
// communication interface's own.
constexpr uint8_t kClassInterfaceDescriptor = 0x24;
constexpr uint8_t kSubtypeUnion = 0x06;
constexpr uint8_t kSubtypeEthernet = 0x0f;
constexpr uint8_t kSubtypeNcm = 0x1a;

// Class requests to the communication interface: ECM 1.2, 6.2, and NCM 1.0, 6.2.
constexpr uint8_t kRequestOut = 0x21;
constexpr uint8_t kRequestIn = 0xa1;
constexpr uint8_t kSetEthernetPacketFilter = 0x43;
constexpr uint8_t kGetNtbParameters = 0x80;
constexpr uint8_t kSetNtbFormat = 0x84;
constexpr uint8_t kSetNtbInputSize = 0x86;
constexpr uint8_t kSetCrcMode = 0x8a;

constexpr uint8_t kGetDescriptor = 6;
constexpr uint16_t kDescriptorString = 3;
constexpr uint16_t kEnglish = 0x0409;

// What the adapter passes up: its own address, broadcast, and every multicast group, which
// IPv6's neighbor discovery needs without a filter list of its own.
constexpr uint16_t kFilterAllMulticast = 1 << 1;
constexpr uint16_t kFilterDirected = 1 << 2;
constexpr uint16_t kFilterBroadcast = 1 << 3;

// The NCM functional descriptor's bmNetworkCapabilities.
constexpr uint8_t kNcmFilter = 1 << 0;
constexpr uint8_t kNcmCrcMode = 1 << 4;
constexpr uint8_t kNcmInputSizeLong = 1 << 5;

// Notifications on the communication interface's interrupt endpoint (CDC 1.2, 6.3): the 8-byte
// header, and the two the driver acts on.
constexpr size_t kNotificationHeader = 8;
constexpr size_t kNotificationLongest = 16;
constexpr uint8_t kNotificationType = 0xa1;
constexpr uint8_t kNetworkConnection = 0x00;
constexpr uint8_t kConnectionSpeedChange = 0x2a;

// The ethernet pool, ordinary memory, since frames are copied to and from the transfer buffers.
// Received frames start two bytes in, so the network header after the Ethernet header is four-byte
// aligned.
constexpr uint32_t kBufferSize = 2048;
constexpr uint32_t kReceiveBuffers = 256;
constexpr uint32_t kTransmitBuffers = 64;
constexpr uint32_t kReceiveOffset = 2;
constexpr ethernet::Layout kLayout{kReceiveBuffers, kTransmitBuffers, kBufferSize, kReceiveOffset,
                                   0};

// Each direction's transfer buffer, a frame at a time for ECM and a block for NCM, which the device
// is told to keep to: 16 KiB, the most a datagram table of the 32 datagrams sent at once needs.
constexpr size_t kBlockSize = 16384;
constexpr size_t kBlockDatagrams = 32;

// The smallest receive block NCM allows a device (NCM 1.0, 6.2.1), and what a sent block must hold
// at least: a full frame after the header and a table.
constexpr size_t kSmallestBlock = 2048;

// Consecutive failed transfers after which a loop waits before trying again, so that an adapter
// that fails every transfer does not keep the driver busy.
constexpr unsigned kFailuresBeforePause = 8;
constexpr auto kFailurePause = std::chrono::milliseconds(50);

// How long Linux's cdc_ncm_bind_common waits between setting the NTB parameters and selecting the
// data interface's setting, which some firmware needs.
constexpr auto kNcmSettle = std::chrono::milliseconds(20);

uint16_t read16(const uint8_t *at) { return static_cast<uint16_t>(at[0] | (at[1] << 8)); }

uint32_t read32(const uint8_t *at) {
  return uint32_t{at[0]} | (uint32_t{at[1]} << 8) | (uint32_t{at[2]} << 16) |
         (uint32_t{at[3]} << 24);
}

bool gone(SystemCallError status) {
  return (status == SystemCallError::kCanceled) || (status == SystemCallError::kPeerClosed) ||
         (status == SystemCallError::kNotFound);
}

base::Async<bool> pause(base::Executor &executor, std::chrono::nanoseconds duration) {
  auto timer = base::Timer::create();
  timer.setAfter(duration);
  (void)co_await base::Awaitable(executor, timer.handle());
  co_return true;
}

// Memory a transfer copies through. Xhci maps it for the length of each call.
struct Staging {
  base::Pageset pages;
  base::Vmar mapping;
  uint8_t *memory = nullptr;
  size_t size = 0;

  // Throws if the memory cannot be had.
  void create(size_t bytes) {
    size = (bytes + kPageSize - 1) & ~(kPageSize - 1);
    pages = base::Pageset::create(size);
    pages.alloc(0, size);
    mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
    memory = reinterpret_cast<uint8_t *>(mapping.map(pages, size, MemoryPermissions::kReadWrite,
                                                     MemoryCache::kWriteBack, 0, mapping.start()));
  }
};

struct Io {
  SystemCallError status = SystemCallError::kSuccess;
  uint32_t transferred = 0;
  bool ok() const { return status == SystemCallError::kSuccess; }
};

// One interface's UsbDevice channel.
class Usb {
public:
  explicit Usb(base::Executor &executor) : executor_(executor) {}

  void open(base::Channel channel) {
    transport_ = std::make_unique<base::rpc::Client>(executor_, std::move(channel),
                                                     rpc::UsbDevice::kInterfaceId);
    client_ = std::make_unique<rpc::UsbDevice::Client>(*transport_);
    transport_->start();
  }

  bool valid() const { return client_ != nullptr; }
  rpc::UsbDevice::Client &client() { return *client_; }

  base::Async<Io> control(uint8_t requestType, uint8_t request, uint16_t value, uint16_t index,
                          Staging *buffer, size_t length) {
    auto message = client_->controlRequest();
    message.setRequestType(requestType);
    message.setRequest(request);
    message.setValue(value);
    message.setIndex(index);
    message.setOffset(0);
    message.setLength(static_cast<uint32_t>(length));
    if (length) {
      message.handles.buffer = buffer->pages.duplicate();
    }
    auto response = co_await message.send();
    if (!response.ok()) {
      co_return Io{response.status(), 0};
    }
    co_return Io{SystemCallError::kSuccess, response.results().getTransferred()};
  }

  base::Async<Io> transfer(uint8_t endpoint, Staging &buffer, size_t length, bool patient) {
    auto message = client_->transferRequest();
    message.setEndpoint(endpoint);
    message.setOffset(0);
    message.setLength(static_cast<uint32_t>(length));
    message.setPatient(patient);
    message.handles.buffer = buffer.pages.duplicate();
    auto response = co_await message.send();
    if (!response.ok()) {
      co_return Io{response.status(), 0};
    }
    co_return Io{SystemCallError::kSuccess, response.results().getTransferred()};
  }

  base::Async<bool> clearHalt(uint8_t endpoint) {
    auto message = client_->clearHaltRequest();
    message.setEndpoint(endpoint);
    co_return (co_await message.send()).ok();
  }

private:
  base::Executor &executor_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::UsbDevice::Client> client_;
};

// What the communication interface's functional descriptors say.
struct Functions {
  bool united = false;
  uint8_t control = 0;
  uint8_t data = 0;
  bool ethernet = false;
  uint8_t addressString = 0;
  uint16_t maxSegment = 0;
  uint8_t ncmCapabilities = 0;
};

Functions readFunctions(const uint8_t *bytes, size_t size) {
  Functions found;
  for (size_t at = 0; at + 3 <= size;) {
    size_t length = bytes[at];
    if ((length < 3) || (at + length > size)) {
      break;
    }
    if (bytes[at + 1] == kClassInterfaceDescriptor) {
      auto *descriptor = bytes + at;
      switch (descriptor[2]) {
      case kSubtypeUnion:
        if ((length >= 5) && !found.united) {
          found.united = true;
          found.control = descriptor[3];
          found.data = descriptor[4];
        }
        break;
      case kSubtypeEthernet:
        if (length >= 13) {
          found.ethernet = true;
          found.addressString = descriptor[3];
          found.maxSegment = read16(descriptor + 8);
        }
        break;
      case kSubtypeNcm:
        if (length >= 6) {
          found.ncmCapabilities = descriptor[5];
        }
        break;
      default:
        break;
      }
    }
    at += length;
  }
  return found;
}

class Adapter : public ethernet::Device {
public:
  Adapter(base::Executor &executor, std::string name)
      : ethernet::Device(executor, std::move(name), kLayout), control(executor), data(executor),
        changed_(executor) {}

  // Reads what the communication interface describes, opens the data interface, reads the address
  // and readies the function. False declines it.
  base::Async<bool> start(base::Channel transport);

  base::Task notifications();
  base::Task receiving();
  base::Task transmitting();

  Usb control;
  Usb data;

protected:
  void post(uint32_t index, uint64_t) override { posted_.push_back(index); }

  void send(uint32_t index, uint64_t, uint32_t offset, uint32_t length) override {
    pending_.push_back({index, offset, length});
  }

  void sent() override { changed_.notify(); }

  // The adapter holds none of the pool: frames are copied. What was posted or waiting to be sent is
  // forgotten, and a block under way completes nothing.
  bool reclaim() override {
    forget();
    return true;
  }

  void halt() override {
    online_ = false;
    forget();
    changed_.notify();
  }

  base::Async<bool> suspendDevice() override {
    forget();
    co_return true;
  }

  // The adapter lost power, and Xhci has configured it again with the data interface's setting,
  // but its filter and NCM parameters are gone. They need the data interface back in setting 0,
  // which cancels the transfers waiting on it.
  base::Async<bool> resumeDevice() override { co_return co_await configure(); }

private:
  struct Pending {
    uint32_t index;
    uint32_t offset;
    uint32_t length;
  };

  void forget() {
    ++epoch_;
    posted_.clear();
    pending_.clear();
  }

  base::Async<bool> configure();
  base::Async<bool> configureNcm();
  base::Async<bool> selectData(uint8_t setting);
  base::Async<bool> setFilter();
  base::Async<bool> readAddress(uint8_t index);
  void deliver(const uint8_t *frame, size_t length);
  void deliverBlock(size_t length);
  void notified(const uint8_t *message, size_t length);
  bool failed(unsigned &failures);

  bool ncm_ = false;
  uint8_t controlNumber_ = 0;
  uint8_t dataNumber_ = 0;
  uint8_t ncmCapabilities_ = 0;
  uint8_t notifyEndpoint_ = 0;
  uint16_t notifyPacket_ = 0;
  uint8_t bulkIn_ = 0;
  uint8_t bulkOut_ = 0;
  uint16_t outPacket_ = 0;
  uint16_t vendor_ = 0;
  uint16_t product_ = 0;

  // The longest frame received or sent: the MTU and the Ethernet header.
  size_t maxFrame_ = 0;

  NtbParameters ntb_;
  size_t inBlock_ = 0;
  size_t outBlock_ = 0;
  std::optional<Ntb16Writer> writer_;
  std::vector<Datagram> datagrams_;
  uint16_t sequence_ = 0;

  Staging controlBuffer_;
  Staging notifyBuffer_;
  Staging receiveBuffer_;
  Staging transmitBuffer_;

  // Receive buffers offered, in order, and frames to send. Both are forgotten when the frame path
  // closes or the machine suspends, which `epoch_` counts, so that a transfer under way then
  // completes nothing on finishing.
  std::deque<uint32_t> posted_;
  std::deque<Pending> pending_;
  uint64_t epoch_ = 0;

  // Whether the data interface is in the setting with its endpoints, and how many times it was
  // configured: a transfer canceled by a later configuration is not a lost device.
  bool ready_ = false;
  uint64_t configurations_ = 0;

  bool online_ = true;
  uint64_t speed_ = 0;

  // Wakes the loops: frames to send, the data interface ready, or the device gone.
  base::Waiters changed_;
};

base::Async<bool> Adapter::start(base::Channel transport) {
  control.open(std::move(transport));
  auto information = co_await control.client().infoRequest().send();
  if (!information.ok()) {
    co_return false;
  }
  auto interface = information.results().getInterface();
  if ((interface.getInterfaceClass() != kClassCommunication) ||
      ((interface.getInterfaceSubclass() != kSubclassEcm) &&
       (interface.getInterfaceSubclass() != kSubclassNcm))) {
    co_return false;
  }
  ncm_ = interface.getInterfaceSubclass() == kSubclassNcm;
  controlNumber_ = interface.getInterfaceNumber();
  vendor_ = interface.getDeviceVendor();
  product_ = interface.getDeviceProduct();

  auto descriptors = interface.getDescriptors();
  auto functions = readFunctions(descriptors.begin(), descriptors.size());
  if (!functions.united || (functions.control != controlNumber_) || !functions.ethernet) {
    base::logWarning("Declining %s: USB %04x:%04x describes no %s.", name().c_str(), vendor_,
                     product_, functions.united ? "Ethernet function" : "data interface");
    co_return false;
  }
  dataNumber_ = functions.data;
  ncmCapabilities_ = functions.ncmCapabilities;

  for (auto endpoint : interface.getEndpoints()) {
    if (((endpoint.getAttributes() & 3) == 3) && (endpoint.getAddress() & 0x80) &&
        endpoint.getMaxPacketSize()) {
      notifyEndpoint_ = endpoint.getAddress();
      notifyPacket_ = endpoint.getMaxPacketSize();
      break;
    }
  }

  auto open = control.client().openInterfaceRequest();
  open.setNumber(dataNumber_);
  auto opened = co_await open.send();
  if (!opened.ok()) {
    base::logWarning("Declining %s: its data interface %u did not open (%u).", name().c_str(),
                     dataNumber_, static_cast<unsigned>(opened.status()));
    co_return false;
  }
  data.open(opened.handles.device.take());

  try {
    controlBuffer_.create(kPageSize);
    notifyBuffer_.create(kPageSize);
    receiveBuffer_.create(kBlockSize);
    transmitBuffer_.create(kBlockSize);
  } catch (const std::exception &thrown) {
    base::logError("Declining %s: no memory for its transfers (%s).", name().c_str(),
                   thrown.what());
    co_return false;
  }

  if (!(co_await readAddress(functions.addressString))) {
    base::logWarning("Declining %s: USB %04x:%04x gave no address.", name().c_str(), vendor_,
                     product_);
    co_return false;
  }

  // wMaxSegmentSize is the longest frame, header included. Frames are copied into the pool's
  // buffers whole, which caps it there.
  auto segment = functions.maxSegment ? functions.maxSegment : 1514u;
  maxFrame_ =
      std::clamp<size_t>(segment, 576 + ethernet::kHeaderSize, kBufferSize - kReceiveOffset);
  mtu = static_cast<uint32_t>(maxFrame_ - ethernet::kHeaderSize);

  if (!(co_await configure())) {
    co_return false;
  }

  // An ECM adapter need not report its link, and Linux's cdc_ether takes it to be up until it
  // says otherwise; NCM's must, so it is down until then, as in Linux's cdc_ncm.
  startLink(ncm_ ? ::Ethernet::Link::DOWN : ::Ethernet::Link::UP, 0);
  base::logInfo("Took %s: USB %04x:%04x, CDC %s, address %02x:%02x:%02x:%02x:%02x:%02x, MTU %u%s.",
                name().c_str(), vendor_, product_, ncm_ ? "NCM" : "ECM", address[0], address[1],
                address[2], address[3], address[4], address[5], mtu,
                notifyEndpoint_ ? "" : ", no link reports");
  co_return true;
}

// Linux's usbnet_get_ethernet_addr: the Ethernet functional descriptor names a string of twelve hex
// digits.
base::Async<bool> Adapter::readAddress(uint8_t index) {
  if (!index) {
    co_return false;
  }

  // The first language string zero lists, or US English if it lists none.
  uint16_t language = kEnglish;
  auto languages = co_await control.control(0x80, kGetDescriptor, kDescriptorString << 8, 0,
                                            &controlBuffer_, 255);
  if (languages.ok() && (languages.transferred >= 4)) {
    language = read16(controlBuffer_.memory + 2);
  }

  auto got = co_await control.control(0x80, kGetDescriptor, (kDescriptorString << 8) | index,
                                      language, &controlBuffer_, 255);
  if (!got.ok() || (got.transferred < 2 + 24)) {
    co_return false;
  }
  for (size_t i = 0; i < sizeof(address) * 2; ++i) {
    auto character = read16(controlBuffer_.memory + 2 + i * 2);
    unsigned digit = 0;
    if ((character >= '0') && (character <= '9')) {
      digit = character - '0';
    } else if ((character >= 'a') && (character <= 'f')) {
      digit = character - 'a' + 10;
    } else if ((character >= 'A') && (character <= 'F')) {
      digit = character - 'A' + 10;
    } else {
      co_return false;
    }
    address[i / 2] = static_cast<uint8_t>((address[i / 2] << 4) | digit);
  }
  co_return !(address[0] & 1);
}

base::Async<bool> Adapter::configure() {
  ready_ = false;
  ++configurations_;
  auto ok = ncm_ ? co_await configureNcm() : co_await selectData(1);

  // Linux's cdc_ether and cdc_ncm both set the filter, since some adapters keep whatever their
  // last host left. One that refuses it filters as it pleases, which still passes what is addressed
  // to it.
  if (ok && (!ncm_ || (ncmCapabilities_ & kNcmFilter))) {
    (void)co_await setFilter();
  }
  ready_ = ok && online_;
  changed_.notify();
  co_return ok;
}

// Linux's order (cdc_ncm_bind_common): the data setting toggled to reset the function, the transfer
// block parameters set in setting 0, a pause, then setting 1.
base::Async<bool> Adapter::configureNcm() {
  (void)co_await selectData(1);
  if (!(co_await selectData(0))) {
    co_return false;
  }

  auto got = co_await control.control(kRequestIn, kGetNtbParameters, 0, controlNumber_,
                                      &controlBuffer_, 28);
  if (!got.ok() || !parseNtbParameters(controlBuffer_.memory, got.transferred, ntb_)) {
    base::logWarning("Declining %s: it gave no 16-bit transfer block parameters.", name().c_str());
    co_return false;
  }

  if (ntb_.supportsNtb32()) {
    (void)co_await control.control(kRequestOut, kSetNtbFormat, 0, controlNumber_, nullptr, 0);
  }

  // Blocks the device sends must fit the receive buffer, so a device offering more is told less.
  // One that will not be told would overrun every transfer.
  inBlock_ = std::min<size_t>(ntb_.inMaxSize, kBlockSize);
  if (inBlock_ < kSmallestBlock) {
    base::logWarning("Declining %s: its blocks are %zu bytes.", name().c_str(), inBlock_);
    co_return false;
  }
  if (ntb_.inMaxSize > inBlock_) {
    auto *bytes = controlBuffer_.memory;
    memset(bytes, 0, 8);
    bytes[0] = static_cast<uint8_t>(inBlock_);
    bytes[1] = static_cast<uint8_t>(inBlock_ >> 8);
    bytes[2] = static_cast<uint8_t>(inBlock_ >> 16);
    auto length = (ncmCapabilities_ & kNcmInputSizeLong) ? 8u : 4u;
    auto set = co_await control.control(kRequestOut, kSetNtbInputSize, 0, controlNumber_,
                                        &controlBuffer_, length);
    if (!set.ok()) {
      base::logWarning("Declining %s: it would not keep its blocks to %zu bytes.", name().c_str(),
                       inBlock_);
      co_return false;
    }
  }

  outBlock_ = std::min<size_t>(ntb_.outMaxSize, kBlockSize);
  if (outBlock_ < kSmallestBlock) {
    base::logWarning("Declining %s: it takes blocks of %zu bytes.", name().c_str(), outBlock_);
    co_return false;
  }
  auto datagrams = ntb_.outMaxDatagrams ? std::min<size_t>(ntb_.outMaxDatagrams, kBlockDatagrams)
                                        : kBlockDatagrams;
  writer_.emplace(ntb_, outBlock_, datagrams);
  if (!writer_->fits(maxFrame_)) {
    base::logWarning("Declining %s: a frame does not fit its %zu-byte blocks.", name().c_str(),
                     outBlock_);
    co_return false;
  }

  if (ncmCapabilities_ & kNcmCrcMode) {
    (void)co_await control.control(kRequestOut, kSetCrcMode, 0, controlNumber_, nullptr, 0);
  }

  (void)co_await pause(executor_, kNcmSettle);
  co_return co_await selectData(1);
}

// Selects a setting of the data interface. Setting 1 is the one with the bulk pair (ECM 1.2, 3.3;
// NCM 1.0, 5.3), whose endpoints the transfers then use.
base::Async<bool> Adapter::selectData(uint8_t setting) {
  auto request = data.client().selectAlternateRequest();
  request.setSetting(setting);
  auto response = co_await request.send();
  if (!response.ok()) {
    base::logWarning("%s: its data interface refused setting %u (%u).", name().c_str(), setting,
                     static_cast<unsigned>(response.status()));
    co_return false;
  }
  if (!setting) {
    co_return true;
  }

  bulkIn_ = 0;
  bulkOut_ = 0;
  for (auto endpoint : response.results().getInterface().getEndpoints()) {
    if ((endpoint.getAttributes() & 3) != 2) {
      continue;
    }
    if ((endpoint.getAddress() & 0x80) && !bulkIn_) {
      bulkIn_ = endpoint.getAddress();
    } else if (!(endpoint.getAddress() & 0x80) && !bulkOut_) {
      bulkOut_ = endpoint.getAddress();
      outPacket_ = endpoint.getMaxPacketSize();
    }
  }
  if (!bulkIn_ || !bulkOut_) {
    base::logWarning("%s: its data interface's setting %u has no bulk pair.", name().c_str(),
                     setting);
    co_return false;
  }
  co_return true;
}

base::Async<bool> Adapter::setFilter() {
  auto set = co_await control.control(kRequestOut, kSetEthernetPacketFilter,
                                      kFilterDirected | kFilterBroadcast | kFilterAllMulticast,
                                      controlNumber_, nullptr, 0);
  if (!set.ok()) {
    base::logDebug("%s refused its packet filter (%u).", name().c_str(),
                   static_cast<unsigned>(set.status));
  }
  co_return set.ok();
}

// A frame the client has no buffer for is dropped, as at any network interface.
void Adapter::deliver(const uint8_t *frame, size_t length) {
  if ((length < ethernet::kHeaderSize) || (length > maxFrame_)) {
    return;
  }
  if (posted_.empty()) {
    overran(1);
    return;
  }
  auto index = posted_.front();
  posted_.pop_front();
  memcpy(buffer(index) + kReceiveOffset, frame, length);
  (void)completeReceive(index, static_cast<uint32_t>(length));
}

void Adapter::deliverBlock(size_t length) {
  if (!parseNtb16(receiveBuffer_.memory, length, datagrams_)) {
    base::logDebug("%s sent a malformed block of %zu bytes.", name().c_str(), length);
  }
  for (const auto &datagram : datagrams_) {
    deliver(receiveBuffer_.memory + datagram.offset, datagram.length);
  }
}

// Counts a failed transfer, and says whether to pause before the next.
bool Adapter::failed(unsigned &failures) {
  if (++failures < kFailuresBeforePause) {
    return false;
  }
  failures = 0;
  return true;
}

base::Task Adapter::receiving() {
  unsigned failures = 0;
  while (online_) {
    while (online_ && !ready_) {
      co_await changed_;
    }
    if (!online_) {
      break;
    }

    auto configuration = configurations_;
    auto length = ncm_ ? inBlock_ : maxFrame_;
    auto received = co_await data.transfer(bulkIn_, receiveBuffer_, length, true);
    if (!online_) {
      break;
    }
    if (!received.ok()) {
      // The setting the transfer waited on was replaced, by a resume.
      if ((configuration != configurations_) || !ready_) {
        continue;
      }
      if (gone(received.status)) {
        break;
      }
      if (received.status == SystemCallError::kNotReady) {
        (void)co_await data.clearHalt(bulkIn_);
      }
      if (failed(failures)) {
        (void)co_await pause(executor_, kFailurePause);
      }
      continue;
    }

    failures = 0;
    if (ncm_) {
      deliverBlock(received.transferred);
    } else {
      deliver(receiveBuffer_.memory, received.transferred);
    }
  }
}

base::Task Adapter::transmitting() {
  unsigned failures = 0;
  std::vector<uint32_t> batch;
  while (online_) {
    while (online_ && (!ready_ || pending_.empty())) {
      co_await changed_;
    }
    if (!online_) {
      break;
    }

    // Each frame is copied out of the pool before the transfer, so the pool may go meanwhile.
    batch.clear();
    size_t length = 0;
    if (ncm_) {
      writer_->reset();
      while (!pending_.empty() && writer_->fits(pending_.front().length)) {
        auto frame = pending_.front();
        pending_.pop_front();
        auto at = writer_->add(frame.length);
        memcpy(transmitBuffer_.memory + at, buffer(frame.index) + frame.offset, frame.length);
        batch.push_back(frame.index);
      }
      if (batch.empty()) {
        // Longer than a block holds, which configureNcm made sure no frame is.
        (void)completeTransmit(pending_.front().index);
        pending_.pop_front();
        continue;
      }
      length = writer_->finish(transmitBuffer_.memory, sequence_++, outPacket_);
    } else {
      auto frame = pending_.front();
      pending_.pop_front();
      memcpy(transmitBuffer_.memory, buffer(frame.index) + frame.offset, frame.length);
      batch.push_back(frame.index);
      length = frame.length;

      // A frame that is a whole number of packets would need a zero-length packet to end it; one
      // more byte, which the receiver ignores after the IP datagram, ends it with a short one
      // instead, as Linux's usbnet does for cdc_ether.
      if (outPacket_ && !(length % outPacket_)) {
        transmitBuffer_.memory[length++] = 0;
      }
    }

    auto epoch = epoch_;
    auto configuration = configurations_;
    auto sent = co_await data.transfer(bulkOut_, transmitBuffer_, length, false);
    if (epoch == epoch_) {
      for (auto index : batch) {
        (void)completeTransmit(index);
      }
    }
    if (!online_) {
      break;
    }
    if (!sent.ok()) {
      if ((configuration != configurations_) || !ready_) {
        continue;
      }
      if (gone(sent.status)) {
        break;
      }
      if (sent.status == SystemCallError::kNotReady) {
        (void)co_await data.clearHalt(bulkOut_);
      }
      if (failed(failures)) {
        (void)co_await pause(executor_, kFailurePause);
      }
      continue;
    }
    failures = 0;
  }
}

// The interrupt endpoint's notifications, read a packet at a time as Linux's usbnet does, and put
// back together when a packet is smaller than the notification.
base::Task Adapter::notifications() {
  if (!notifyEndpoint_) {
    co_return;
  }

  uint8_t message[kNotificationLongest] = {};
  size_t have = 0;
  unsigned failures = 0;
  while (online_) {
    auto read = co_await control.transfer(notifyEndpoint_, notifyBuffer_, notifyPacket_, false);
    if (!online_) {
      break;
    }
    if (!read.ok()) {
      if (gone(read.status)) {
        break;
      }
      if (read.status == SystemCallError::kNotReady) {
        (void)co_await control.clearHalt(notifyEndpoint_);
      }
      if (failed(failures)) {
        (void)co_await pause(executor_, kFailurePause);
      }
      continue;
    }
    failures = 0;

    // A full packet leaves more of the notification to come, up to the length its header gives.
    auto taken = std::min<size_t>(read.transferred, sizeof(message) - have);
    memcpy(message + have, notifyBuffer_.memory, taken);
    have += taken;
    auto wanted = (have >= kNotificationHeader)
                      ? std::min(kNotificationHeader + read16(message + 6), kNotificationLongest)
                      : kNotificationHeader;
    if ((have < wanted) && (read.transferred == notifyPacket_)) {
      continue;
    }
    notified(message, have);
    have = 0;
  }
}

void Adapter::notified(const uint8_t *message, size_t length) {
  if ((length < kNotificationHeader) || (message[0] != kNotificationType)) {
    return;
  }

  switch (message[1]) {
  case kNetworkConnection: {
    auto up = read16(message + 2) != 0;
    if (up != (link() == ::Ethernet::Link::UP)) {
      base::logInfo("%s: link %s.", name().c_str(), up ? "up" : "down");
    }
    setLink(up ? ::Ethernet::Link::UP : ::Ethernet::Link::DOWN, up ? speed_ : 0);
    break;
  }
  case kConnectionSpeedChange:
    if (length >= kNotificationHeader + 8) {
      // Downstream, which is what arrives here.
      speed_ = read32(message + kNotificationHeader);
      base::logDebug("%s: %llu Mb/s down, %llu up.", name().c_str(),
                     static_cast<unsigned long long>(speed_ / 1000000),
                     static_cast<unsigned long long>(read32(message + 12) / 1000000));
      if (link() == ::Ethernet::Link::UP) {
        setLink(::Ethernet::Link::UP, speed_);
      }
    }
    break;
  default:
    break;
  }
}

class UsbEthernet : public rpc::DriverProvider::Service {
public:
  explicit UsbEthernet(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    std::string name = context.params().getDevice().getName().cStr();
    auto adapter = std::make_unique<Adapter>(executor_, name);
    if (!(co_await adapter->start(context.paramHandles.transport.take()))) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.handles.provider = adapter->serve();
    context.reply();
    executor_.spawn(adapter->notifications());
    executor_.spawn(adapter->receiving());
    executor_.spawn(adapter->transmitting());
    adapters_.push_back(std::move(adapter));
    co_return;
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<Adapter>> adapters_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, UsbEthernet &driver)
      : executor_(executor), driver_(driver) {}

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
  UsbEthernet &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::usb_ethernet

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

  usb_ethernet::UsbEthernet driver(executor);
  usb_ethernet::ProviderImplementation answering(executor, driver);
  rpc::Provider::Server server(executor, base::Channel(provider), answering);
  server.start();

  executor.run();

  base::logError("Executor returned unexpectedly.");
  return 1;
}
