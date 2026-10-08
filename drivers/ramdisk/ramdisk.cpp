#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <block.rpc.h>
#include <cstring>
#include <device.rpc.h>
#include <memory>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <vector>

// Serves the disk images the EFI loader placed in memory as block devices. Each arrives as a
// firmware:ramdisk device whose one register window is the disk's pages, which are ordinary RAM the
// kernel reserved at boot; see kernel/boot.md. Transfers are copies between that mapping and the
// caller's pageset, so there is no queue, interrupt or DMA.
namespace desktop::ramdisk {
namespace {
constexpr size_t kPageSize = 4096;

// What the loader guarantees every image is a whole number of.
constexpr uint32_t kBlockSize = 512;

// A caller's buffer, mapped for the length of one transfer. The same shape as the one in
// drivers/virtioblock.
class Window {
public:
  Window(PagesetHandle handle, size_t extent, bool writable) {
    auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
    base::PagesetRef pageset(handle, rounded);

    vmar_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    base_ = reinterpret_cast<uint8_t *>(vmar_.map(
        pageset, rounded, writable ? MemoryPermissions::kReadWrite : MemoryPermissions::kRead,
        MemoryCache::kWriteBack, 0, vmar_.start()));
  }

  uint8_t *base() const { return base_; }

private:
  base::Vmar vmar_;
  uint8_t *base_ = nullptr;
};

class Disk;

// What one caller that opens the disk is served.
class BlockService final : public rpc::Block::Service {
public:
  explicit BlockService(Disk &disk) : disk_(disk) {}

  base::rpc::Handled info(InfoContext context) override;

  base::rpc::Handled read(ReadContext context) override {
    return transfer(std::move(context), false);
  }

  base::rpc::Handled write(WriteContext context) override {
    return transfer(std::move(context), true);
  }

  // Memory is as durable as this device gets: nothing it holds survives the machine stopping, and
  // nothing written to it is pending anywhere else.
  base::rpc::Handled flush(FlushContext context) override {
    context.reply();
    co_return;
  }

private:
  // Reads and writes differ only in the copy direction, as in drivers/virtioblock.
  template <typename Context> base::rpc::Handled transfer(Context context, bool writing);

  Disk &disk_;
};

// One caller's connection. The server is declared after the service it answers through, so it is
// destroyed first.
struct Caller {
  explicit Caller(Disk &disk) : service(disk) {}

  BlockService service;
  std::unique_ptr<rpc::Block::Server> server;
};

class Disk final : public rpc::DeviceProvider::Service {
public:
  Disk(base::Executor &executor, std::string name, base::Pageset pages, size_t size)
      : executor_(executor), name_(std::move(name)), pages_(std::move(pages)),
        blocks_(size / kBlockSize) {
    // Write-back, the only attribute the kernel allows for a view of RAM it maps itself.
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
    contents_ = reinterpret_cast<uint8_t *>(mapping_.map(
        pages_, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0, mapping_.start()));
  }

  base::rpc::Handled connect(ConnectContext context) override {
    // Callers that have gone, with no call still being answered.
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle();
    });

    auto caller = std::make_unique<Caller>(*this);
    caller->server = std::make_unique<rpc::Block::Server>(
        executor_, context.paramHandles.client.take(), caller->service);
    caller->server->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  // Memory keeps its contents through a suspend, and there is no device to stop or start again.
  base::rpc::Handled suspend(SuspendContext context) override {
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    context.reply();
    co_return;
  }

  const std::string &name() const { return name_; }
  uint64_t blocks() const { return blocks_; }
  uint8_t *contents() const { return contents_; }

private:
  base::Executor &executor_;
  std::string name_;
  base::Pageset pages_;
  base::Vmar mapping_;
  uint8_t *contents_ = nullptr;
  uint64_t blocks_;
  std::vector<std::unique_ptr<Caller>> callers_;
};

base::rpc::Handled BlockService::info(InfoContext context) {
  context.results().setBlockSize(kBlockSize);
  context.results().setBlockCount(disk_.blocks());
  context.results().setReadOnly(false);
  context.results().setMedium(::Medium::MEMORY);
  context.reply();
  co_return;
}

template <typename Context>
base::rpc::Handled BlockService::transfer(Context context, bool writing) {
  auto block = context.params().getBlock();
  auto count = context.params().getCount();
  auto offset = context.params().getOffset();
  base::PagesetRef buffer(context.paramHandles.buffer.handle());

  if (!count || !buffer.valid()) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }

  if ((block >= disk_.blocks()) || (count > disk_.blocks() - block)) {
    context.fail(SystemCallError::kOutOfBounds);
    co_return;
  }

  auto length = static_cast<size_t>(count) * kBlockSize;
  auto *disk = disk_.contents() + block * kBlockSize;

  try {
    Window window(buffer, static_cast<size_t>(offset) + length, !writing);
    if (writing) {
      memcpy(disk, window.base() + offset, length);
    } else {
      memcpy(window.base() + offset, disk, length);
    }
  } catch (const std::exception &thrown) {
    base::logError("%s could not map the caller's buffer: %s.", disk_.name().c_str(),
                   thrown.what());
    context.fail(SystemCallError::kAccess);
    co_return;
  }

  context.results().setTransferred(count);
  context.reply();
  co_return;
}

class Driver final : public rpc::DriverProvider::Service, public rpc::Provider::Service {
public:
  explicit Driver(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto caller = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), *this);
    caller->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    auto offset = description.getRegisterOffset();
    auto size = description.getRegisterSize();
    base::Pageset pages{base::PagesetRef(context.paramHandles.registers.release(),
                                         static_cast<size_t>(offset + size))};
    // Unused, but transferred, so closed here.
    base::Pageset dma = context.paramHandles.dma.take();
    base::Channel manager = context.paramHandles.manager.take();
    base::Channel transport = context.paramHandles.transport.take();

    bool identified = false;
    for (auto id : description.getIdentifiers()) {
      if (std::string_view(id.cStr()) == "firmware:ramdisk") {
        identified = true;
      }
    }

    // The loader allocates each disk page aligned, so the window starts its pageset.
    if (!identified || !pages.valid() || offset || !size || (size % kBlockSize)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    try {
      auto disk = std::make_unique<Disk>(executor_, name, std::move(pages), size);
      auto pair = base::Channel::create();
      auto provider =
          std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first), *disk);
      provider->start();
      base::logInfo("Took %s: %llu blocks of %u bytes in memory.", name.c_str(),
                    static_cast<unsigned long long>(disk->blocks()), kBlockSize);
      providers_.push_back(std::move(provider));
      disks_.push_back(std::move(disk));
      context.handles.provider = std::move(pair.second);
      context.reply();
    } catch (const std::exception &error) {
      base::logError("Could not map %s: %s.", name.c_str(), error.what());
      context.fail(SystemCallError::kUnexpected);
    }
    co_return;
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<Disk>> disks_;
  std::vector<std::unique_ptr<rpc::DeviceProvider::Server>> providers_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::ramdisk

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

  desktop::ramdisk::Driver driver(executor);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), driver);
  server.start();
  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
