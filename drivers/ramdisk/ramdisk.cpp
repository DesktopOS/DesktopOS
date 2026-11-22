#include "../block/buffers.h"
#include "../block/transfers.h"
#include "../block/window.h"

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
// kernel reserved at boot; see kernel/boot.md. Transfers are copies between that mapping and a
// buffer lent to the caller, so there is no queue, interrupt or DMA.
namespace desktop::ramdisk {
namespace {
// What the loader guarantees every image is a whole number of.
constexpr uint32_t kBlockSize = 512;

class Disk;

// What one caller that opens the disk is served.
class BlockService final : public rpc::Block::Service {
public:
  BlockService(Disk &disk, block::Opener open, block::Window window)
      : disk_(disk), open_(std::move(open)), window_(std::move(window)) {}

  base::rpc::Handled info(InfoContext context) override;

  base::rpc::Handled read(ReadContext context) override {
    auto buffer = context.params().getBuffer();
    co_await block::answerRead(context,
                               [this, buffer](uint64_t at, uint32_t count, uint64_t offset) {
                                 return transferOne(buffer, at, count, offset, false);
                               });
    co_return;
  }

  base::rpc::Handled write(WriteContext context) override {
    auto params = context.params();
    auto moved = co_await transferOne(params.getBuffer(), params.getBlock(), params.getCount(),
                                      params.getOffset(), true);
    if (moved.status != SystemCallError::kSuccess) {
      context.fail(moved.status);
      co_return;
    }
    context.results().setTransferred(moved.blocks);
    context.reply();
    co_return;
  }

  // Memory is as durable as this device gets: nothing it holds survives the machine stopping, and
  // nothing written to it is pending anywhere else.
  base::rpc::Handled flush(FlushContext context) override {
    context.reply();
    co_return;
  }

  // The disk is memory the kernel reserved at boot rather than pages it can take back.
  base::rpc::Handled discard(DiscardContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  base::rpc::Handled allocate(AllocateContext context) override {
    block::answerAllocate(buffers_, context);
    co_return;
  }

  base::rpc::Handled release(ReleaseContext context) override {
    block::answerRelease(buffers_, context);
    co_return;
  }

  base::rpc::Handled openWindow(OpenWindowContext context) override;

  base::rpc::Handled closeWindow(CloseWindowContext context) override {
    block::answerCloseWindow(opened_, context);
    co_return;
  }

  // The caller went: its buffers go with it, and the windows it opened close.
  static void ended(void *state) {
    auto &service = *static_cast<BlockService *>(state);
    service.buffers_.clear();
    service.opened_.closeAll();
    service.window_.ended();
  }

private:
  // Reads and writes differ only in the copy direction, as in drivers/virtioblock.
  base::Async<block::Moved> transferOne(uint32_t bufferId, uint64_t block, uint32_t count,
                                        uint64_t offset, bool writing);

  Disk &disk_;
  block::Opener open_;
  block::Window window_;
  block::Windows opened_;
  block::Buffers buffers_;
};

// One caller's connection. The server is declared after the service it answers through, so it is
// destroyed first.
struct Caller {
  Caller(Disk &disk, block::Opener open, block::Window window)
      : service(disk, std::move(open), std::move(window)) {}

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
    serve(context.paramHandles.client.take(), {});
    context.reply();
    co_return;
  }

  // Serves a caller, the Device Manager's or a window's.
  void serve(base::Channel client, block::Window window) {
    // Callers that have gone, with no call still being answered.
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle();
    });

    auto caller = std::make_unique<Caller>(
        *this,
        [this](base::Channel opened, block::Window part) {
          serve(std::move(opened), std::move(part));
        },
        std::move(window));
    caller->server =
        std::make_unique<rpc::Block::Server>(executor_, std::move(client), caller->service);
    caller->server->onEnded(&BlockService::ended, &caller->service);
    caller->server->start();
    callers_.push_back(std::move(caller));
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
  if (auto status = window_.usable(); status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  context.results().setBlockSize(kBlockSize);
  context.results().setBlockCount(window_.blocks(disk_.blocks()));
  context.results().setReadOnly(window_.readOnly());
  context.results().setMedium(::Medium::MEMORY);
  context.reply();
  co_return;
}

base::rpc::Handled BlockService::openWindow(OpenWindowContext context) {
  block::answerOpenWindow(window_, opened_, disk_.blocks(), open_, context);
  co_return;
}

base::Async<block::Moved> BlockService::transferOne(uint32_t bufferId, uint64_t block,
                                                    uint32_t count, uint64_t offset, bool writing) {

  if (!count) {
    co_return block::Moved{SystemCallError::kInvalid, 0};
  }

  if (auto status = window_.place(block, count, disk_.blocks(), writing, block);
      status != SystemCallError::kSuccess) {
    co_return block::Moved{status, 0};
  }

  auto length = static_cast<size_t>(count) * kBlockSize;
  std::shared_ptr<block::Buffer> buffer;
  if (auto found = buffers_.find(bufferId, offset, length, buffer);
      found != SystemCallError::kSuccess) {
    co_return block::Moved{found, 0};
  }

  auto *disk = disk_.contents() + block * kBlockSize;
  if (writing) {
    memcpy(disk, buffer->base() + offset, length);
  } else {
    memcpy(buffer->base() + offset, disk, length);
  }

  co_return block::Moved{SystemCallError::kSuccess, count};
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
    base::Pageset pages{context.paramHandles.registers.release()};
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
