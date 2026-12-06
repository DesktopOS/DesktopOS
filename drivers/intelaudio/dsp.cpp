/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel's audio DSP under Sound Open Firmware's IPC4
 *   Desktop Drivers
 **********************************************************/
#include "dsp.h"

#include <atomic>
#include <base/log.h>
#include <base/vmar.h>
#include <cstring>
#include <exception>
#include <utility>

// The sequences are those of Linux's sound/soc/sof/intel/mtl.c, lnl.c, hda-loader.c and
// hda-stream.c and of sound/soc/sof/ipc4.c and ipc4-loader.c, which are under the BSD 3-clause
// license as well as the GPL.
namespace desktop::intelaudio {
namespace {
// The DSP's registers (PCI BAR 4).
constexpr size_t kSubsystem = 0x1000; // HFDSSCS
constexpr uint32_t kSubsystemPower = 1u << 16, kSubsystemPowered = 1u << 24;
constexpr size_t kInterruptPointer = 0x1108; // HFINTIPPTR
constexpr size_t kHostIpcEnable = 0x1140;    // HfHIPCIE
constexpr size_t kPowerControl = 0x1d18;     // HFPWRCTL
constexpr uint32_t kSoundWirePower = 1u << 9;
constexpr size_t kPowerControl2 = 0x1d20, kPowerStatus2 = 0x1d24; // HFPWRCTL2, HFPWRSTS2
constexpr size_t kCore = 0x178d04;                                // DSP2CXCTL, the primary core's
constexpr uint32_t kCorePower = 1u << 0, kCorePowered = 1u << 8;
constexpr uint32_t kCoreOwner = 3u << 24, kHostOwns = 2u << 24;
constexpr size_t kRomStatus = 0x160200, kRomError = 0x160204; // HFDSC
constexpr uint32_t kRomState = 0xffffff, kInitDone = 1, kFirmwareEntered = 5;
// IPC: the DSP's doorbell to the host and the host's acknowledgment, the host's doorbell and the
// DSP's acknowledgment, their interrupt enables, and the extension words.
constexpr size_t kTargetDoorbell = 0x73200, kTargetAck = 0x73204;
constexpr size_t kInitiatorDoorbell = 0x73210, kInitiatorAck = 0x73214;
constexpr size_t kIpcControl = 0x73228, kTargetExtension = 0x73300, kInitiatorExtension = 0x73380;
constexpr uint32_t kBusy = 1u << 31, kDone = 1u << 31;
constexpr uint32_t kBusyInterrupt = 1u << 0, kDoneInterrupt = 1u << 1;
constexpr uint32_t kIpcInterrupt = 1u << 0, kSoundWireInterrupt = 1u << 6;
// The mailboxes: what the DSP sends (replies' and notifications' payloads), and what the host
// does.
constexpr size_t kUplink = 0x181000, kDownlink = 0x188000;
// The ROM's control message: purge and boot the firmware the DMA with an ID brings, or boot what
// IMR keeps.
constexpr uint32_t kRomControl = 1u << 24, kPurge = 1u << 14;
// A large configuration's blocks; notifications' types, and the bit of the firmware's ready one
// that says its libraries came back from IMR.
constexpr uint32_t kFirstBlock = 1u << 29, kLastBlock = 1u << 28;
constexpr uint32_t kFirmwareReady = 8, kExceptionCaught = 10, kLibrariesRestored = 1u << 15;
constexpr uint8_t kFirmwareConfig = 7;
constexpr uint32_t kFirmwareVersion = 0, kContextSave = 29;
// Statuses a reply has for a message the firmware does not take.
constexpr uint32_t kUnsupported = 2, kUnavailable = 15;

// The controller's stream registers, and its capabilities'.
constexpr size_t kIntctl = 0x20;
constexpr size_t kStatus = 3, kFifoSize = 0x10, kFormat = 0x12, kLastIndex = 0x0c;
constexpr size_t kLength = 8, kListLow = 0x18, kListHigh = 0x1c;
constexpr uint8_t kStreamReset = 1, kStreamRun = 2, kStreamInterrupts = 0x1c;
constexpr size_t kPipeControl = 4;     // PPCTL
constexpr size_t kPositionControl = 4; // SPBFCCTL
// A firmware image goes as 32-bit mono at 48 kHz, as Linux's HDA_CL_STREAM_FORMAT.
constexpr uint16_t kLoaderFormat = 0x40;
constexpr size_t kPage = 4096, kListEntries = 256;
constexpr unsigned kRomAttempts = 3;

struct Descriptor {
  uint64_t address;
  uint32_t length;
  uint32_t interrupt;
};
static_assert(sizeof(Descriptor) == 16);

uint32_t le32(const uint8_t *bytes) {
  return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 | uint32_t(bytes[2]) << 16 |
         uint32_t(bytes[3]) << 24;
}
} // namespace

struct Dsp::Transfer {
  base::Pageset pages;
  base::Vmar mapping;
  std::vector<uint64_t> addresses;
};

Dsp::Dsp(base::Executor &executor, const Controller &controller, Files files)
    : executor_(executor), controller_(controller), dsp_(controller.dsp),
      stream_(0x80 + 0x20 * size_t{controller.stream}), files_(std::move(files)),
      sending_(executor), events_(executor) {
  images_.resize(1 + files_.libraries.size());
  if (auto refused = sof::parseImage(files_.firmware, 0, images_[0])) {
    base::logError("The DSP's firmware was refused: %s.", refused);
    require(false, "the DSP's firmware was refused");
  }
  for (size_t index = 0; index < files_.libraries.size(); ++index) {
    if (auto refused =
            sof::parseImage(files_.libraries[index], unsigned(index + 1), images_[index + 1])) {
      base::logError("The DSP's library %zu was refused: %s.", index + 1, refused);
      require(false, "a DSP library was refused");
    }
  }
}

const sof::Module *Dsp::module(const sof::Uuid &uuid) const {
  for (auto &image : images_)
    if (auto *found = image.module(uuid))
      return found;
  return nullptr;
}

base::Async<bool> Dsp::poll(size_t offset, uint32_t mask, uint32_t expected, uint64_t timeout) {
  auto deadline = now() + timeout;
  for (;;) {
    if ((read<uint32_t>(offset) & mask) == expected)
      co_return true;
    if (now() >= deadline)
      co_return (read<uint32_t>(offset) & mask) == expected;
    co_await delay(executor_, std::min<uint64_t>(500, timeout / 10 + 10));
  }
}

// As mtl_dsp_pre_fw_run: the subsystem, its high-power domain, and SoundWire's I/O, which Linux
// still sets in the older register.
base::Async<bool> Dsp::powerSubsystem() {
  if (read<uint32_t>(kSubsystem) & kSubsystemPowered) {
    co_await powerCoreDown();
    powerSubsystemDown();
    co_await poll(kSubsystem, kSubsystemPowered, 0, 50000);
  }
  write<uint32_t>(kSubsystem, read<uint32_t>(kSubsystem) | kSubsystemPower);
  co_await delay(executor_, 1000);
  require(co_await poll(kSubsystem, kSubsystemPowered, kSubsystemPowered, 50000),
          "the DSP subsystem did not power up");
  write<uint32_t>(kPowerControl2, read<uint32_t>(kPowerControl2) | 1);
  co_await delay(executor_, 1000);
  require(co_await poll(kPowerStatus2, 1, 1, 50000), "the DSP's power domain did not come up");
  write<uint32_t>(kPowerControl, read<uint32_t>(kPowerControl) | kSoundWirePower);
  powered_ = true;
  co_return true;
}

void Dsp::powerSubsystemDown() {
  write<uint32_t>(kSubsystem, read<uint32_t>(kSubsystem) & ~kSubsystemPower);
  powered_ = false;
}

base::Async<bool> Dsp::powerCore() {
  if (read<uint32_t>(kCore) & kCorePowered)
    co_return true;
  write<uint32_t>(kCore, (read<uint32_t>(kCore) & ~kCoreOwner) | kHostOwns);
  write<uint32_t>(kCore, read<uint32_t>(kCore) | kCorePower);
  co_await delay(executor_, 1000);
  require(co_await poll(kCore, kCorePowered, kCorePowered, 50000),
          "the DSP's core did not power up");
  co_return true;
}

base::Async<bool> Dsp::powerCoreDown() {
  if (!(read<uint32_t>(kCore) & kCorePowered))
    co_return true;
  write<uint32_t>(kCore, read<uint32_t>(kCore) & ~kCorePower);
  co_await delay(executor_, 1000);
  co_return co_await poll(kCore, kCorePowered, 0, 50000);
}

// The IPC and SoundWire interrupts through the register HFINTIPPTR points to, then the host's IPC
// interrupt, each read back as Linux reads them; then the doorbells' interrupts.
base::Async<bool> Dsp::enableInterrupts(bool enable) {
  if (enable) {
    interruptEnable_ = read<uint32_t>(kInterruptPointer) & 0x1fffff;
    require(interruptEnable_ && interruptEnable_ + 0x24 <= controller_.dspSize,
            "the DSP's interrupt registers are outside its BAR");
  }
  if (!interruptEnable_)
    co_return true;
  if (!enable)
    write<uint32_t>(kIpcControl, read<uint32_t>(kIpcControl) & ~(kBusyInterrupt | kDoneInterrupt));
  constexpr uint32_t sources = kIpcInterrupt | kSoundWireInterrupt;
  auto current = read<uint32_t>(interruptEnable_);
  write<uint32_t>(interruptEnable_, enable ? current | sources : current & ~sources);
  bool okay = co_await poll(interruptEnable_, sources, enable ? sources : 0, 50000);
  write<uint32_t>(kHostIpcEnable, enable ? read<uint32_t>(kHostIpcEnable) | 1
                                         : read<uint32_t>(kHostIpcEnable) & ~1u);
  okay = co_await poll(kHostIpcEnable, 1, enable ? 1 : 0, 50000) && okay;
  if (enable)
    write<uint32_t>(kIpcControl, read<uint32_t>(kIpcControl) | kBusyInterrupt | kDoneInterrupt);
  co_return okay;
}

// As mtl_dsp_cl_init: the ROM is told what to boot before the core runs, and answers once it has
// the message; its interrupts are enabled only then. A cold boot waits for the ROM to be ready
// for the DMA, a boot from IMR for the firmware to have been entered.
base::Async<bool> Dsp::startRom(bool fromImr) {
  uint32_t control = kRomControl;
  if (!fromImr)
    control |= kPurge | uint32_t(controller_.tag - 1) << 9;
  write<uint32_t>(kInitiatorDoorbell, control | kBusy);
  co_await powerCore();
  if (!co_await poll(kInitiatorAck, kDone, kDone, 500000)) {
    base::logWarning("The DSP's ROM did not answer (status %#x, error %#x).",
                     read<uint32_t>(kRomStatus), read<uint32_t>(kRomError));
    co_return false;
  }
  write<uint32_t>(kInitiatorAck, read<uint32_t>(kInitiatorAck) | kDone);
  require(co_await enableInterrupts(true), "the DSP's interrupts did not enable");
  auto awaited = fromImr ? kFirmwareEntered : kInitDone;
  if (!co_await poll(kRomStatus, kRomState, awaited, 300000)) {
    base::logWarning("The DSP's ROM did not get ready (status %#x, error %#x).",
                     read<uint32_t>(kRomStatus), read<uint32_t>(kRomError));
    co_return false;
  }
  co_return true;
}

base::Async<bool> Dsp::prepareTransfer(Transfer &transfer, std::span<const uint8_t> payload) {
  size_t pages = (payload.size() + kPage - 1) / kPage;
  require(pages >= 2 && pages <= kListEntries, "a DSP image's size is out of range");
  transfer.addresses.resize(pages + 1);
  transfer.pages = controller_.access.allocate(
      (pages + 1) * kPage, controller_.wide ? 0 : uint64_t{1} << 32, transfer.addresses.data());
  transfer.mapping = base::Vmar::reserve(kCurrentAddressSpace, (pages + 1) * kPage);
  auto *memory = reinterpret_cast<uint8_t *>(
      transfer.mapping.map(transfer.pages, (pages + 1) * kPage, MemoryPermissions::kReadWrite));
  auto *list = reinterpret_cast<Descriptor *>(memory);
  for (size_t page = 0; page < pages; ++page) {
    auto length = std::min(kPage, payload.size() - page * kPage);
    std::memcpy(memory + (page + 1) * kPage, payload.data() + page * kPage, length);
    list[page] = {transfer.addresses[page + 1], static_cast<uint32_t>(length), 0};
  }
  std::atomic_thread_fence(std::memory_order_seq_cst);

  // As hda_dsp_stream_hw_params: the stream decoupled from its link, stopped and reset, then given
  // its list, tag, length and format.
  auto bit = uint32_t{1} << controller_.stream;
  auto *pipe = controller_.processingPipe;
  auto pipeControl = [&] { return reinterpret_cast<volatile uint32_t *>(pipe + kPipeControl); };
  *pipeControl() = *pipeControl() | bit;
  writeController<uint8_t>(stream_, 0);
  writeController<uint8_t>(stream_ + kStatus, kStreamInterrupts);
  writeController<uint8_t>(stream_, kStreamReset);
  for (int tries = 0; tries < 300 && !(readController<uint8_t>(stream_) & kStreamReset); ++tries)
    co_await delay(executor_, 10);
  writeController<uint8_t>(stream_, 0);
  for (int tries = 0; tries < 300 && (readController<uint8_t>(stream_) & kStreamReset); ++tries)
    co_await delay(executor_, 10);
  require(!(readController<uint8_t>(stream_) & kStreamReset),
          "the DSP's loader stream did not reset");
  writeController<uint32_t>(stream_ + kListLow, 0);
  writeController<uint32_t>(stream_ + kListHigh, 0);
  writeController<uint8_t>(stream_ + kStatus, kStreamInterrupts);
  writeController<uint8_t>(stream_ + 2, static_cast<uint8_t>(controller_.tag << 4));
  writeController<uint32_t>(stream_ + kLength, static_cast<uint32_t>(payload.size()));
  writeController<uint16_t>(stream_ + kFormat, kLoaderFormat);
  writeController<uint16_t>(stream_ + kLastIndex, static_cast<uint16_t>(pages - 1));
  writeController<uint32_t>(stream_ + kListLow, static_cast<uint32_t>(transfer.addresses[0]));
  writeController<uint32_t>(stream_ + kListHigh,
                            static_cast<uint32_t>(transfer.addresses[0] >> 32));
  writeController<uint8_t>(stream_, kStreamInterrupts);
  // The software position in buffer at the image's end, so the DMA stops there.
  auto *positions = controller_.positions;
  auto *positionControl = reinterpret_cast<volatile uint32_t *>(positions + kPositionControl);
  *positionControl = *positionControl | bit;
  *reinterpret_cast<volatile uint32_t *>(positions + 8 + 8 * size_t{controller_.stream}) =
      static_cast<uint32_t>(payload.size());
  co_return true;
}

void Dsp::startTransfer() {
  writeController<uint32_t>(kIntctl,
                            readController<uint32_t>(kIntctl) | uint32_t{1} << controller_.stream);
  writeController<uint8_t>(stream_, kStreamInterrupts | kStreamRun);
}

// As hda_cl_cleanup: the stream stopped, its position limit taken away, coupled to its link again
// and its list cleared; then the memory goes.
base::Async<bool> Dsp::endTransfer(Transfer &transfer) {
  writeController<uint8_t>(stream_, 0);
  bool stopped = false;
  for (int tries = 0; tries < 100 && !stopped; ++tries) {
    stopped = !(readController<uint8_t>(stream_) & kStreamRun);
    if (!stopped)
      co_await delay(executor_, 10);
  }
  writeController<uint8_t>(stream_ + kStatus, kStreamInterrupts);
  auto bit = uint32_t{1} << controller_.stream;
  auto *positions = controller_.positions;
  *reinterpret_cast<volatile uint32_t *>(positions + 8 + 8 * size_t{controller_.stream}) = 0;
  auto *positionControl = reinterpret_cast<volatile uint32_t *>(positions + kPositionControl);
  *positionControl = *positionControl & ~bit;
  auto *pipeControl =
      reinterpret_cast<volatile uint32_t *>(controller_.processingPipe + kPipeControl);
  *pipeControl = *pipeControl & ~bit;
  writeController<uint32_t>(stream_ + kListLow, 0);
  writeController<uint32_t>(stream_ + kListHigh, 0);
  writeController<uint32_t>(stream_, 0);
  if (stopped && transfer.pages.valid()) {
    transfer.mapping = {};
    controller_.access.unmap(transfer.pages.handle());
  }
  transfer = {};
  require(stopped, "the DSP's loader stream did not stop");
  co_return true;
}

// As hda_dsp_cl_boot_firmware: the image's payload ready on the loader stream, the ROM's
// handshake (tried three times), then the DMA, until the firmware has been entered.
base::Async<bool> Dsp::coldBoot() {
  Transfer transfer;
  co_await prepareTransfer(transfer, images_[0].payload);
  bool started = false;
  for (unsigned attempt = 0; attempt < kRomAttempts && !started; ++attempt) {
    started = co_await startRom(false);
    if (!started) {
      co_await enableInterrupts(false);
      co_await powerCoreDown();
    }
  }
  if (!started) {
    co_await endTransfer(transfer);
    require(false, "the DSP's ROM did not start");
  }
  startTransfer();
  bool entered = co_await poll(kRomStatus, kRomState, kFirmwareEntered, 3000000);
  if (!entered)
    base::logError("The DSP did not enter its firmware (status %#x, error %#x).",
                   read<uint32_t>(kRomStatus), read<uint32_t>(kRomError));
  co_await endTransfer(transfer);
  require(entered, "the DSP did not enter its firmware");
  co_return true;
}

base::Async<bool> Dsp::imrBoot() {
  try {
    if (co_await startRom(true)) {
      co_await waitReady();
      co_return true;
    }
  } catch (const std::exception &error) {
    base::logWarning("The DSP did not boot from IMR: %s.", error.what());
  }
  ready_ = false;
  co_await enableInterrupts(false);
  co_await powerCoreDown();
  co_return false;
}

base::Async<bool> Dsp::waitReady() {
  if (!co_await events_.wait(2000000, [&] { return ready_; }))
    require(false, "the DSP's firmware did not report ready");
  co_return true;
}

// As hda_dsp_ipc4_load_library: the library's payload on the loader stream, the firmware told to
// expect it (where it takes the message), the DMA started, and the firmware told to load it.
base::Async<bool> Dsp::loadLibrary(unsigned library) {
  Transfer transfer;
  co_await prepareTransfer(transfer, images_[library].payload);
  auto dma = uint32_t(controller_.tag - 1);
  bool loaded = false;
  std::exception_ptr failure;
  try {
    auto prepared = co_await send(globalMessage(GlobalType::kLoadLibraryPrepare) | dma, 0);
    bool expecting = prepared.status() == 0;
    require(expecting || prepared.status() == kUnsupported || prepared.status() == kUnavailable,
            "the DSP refused to prepare for a library");
    if (expecting) {
      auto deadline = now() + 3000000;
      while (!readController<uint16_t>(stream_ + kFifoSize) && now() < deadline)
        co_await delay(executor_, 1000);
      if (!readController<uint16_t>(stream_ + kFifoSize))
        base::logWarning("The DSP's loader stream did not get its FIFO for library %u.", library);
    }
    startTransfer();
    auto reply = co_await send(globalMessage(GlobalType::kLoadLibrary) | library << 16 | dma, 0, {},
                               0, 3000000);
    if (reply.status())
      base::logError("The DSP did not load library %u (status %u).", library, reply.status());
    loaded = reply.status() == 0;
  } catch (...) {
    failure = std::current_exception();
  }
  co_await endTransfer(transfer);
  if (failure)
    std::rethrow_exception(failure);
  require(loaded, "the DSP did not load a library");
  co_return true;
}

// FW_CONFIG, as sof_ipc4_query_fw_configuration reads it: the version that booted and whether
// the firmware keeps its context, libraries included, across a boot from IMR.
base::Async<bool> Dsp::readConfig() {
  auto config = co_await getLargeConfig(0, 0, kFirmwareConfig);
  for (size_t at = 0; at + 8 <= config.size();) {
    auto type = le32(&config[at]), size = le32(&config[at + 4]);
    if (size > config.size() - at - 8)
      break;
    auto *value = &config[at + 8];
    if (type == kFirmwareVersion && size >= 8)
      base::logInfo("The DSP booted firmware %u.%u.%u.%u.", value[0] | value[1] << 8,
                    value[2] | value[3] << 8, value[4] | value[5] << 8, value[6] | value[7] << 8);
    else if (type == kContextSave && size >= 4)
      contextSaved_ = le32(value) != 0;
    at += 8 + size;
  }
  co_return true;
}

base::Async<bool> Dsp::boot() {
  if (running_)
    co_return true;
  ready_ = false;
  auto began = now();
  co_await powerSubsystem();
  bool fromImr = booted_ && !imrBroken_ && co_await imrBoot();
  std::exception_ptr failure;
  try {
    if (!fromImr) {
      if (booted_)
        base::logInfo("The DSP boots from its files: it could not boot from IMR.");
      co_await coldBoot();
      co_await waitReady();
    } else if (!std::exchange(saidImr_, true)) {
      base::logInfo("The DSP boots from IMR (%llu ms), its libraries %s.",
                    static_cast<unsigned long long>((now() - began) / 1000),
                    contextSaved_ || librariesRestored_ ? "with it" : "from their files");
    }
    running_ = true;
    if (!fromImr || !(contextSaved_ || librariesRestored_))
      for (unsigned library = 1; library < images_.size(); ++library)
        co_await loadLibrary(library);
    if (!booted_)
      co_await readConfig();
  } catch (...) {
    failure = std::current_exception();
  }
  if (failure) {
    running_ = false;
    imrBroken_ = true;
    co_await enableInterrupts(false);
    co_await powerCoreDown();
    powerSubsystemDown();
    std::rethrow_exception(failure);
  }
  booted_ = true;
  imrBroken_ = false;
  co_return true;
}

// As Linux's runtime suspend of the DSP: SET_DX says that core 0 is going down, for which the
// firmware saves its context to IMR; then its interrupts go, and the core and the subsystem power
// down. A firmware that did not save boots from its files next time.
base::Async<bool> Dsp::powerDown() {
  if (running_) {
    const uint32_t state[] = {1, 0};
    try {
      auto reply =
          co_await send(moduleMessage(ModuleType::kSetDx, 0, 0), 0,
                        std::span(reinterpret_cast<const uint8_t *>(state), sizeof(state)));
      if (reply.status()) {
        base::logWarning("The DSP did not save its context (status %u).", reply.status());
        imrBroken_ = true;
      }
    } catch (const std::exception &error) {
      base::logWarning("The DSP did not save its context: %s.", error.what());
      imrBroken_ = true;
    }
  }
  running_ = false;
  co_await enableInterrupts(false);
  bool down = co_await powerCoreDown();
  powerSubsystemDown();
  down = co_await poll(kSubsystem, kSubsystemPowered, 0, 50000) && down;
  if (!down)
    base::logWarning("The DSP did not power down.");
  co_return down;
}

void Dsp::halt() {
  running_ = false;
  write<uint32_t>(kIpcControl, 0);
  write<uint32_t>(kCore, read<uint32_t>(kCore) & ~kCorePower);
  powerSubsystemDown();
}

base::Async<Dsp::Reply> Dsp::send(uint32_t primary, uint32_t extension,
                                  std::span<const uint8_t> payload, size_t capacity,
                                  uint64_t timeout) {
  require(powered_, "the DSP is not powered");
  require(payload.size() <= kMailboxSize, "a DSP message is too large");
  auto held = co_await sending_.lock();
  // The previous message's doorbell has to have been taken.
  if (!co_await events_.wait(timeout,
                             [&] { return !(read<uint32_t>(kInitiatorDoorbell) & kBusy); }))
    require(false, "the DSP did not take its last message");
  for (size_t at = 0; at < payload.size(); at += 4) {
    uint32_t word = 0;
    std::memcpy(&word, payload.data() + at, std::min<size_t>(4, payload.size() - at));
    write<uint32_t>(kDownlink + at, word);
  }
  reply_ = {};
  capacity_ = capacity;
  replied_ = false;
  waiting_ = true;
  write<uint32_t>(kInitiatorExtension, extension);
  write<uint32_t>(kInitiatorDoorbell, primary | kBusy);
  bool answered = co_await events_.wait(timeout, [&] { return replied_; });
  waiting_ = false;
  if (!answered) {
    base::logError("The DSP did not answer %#x|%#x (status %#x).", primary, extension,
                   read<uint32_t>(kRomStatus));
    require(false, "the DSP did not answer");
  }
  co_return std::move(reply_);
}

// As sof_ipc4_set_get_data: the first chunk says the whole size, later ones their offset, and the
// last is marked.
base::Async<bool> Dsp::setLargeConfig(uint16_t module, uint8_t instance, uint8_t parameter,
                                      std::span<const uint8_t> data) {
  size_t offset = 0;
  do {
    auto chunk = std::min(kMailboxSize, data.size() - offset);
    uint32_t extension = uint32_t{parameter} << 20;
    extension |=
        offset ? static_cast<uint32_t>(offset) : static_cast<uint32_t>(data.size()) | kFirstBlock;
    if (offset + chunk == data.size())
      extension |= kLastBlock;
    auto reply = co_await send(moduleMessage(ModuleType::kSetLargeConfig, module, instance),
                               extension, data.subspan(offset, chunk));
    if (reply.status()) {
      base::logError("The DSP refused parameter %u of module %#x.%u (status %u).", parameter,
                     module, instance, reply.status());
      require(false, "the DSP refused a module's configuration");
    }
    offset += chunk;
  } while (offset < data.size());
  co_return true;
}

base::Async<std::vector<uint8_t>> Dsp::getLargeConfig(uint16_t module, uint8_t instance,
                                                      uint8_t parameter) {
  uint32_t extension = uint32_t{parameter} << 20 | kFirstBlock | kMailboxSize;
  auto reply = co_await send(moduleMessage(ModuleType::kGetLargeConfig, module, instance),
                             extension, {}, kMailboxSize);
  if (reply.status()) {
    base::logError("The DSP did not give parameter %u of module %#x.%u (status %u).", parameter,
                   module, instance, reply.status());
    require(false, "the DSP did not give a module's configuration");
  }
  co_return std::move(reply.payload);
}

base::Async<bool> Dsp::run(const sof::Message &message) {
  if ((message.primary & 0xff000000) == moduleMessage(ModuleType::kSetLargeConfig, 0, 0))
    co_return co_await setLargeConfig(
        static_cast<uint16_t>(message.primary), static_cast<uint8_t>(message.primary >> 16),
        static_cast<uint8_t>(message.extension >> 20), message.payload);
  auto reply = co_await send(message.primary, message.extension, message.payload);
  if (reply.status()) {
    base::logError("The DSP refused message %#x|%#x (status %u).", message.primary,
                   message.extension, reply.status());
    require(false, "the DSP refused a message for a path");
  }
  co_return true;
}

// As mtl_ipc_irq_thread: the doorbell's acknowledgment cleared with its interrupt masked, then a
// reply or notification taken, its payload read, and the DSP's doorbell released.
void Dsp::interrupt() {
  if (!powered_ || !interruptEnable_)
    return;
  if (!(read<uint32_t>(interruptEnable_ + 0x20) & kIpcInterrupt))
    return;
  if (read<uint32_t>(kInitiatorAck) & kDone) {
    write<uint32_t>(kIpcControl, read<uint32_t>(kIpcControl) & ~kDoneInterrupt);
    write<uint32_t>(kInitiatorAck, read<uint32_t>(kInitiatorAck) | kDone);
    write<uint32_t>(kIpcControl, read<uint32_t>(kIpcControl) | kDoneInterrupt);
  }
  auto doorbell = read<uint32_t>(kTargetDoorbell);
  if (doorbell & kBusy) {
    auto primary = doorbell & ~kBusy;
    auto extension = read<uint32_t>(kTargetExtension);
    if (primary & kReplyBit) {
      if (waiting_ && !replied_) {
        reply_.primary = primary;
        reply_.extension = extension;
        // A large configuration's first block says how much of it there is.
        auto size = capacity_;
        if (extension & kFirstBlock)
          size = std::min<size_t>(size, extension & 0xfffff);
        if (reply_.status())
          size = 0;
        reply_.payload.resize(size);
        for (size_t at = 0; at < size; at += 4) {
          auto word = read<uint32_t>(kUplink + at);
          std::memcpy(reply_.payload.data() + at, &word, std::min<size_t>(4, size - at));
        }
        replied_ = true;
      } else {
        base::logWarning("The DSP sent a reply no message waited for (%#x|%#x).", primary,
                         extension);
      }
    } else if ((primary & 0x1f000000) == globalMessage(GlobalType::kNotification)) {
      auto type = (primary >> 16) & 0xff;
      if (type == kFirmwareReady) {
        librariesRestored_ = primary & kLibrariesRestored;
        ready_ = true;
      } else if (type == kExceptionCaught) {
        base::logError("The DSP's firmware caught an exception (%#x|%#x).", primary, extension);
      } else {
        base::logDebug("The DSP sent notification %u (%#x|%#x).", type, primary, extension);
      }
    } else {
      base::logWarning("The DSP sent an unknown message (%#x|%#x).", primary, extension);
    }
    write<uint32_t>(kTargetDoorbell, read<uint32_t>(kTargetDoorbell) | kBusy);
    write<uint32_t>(kTargetAck, read<uint32_t>(kTargetAck) & ~kBusy);
  }
  events_.notify();
}

} // namespace desktop::intelaudio
