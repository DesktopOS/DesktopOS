/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel's audio DSP under Sound Open Firmware's IPC4
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <cstdint>
#include <span>
#include <vector>

#include "common.h"
#include "pipelines.h"
#include "soffiles.h"

// The audio DSP of an Intel ACE controller (Meteor Lake and later), booted with Sound Open
// Firmware's IPC4 firmware and talked to through its IPC registers and mailboxes, as Linux's
// SOF drivers do for Wildcat Lake (sound/soc/sof/intel/mtl.c, lnl.c, ptl.c, hda-loader.c and
// ipc4*.c). See drivers/intelaudio/README.md#the-dsp.
namespace desktop::intelaudio {

class Dsp {
public:
  // The controller as the DSP needs it: its registers, its processing pipe and software position
  // in buffer capabilities, the DSP's own registers (PCI BAR 4), the device for memory the
  // controller reads, and the output stream that carries firmware to the DSP, by its index among
  // all streams and its tag.
  struct Controller {
    volatile uint8_t *registers;
    volatile uint8_t *processingPipe, *positions;
    volatile uint8_t *dsp;
    size_t dspSize;
    base::DeviceRef access;
    unsigned stream;
    uint8_t tag;
    bool wide;
  };
  // The firmware and its libraries, each as its file and what its manifest says; libraries[0]
  // is loaded as library 1.
  struct Files {
    std::vector<uint8_t> firmware;
    std::vector<std::vector<uint8_t>> libraries;
  };

  struct Reply {
    uint32_t primary = 0, extension = 0;
    std::vector<uint8_t> payload;
    uint32_t status() const { return primary & 0xffffff; }
  };

  // Parses the files; throws if one is refused.
  Dsp(base::Executor &executor, const Controller &controller, Files files);
  Dsp(const Dsp &) = delete;
  Dsp &operator=(const Dsp &) = delete;

  const sof::Image &firmware() const { return images_[0]; }
  // The firmware, then its libraries in the order they are loaded.
  std::span<const sof::Image> images() const { return images_; }
  // The module with `uuid` in the firmware or one of its libraries, or null.
  const sof::Module *module(const sof::Uuid &uuid) const;

  // Powers the DSP up and boots it: from the copy the ROM kept of the running firmware (IMR)
  // where it can, otherwise from the files, loading the libraries after it.
  base::Async<bool> boot();
  // Has the firmware save its context, for booting from IMR next time, and powers the DSP down.
  base::Async<bool> powerDown();
  bool running() const { return running_; }
  // The core and the subsystem told to power down, without waiting, for a device given up on.
  void halt();

  // Sends one message and waits for its reply, whose status the caller checks. A reply's payload,
  // for messages that have one, is read from the DSP's mailbox up to `capacity` bytes.
  base::Async<Reply> send(uint32_t primary, uint32_t extension,
                          std::span<const uint8_t> payload = {}, size_t capacity = 0,
                          uint64_t timeout = kTimeout);
  // A module's large configuration parameter, in mailbox-sized chunks.
  base::Async<bool> setLargeConfig(uint16_t module, uint8_t instance, uint8_t parameter,
                                   std::span<const uint8_t> data);
  base::Async<std::vector<uint8_t>> getLargeConfig(uint16_t module, uint8_t instance,
                                                   uint8_t parameter);
  // One of a path's messages, sent and its reply's status checked; throws if the DSP refuses it.
  // A large configuration parameter goes through setLargeConfig.
  base::Async<bool> run(const sof::Message &message);

  // What the controller's interrupt raised for the DSP: replies, notifications and the
  // acknowledgments of its doorbell. Called with the controller's interrupt held off.
  void interrupt();

  // Messages' primary words, as Linux's include/sound/sof/ipc4/header.h lays them out.
  // The two targets number their types apart, so 7 is SET_DX only to a module.
  enum class ModuleType : uint32_t { kGetLargeConfig = 3, kSetLargeConfig = 4, kSetDx = 7 };
  enum class GlobalType : uint32_t {
    kLoadLibrary = 24,
    kLoadLibraryPrepare = 25,
    kNotification = 27
  };
  static constexpr uint32_t kModuleTarget = 1u << 30, kReplyBit = 1u << 29;
  static constexpr uint32_t globalMessage(GlobalType type) {
    return static_cast<uint32_t>(type) << 24;
  }
  static constexpr uint32_t moduleMessage(ModuleType type, uint16_t module, uint8_t instance) {
    return kModuleTarget | static_cast<uint32_t>(type) << 24 | uint32_t{instance} << 16 | module;
  }
  static constexpr uint64_t kTimeout = 500'000;
  static constexpr size_t kMailboxSize = 4096;

private:
  template <typename T> T read(size_t offset) const {
    return *reinterpret_cast<volatile const T *>(dsp_ + offset);
  }
  template <typename T> void write(size_t offset, T value) {
    *reinterpret_cast<volatile T *>(dsp_ + offset) = value;
  }
  template <typename T> T readController(size_t offset) const {
    return *reinterpret_cast<volatile const T *>(controller_.registers + offset);
  }
  template <typename T> void writeController(size_t offset, T value) {
    *reinterpret_cast<volatile T *>(controller_.registers + offset) = value;
  }
  // Whether `offset` of the DSP's registers came to read `expected` under `mask` in time.
  base::Async<bool> poll(size_t offset, uint32_t mask, uint32_t expected, uint64_t timeout);

  base::Async<bool> powerSubsystem();
  void powerSubsystemDown();
  base::Async<bool> powerCore();
  base::Async<bool> powerCoreDown();
  base::Async<bool> enableInterrupts(bool enable);
  // The ROM's handshake: the purge request (or, from IMR, none), core 0, and the ROM's answer.
  base::Async<bool> startRom(bool fromImr);
  base::Async<bool> coldBoot();
  // Boots the copy in IMR until its firmware is ready; false, with the core down, if it does not.
  base::Async<bool> imrBoot();
  base::Async<bool> waitReady();
  base::Async<bool> loadLibrary(unsigned library);
  base::Async<bool> readConfig();

  // The stream that carries an image to the DSP, set up with its payload and taken down after.
  struct Transfer;
  base::Async<bool> prepareTransfer(Transfer &transfer, std::span<const uint8_t> payload);
  void startTransfer();
  base::Async<bool> endTransfer(Transfer &transfer);

  base::Executor &executor_;
  Controller controller_;
  volatile uint8_t *dsp_;
  size_t stream_;
  Files files_;
  std::vector<sof::Image> images_;
  base::AsyncMutex sending_;
  Events events_;
  // Where the interrupt-enable register's pointer led, and its status beside it.
  size_t interruptEnable_ = 0;
  bool powered_ = false, running_ = false, booted_ = false, imrBroken_ = false;
  // Whether the firmware keeps its whole context across a boot from IMR, and, where it does not,
  // whether its ready notification said the libraries came back.
  bool contextSaved_ = true, librariesRestored_ = false;
  bool ready_ = false, saidImr_ = false;
  // The reply being waited for, and the doorbell's acknowledgment.
  bool waiting_ = false, replied_ = false;
  size_t capacity_ = 0;
  Reply reply_;
};

} // namespace desktop::intelaudio
