/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ATA disk driver
 *   Desktop Drivers
 **********************************************************/
#include <algorithm>
#include <ata.capnp.h>
#include <ata.rpc.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <cstdint>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <limits>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

namespace desktop::ata_disk {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr size_t kIdentifyLength = 512;

// The commands this issues. Everything moves by DMA: the controller below is an AHCI one, whose
// engine has no programmed-I/O data path at all.
constexpr uint8_t kCommandReadDma = 0xc8;
constexpr uint8_t kCommandWriteDma = 0xca;
constexpr uint8_t kCommandReadDmaExtended = 0x25;
constexpr uint8_t kCommandWriteDmaExtended = 0x35;
constexpr uint8_t kCommandFlushCache = 0xe7;
constexpr uint8_t kCommandFlushCacheExtended = 0xea;
constexpr uint8_t kCommandIdentify = 0xec;

// The drive/head register. Addressing is linear rather than by cylinder for everything here; the
// low four bits carry the top of a 28-bit address and are zero for a 48-bit one.
constexpr uint8_t kDeviceLinear = 1 << 6;

// What a 28-bit command can reach, and how much of it one can move. A 48-bit command's count is
// sixteen bits with zero meaning 65536, but the transfer is bounded by the controller's memory
// long before that.
constexpr uint64_t kSmallAddressLimit = uint64_t{1} << 28;
constexpr uint32_t kSmallSectorLimit = 256;

// The words of an IDENTIFY DEVICE answer this reads. It is 256 little-endian words, and the
// numbering is the specification's.
constexpr size_t kIdentifyConfiguration = 0;
constexpr size_t kIdentifyCapabilities = 49;
constexpr size_t kIdentifySmallSectors = 60;
constexpr size_t kIdentifyCommandsSupported2 = 83;
constexpr size_t kIdentifyCommandsEnabled1 = 85;
constexpr size_t kIdentifyCommandsEnabled2 = 86;
constexpr size_t kIdentifyLargeSectors = 100;
constexpr size_t kIdentifySectorSize = 106;
constexpr size_t kIdentifySectorWords = 117;
constexpr size_t kIdentifyModel = 27;
constexpr size_t kIdentifyModelWords = 20;

constexpr uint16_t kConfigurationNotAta = 1 << 15;
constexpr uint16_t kCapabilityLinear = 1 << 9;
constexpr uint16_t kSupportsWriteCache = 1 << 5;
constexpr uint16_t kSupportsLargeAddress = 1 << 10;
constexpr uint16_t kSupportsFlush = 1 << 12;
constexpr uint16_t kSupportsFlushExtended = 1 << 13;

// Word 106 is only meaningful when its top two bits read as one and zero.
constexpr uint16_t kSectorSizeValidMask = 0xc000;
constexpr uint16_t kSectorSizeValid = 0x4000;
constexpr uint16_t kSectorSizeLarge = 1 << 12;

size_t alignUp(size_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

uint16_t word(const uint8_t *identify, size_t index) {
  return static_cast<uint16_t>(identify[index * 2] | (uint16_t{identify[index * 2 + 1]} << 8));
}

// A string in an IDENTIFY answer is ASCII in big-endian words, padded with spaces.
std::string text(const uint8_t *identify, size_t index, size_t words) {
  std::string result;
  for (size_t at = 0; at < words; ++at) {
    auto value = word(identify, index + at);
    result.push_back(static_cast<char>(value >> 8));
    result.push_back(static_cast<char>(value & 0xff));
  }

  while (!result.empty() && (result.back() == ' ')) {
    result.pop_back();
  }

  for (auto &character : result) {
    if ((character < 0x20) || (character > 0x7e)) {
      character = '?';
    }
  }

  return result;
}
} // namespace

struct BoundDevice {
  std::string name;
  std::string model;
  bool online = true;

  uint32_t blockSize = 0;
  uint64_t blockCount = 0;
  uint32_t maximumTransfer = 0;
  bool largeAddress = false;

  // How this device's cache is emptied: the command to send, or none. `volatileCache` is what
  // separates the two reasons for having none -- a device with nothing to make durable from one
  // that is holding writes and will not say when it has stopped.
  uint8_t flushCommand = 0;
  bool volatileCache = false;

  base::Channel portChannel;
  std::unique_ptr<base::rpc::Client> portTransport;
  std::unique_ptr<rpc::AtaPort::Client> port;

  base::Channel provider;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Block::Server>> callers;
};

// What a caller gets when it opens the disk.
//
// No serialization here and no buffer of its own. A command occupies the port's task file
// registers until the device gives them back, so the controller already admits one at a time, and
// the caller's pageset is handed straight on to it rather than copied through anything of this
// driver's.
class BlockService : public rpc::Block::Service {
public:
  explicit BlockService(BoundDevice &device) : device_(device) {}

  base::rpc::Handled info(InfoContext context) override {
    if (!device_.online) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    context.results().setBlockSize(device_.blockSize);
    context.results().setBlockCount(device_.blockCount);
    context.results().setReadOnly(false);
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    return transfer(std::move(context), false);
  }

  base::rpc::Handled write(WriteContext context) override {
    return transfer(std::move(context), true);
  }

  // Empties the device's write-back cache, and does not answer until it has.
  //
  // A device with no cache to empty is answered as though it had flushed one without a command
  // being sent, because what the caller needs is the promise that earlier writes are durable and on
  // such a device they already were. kNoCall is only for the device that keeps writes and will not
  // say when it has stopped, which is a promise nothing here can make on its behalf.
  base::rpc::Handled flush(FlushContext context) override {
    if (!device_.online) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    if (!device_.flushCommand) {
      if (device_.volatileCache) {
        context.fail(SystemCallError::kNoCall);
      } else {
        context.reply();
      }

      co_return;
    }

    auto request = device_.port->commandRequest();
    request.setCommand(device_.flushCommand);
    request.setDevice(kDeviceLinear);

    auto response = co_await request.send();
    if (!response.ok()) {
      base::logError("%s failed a cache flush with %ld.", device_.name.c_str(),
                     static_cast<long>(response.status()));
      context.fail(response.status());
      co_return;
    }

    context.reply();
    co_return;
  }

private:
  template <typename Context> base::rpc::Handled transfer(Context context, bool writing) {
    auto block = context.params().getBlock();
    auto count = context.params().getCount();
    auto offset = context.params().getOffset();

    // Owned however this ends: the handle moved into this process when the message arrived. It is
    // released below only where it has been handed on to the controller.
    base::Pageset buffer(base::PagesetRef(context.paramHandles.buffer, 0));

    if (!count || !buffer.valid()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    if (!device_.online) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    if ((block >= device_.blockCount) || (count > device_.blockCount - block)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    // As much as one command moves, which is what the controller can hold. A caller that wants
    // more asks again, having been told how much moved.
    count = std::min(count, device_.maximumTransfer / device_.blockSize);
    if (!device_.largeAddress) {
      count = std::min(count, kSmallSectorLimit);
    }

    auto length = static_cast<uint64_t>(count) * device_.blockSize;
    if (offset > std::numeric_limits<uint64_t>::max() - length) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto request = device_.port->commandRequest();
    if (device_.largeAddress) {
      request.setCommand(writing ? kCommandWriteDmaExtended : kCommandReadDmaExtended);
      request.setDevice(kDeviceLinear);
      request.setCount(static_cast<uint16_t>(count));
    } else {
      request.setCommand(writing ? kCommandWriteDma : kCommandReadDma);
      request.setDevice(static_cast<uint8_t>(kDeviceLinear | ((block >> 24) & 0xf)));

      // A 28-bit command's count is one byte, in which 256 sectors is written as zero.
      request.setCount(static_cast<uint16_t>(count & 0xff));
    }

    request.setLba(block);
    request.setLength(static_cast<uint32_t>(length));
    request.setOffset(offset);
    request.setWriting(writing);
    request.handles.buffer = buffer.handle();

    auto response = co_await request.send();
    buffer.release();

    // No diagnostic of its own for a device error: the controller has already reported the task
    // file registers, which is everything there is to say and more than this end can see.
    if (!response.ok()) {
      context.fail(device_.online ? response.status() : SystemCallError::kCanceled);
      co_return;
    }

    // A device that ended early moved whole sectors or it moved nothing this can report: a
    // fraction of one is not a block the caller can be told it has.
    auto transferred = response.results().getTransferred() / device_.blockSize;
    context.results().setTransferred(transferred);
    context.reply();
    co_return;
  }

  BoundDevice &device_;
};

class DeviceServer : public rpc::DeviceProvider::Service {
public:
  DeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    if (!device_.online) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    auto server =
        std::make_unique<rpc::Block::Server>(executor_, context.paramHandles.client, service_);
    server->start();
    device_.callers.push_back(std::move(server));
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device_.online = false;
    if (device_.portTransport) {
      device_.portTransport->stop();
    }

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
  BlockService service_;
};

class AtaDisk : public rpc::DriverProvider::Service {
public:
  explicit AtaDisk(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    auto device = std::make_unique<BoundDevice>();
    device->name = description.getName().cStr();
    device->portChannel = base::Channel(base::ChannelRef(context.paramHandles.transport));

    if (!device->portChannel.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    device->portTransport = std::make_unique<base::rpc::Client>(
        executor_, device->portChannel.handle(), rpc::AtaPort::kInterfaceId);
    device->port = std::make_unique<rpc::AtaPort::Client>(*device->portTransport);
    device->portTransport->start();

    auto described = co_await device->port->infoRequest().send();
    if (!described.ok()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // The packet command set is a different driver's, whichever bus it arrives on. Declining lets
    // the manager offer the port to one, if there ever is one.
    if (described.results().getPacket()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    device->maximumTransfer = described.results().getMaximumTransfer();
    if (!device->maximumTransfer) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!(co_await identify(*device))) {
      device->portTransport->stop();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto pair = base::Channel::create();
    device->provider = std::move(pair.first);
    servers_.push_back(std::make_unique<DeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, device->provider.handle(), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: \"%s\", %llu blocks of %u bytes, %s addressing%s.",
                  device->name.c_str(), device->model.c_str(),
                  static_cast<unsigned long long>(device->blockCount), device->blockSize,
                  device->largeAddress ? "48-bit" : "28-bit",
                  device->flushCommand    ? ""
                  : device->volatileCache ? ", no cache flush"
                                          : ", nothing to flush");

    context.handles.provider = pair.second.release();
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  // Asks the device what it is, and reads out of the answer everything this driver needs.
  base::Async<bool> identify(BoundDevice &device) {
    auto extent = alignUp(kIdentifyLength, kPageSize);

    base::Pageset pages;
    base::Vmar mapping;
    const uint8_t *identify = nullptr;

    try {
      pages = base::PagesetRef::create(extent);
      pages.alloc(0, extent);
      mapping = base::Vmar::reserve(kCurrentAddressSpace, extent);
      identify = reinterpret_cast<const uint8_t *>(
          mapping.map(pages, extent, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
                      mapping.start()));
    } catch (const std::exception &thrown) {
      base::logError("Could not make somewhere for %s to answer into: %s.", device.name.c_str(),
                     thrown.what());
      co_return false;
    }

    auto request = device.port->commandRequest();
    request.setCommand(kCommandIdentify);
    request.setLength(kIdentifyLength);

    auto copy = pages.duplicate(PagesetRights::kAll);
    request.handles.buffer = copy.handle();

    auto response = co_await request.send();
    copy.release();

    if (!response.ok() || (response.results().getTransferred() < kIdentifyLength)) {
      base::logWarning("Declining %s: it would not identify itself (%ld).", device.name.c_str(),
                       static_cast<long>(response.status()));
      co_return false;
    }

    if (word(identify, kIdentifyConfiguration) & kConfigurationNotAta) {
      base::logWarning("Declining %s: it does not answer the register command set.",
                       device.name.c_str());
      co_return false;
    }

    // Linear addressing, which everything since the last century has and nothing here implements
    // an alternative to. A device without it would need cylinder/head/sector arithmetic out of
    // words this does not read.
    if (!(word(identify, kIdentifyCapabilities) & kCapabilityLinear)) {
      base::logWarning("Declining %s: it does not address blocks linearly.", device.name.c_str());
      co_return false;
    }

    device.model = text(identify, kIdentifyModel, kIdentifyModelWords);

    auto supported2 = word(identify, kIdentifyCommandsSupported2);
    auto enabled2 = word(identify, kIdentifyCommandsEnabled2);
    device.largeAddress =
        (supported2 & kSupportsLargeAddress) && (enabled2 & kSupportsLargeAddress);

    uint64_t blocks = 0;
    if (device.largeAddress) {
      for (size_t at = 0; at < 4; ++at) {
        blocks |= uint64_t{word(identify, kIdentifyLargeSectors + at)} << (16 * at);
      }
    }

    // The 28-bit count is what a device reports when it has no 48-bit one, and also what a large
    // device reports there as a saturated value. Either way it is the answer only when the 48-bit
    // words gave none.
    if (!blocks) {
      blocks = uint64_t{word(identify, kIdentifySmallSectors)} |
               (uint64_t{word(identify, kIdentifySmallSectors + 1)} << 16);
      device.largeAddress = false;
    }

    if (!blocks) {
      base::logWarning("Declining %s: it reports no capacity.", device.name.c_str());
      co_return false;
    }

    if (!device.largeAddress && (blocks > kSmallAddressLimit)) {
      blocks = kSmallAddressLimit;
    }

    device.blockCount = blocks;
    device.blockSize = 512;

    auto sectorSize = word(identify, kIdentifySectorSize);
    if (((sectorSize & kSectorSizeValidMask) == kSectorSizeValid) &&
        (sectorSize & kSectorSizeLarge)) {
      auto words = uint32_t{word(identify, kIdentifySectorWords)} |
                   (uint32_t{word(identify, kIdentifySectorWords + 1)} << 16);
      if (words && (words <= device.maximumTransfer / 2)) {
        device.blockSize = words * 2;
      }
    }

    if (device.maximumTransfer < device.blockSize) {
      base::logWarning("Declining %s: one of its blocks does not fit in a transfer.",
                       device.name.c_str());
      co_return false;
    }

    device.volatileCache = (word(identify, kIdentifyCommandsEnabled1) & kSupportsWriteCache) != 0;
    if (supported2 & kSupportsFlushExtended) {
      device.flushCommand = kCommandFlushCacheExtended;
    } else if (supported2 & kSupportsFlush) {
      device.flushCommand = kCommandFlushCache;
    } else if (device.volatileCache) {
      // Neither flush command and a cache that is on, which is the one case a file system cannot be
      // given the ordering promise its commit depends on. Said here rather than at each refused
      // flush, there being one device and any number of flushes.
      base::logWarning("%s caches writes and will not say when they are durable.",
                       device.name.c_str());
    }

    co_return true;
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};

// What the Loader says to this process when the Device Manager opened the name it declared.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, AtaDisk &driver)
      : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client, driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  AtaDisk &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::ata_disk

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  desktop::ata_disk::AtaDisk driver(executor);
  desktop::ata_disk::ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.run();

  desktop::base::logError("The loop ended, which it should not have.");
  return 1;
}
