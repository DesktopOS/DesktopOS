/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Realtek RTL8168 network driver
 *   Desktop Drivers
 **********************************************************/
#include "../ethernet/device.h"

#include <array>
#include <atomic>
#include <base/channel.h>
#include <base/device.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <chrono>
#include <ctime>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <pci.capnp.h>
#include <pci.rpc.h>
#include <pci/pci.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <unistd.h>
#include <vector>

// Realtek does not document this chip publicly. Its register offsets and bits, PHY parameters and
// start sequence are Realtek's own, from its BSD-licensed driver for FreeBSD (if_re.c 1.102.01,
// FreeBSD's net/realtek-re-kmod), where XID 0x502 is MACFG_67: re_hw_phy_config_8168ep_2 and the
// PWM-mode writes after it in re_hw_phy_config, and re_hw_common. Linux's r8169 driver
// (r8169_main.c, r8169_phy_config.c) carries the same values in a more compact form, and the
// function names in comments are Linux's, as the easier reference to follow; no code is taken from
// either. See drivers/ethernet.md#rtl8168.
namespace desktop::rtl8168 {
namespace {
constexpr size_t kPageSize = 0x1000;

// The register window is the first memory base address register, number 2; number 0 is the same
// registers in I/O space.
constexpr unsigned kRegisterBar = 2;

// One descriptor per buffer in each direction, so posting and sending never find a ring full. At
// 1 Gb/s the receive ring holds 12 ms of full-sized frames, which is how late the driver or its
// client may run before the chip has nowhere to put what arrives. 1024 is the most the chip takes.
constexpr uint32_t kReceiveRingSize = 1024;
constexpr uint32_t kTransmitRingSize = 256;
constexpr uint32_t kBufferSize = 2048;
static_assert(kPageSize % kBufferSize == 0);

// Descriptor rings must be 256-byte aligned. Both fit in the Device Manager's pool.
constexpr size_t kDescriptorSize = 16;
constexpr size_t kTransmitRing = 0;
constexpr size_t kReceiveRing = kTransmitRingSize * kDescriptorSize;
constexpr size_t kDmaSize = 5 * kPageSize;
static_assert(kReceiveRing % 256 == 0 &&
              kReceiveRing + kReceiveRingSize * kDescriptorSize <= kDmaSize);

// MAC registers.
constexpr size_t kMac0 = 0x00;
constexpr size_t kMac4 = 0x04;
constexpr size_t kMulticast0 = 0x08;
constexpr size_t kTransmitRingLow = 0x20;
constexpr size_t kTransmitRingHigh = 0x24;
constexpr size_t kEeeLed = 0x1b;
constexpr size_t kChipCommand = 0x37;
constexpr size_t kTransmitPoll = 0x38;
constexpr size_t kInterruptMask = 0x3c;
constexpr size_t kInterruptStatus = 0x3e;
constexpr size_t kTransmitConfiguration = 0x40;
constexpr size_t kReceiveConfiguration = 0x44;
constexpr size_t kConfigurationLock = 0x50;
constexpr size_t kConfig2 = 0x53;
constexpr size_t kConfig3 = 0x54;
constexpr size_t kConfig5 = 0x56;
constexpr size_t kPhyStatus = 0x6c;
constexpr size_t kPowerManagementControl = 0x6f;
constexpr size_t kEriData = 0x70;
constexpr size_t kEriAccess = 0x74;
constexpr size_t kEphyAccess = 0x80;
constexpr size_t kMacOcp = 0xb0;
constexpr size_t kPhyOcp = 0xb8;
constexpr size_t kPowerFlags = 0xd0;
constexpr size_t kMcu = 0xd3;
constexpr size_t kReceiveMaximum = 0xda;
constexpr size_t kCPlusCommand = 0xe0;
constexpr size_t kInterruptMitigation = 0xe2;
constexpr size_t kReceiveRingLow = 0xe4;
constexpr size_t kReceiveRingHigh = 0xe8;
constexpr size_t kMaximumTransmit = 0xec;
constexpr size_t kMisc = 0xf0;
constexpr size_t kMisc1 = 0xf2;
constexpr size_t kOobControl0 = 0xf8;
constexpr size_t kOobControl2 = 0xf9;
constexpr size_t kOobStatus = 0xfb;

// Interrupt status and mask.
constexpr uint16_t kReceiveOk = 0x0001;
constexpr uint16_t kReceiveError = 0x0002;
constexpr uint16_t kTransmitOk = 0x0004;
constexpr uint16_t kTransmitError = 0x0008;
// The chip had a frame and no descriptor for it, or its receive FIFO overflowed. Never unmasked, as
// the frames already received raise their own interrupt; read from the status to count them.
constexpr uint16_t kReceiveUnavailable = 0x0010;
constexpr uint16_t kLinkChange = 0x0020;
constexpr uint16_t kReceiveOverflow = 0x0040;
constexpr uint16_t kFramesInterrupts =
    kReceiveOk | kReceiveError | kTransmitOk | kTransmitError | kLinkChange;

constexpr uint8_t kCommandReset = 0x10;
constexpr uint8_t kCommandReceive = 0x08;
constexpr uint8_t kCommandTransmit = 0x04;
constexpr uint8_t kPollNormal = 0x40;

constexpr uint8_t kUnlock = 0xc0;
constexpr uint8_t kLock = 0x00;

// Receive configuration: interrupt per frame, multiple receive FIFO, unlimited DMA burst, early
// receive off, and which frames to accept.
constexpr uint32_t kReceiveSettings = (1u << 15) | (1u << 14) | (7u << 8) | (1u << 11);
constexpr uint32_t kAcceptMask = 0x3f;
constexpr uint32_t kAcceptBroadcast = 0x08;
constexpr uint32_t kAcceptMulticast = 0x04;
constexpr uint32_t kAcceptMine = 0x02;

// Transmit configuration: unlimited DMA burst, the shortest interframe gap, automatic FIFO.
constexpr uint32_t kTransmitSettings = (7u << 8) | (3u << 24) | (1u << 7);
constexpr uint32_t kTransmitEmpty = 1u << 11;

constexpr uint8_t kAspmEnable = 0x01;
constexpr uint8_t kClockRequestEnable = 0x80;
constexpr uint8_t kReadyToL23 = 0x02;
constexpr uint8_t kPfmEnable = 0x40;
constexpr uint8_t kTransmit10MPowerSave = 0x80;
constexpr uint8_t kPfmD3ColdEnable = 0x40;

// Waking from D3 when a link comes up: Config3's LinkUp, Config2's PME_SIGNAL, which lets the chip
// signal a PME, and the bits keeping its PLL running in D3hot and D3cold, without which the PHY
// cannot see a link (Linux's __rtl8169_set_wol for WAKE_PHY and rtl_set_d3_pll_down).
constexpr uint8_t kWakeOnLinkUp = 0x10;
constexpr uint8_t kPmeSignal = 0x20;
constexpr uint8_t kD3NoPllDown = 0xc0;

// How long the link stays down before the chip is put to sleep: Linux's rtl8169_runtime_idle.
constexpr auto kSleepAfter = std::chrono::seconds(10);
constexpr uint8_t kNowIsOob = 0x80;
constexpr uint8_t kFifosEmpty = 0x30;
constexpr uint8_t kLinkListReady = 0x02;
constexpr uint32_t kReceiveGate = 1u << 19;

// The MAC's view of the PHY.
constexpr uint8_t kPhyLink = 0x02;
constexpr uint8_t kPhy10 = 0x04;
constexpr uint8_t kPhy100 = 0x08;
constexpr uint8_t kPhy1000 = 0x10;

// The C+ command bits the driver keeps from what firmware left. VLAN tag stripping and receive
// checksum reporting are cleared, since no offloads are offered.
constexpr uint16_t kCPlusKept = (1u << 13) | 0x3;

// Descriptor bits, in the first doubleword.
constexpr uint32_t kOwn = 1u << 31;
constexpr uint32_t kRingEnd = 1u << 30;
constexpr uint32_t kFirst = 1u << 29;
constexpr uint32_t kLast = 1u << 28;
constexpr uint32_t kReceiveSummaryError = 1u << 21;
constexpr uint32_t kLengthMask = 0x3fff;

// Received lengths include the frame check sequence.
constexpr uint32_t kCheckSequence = 4;

// The extended register spaces and the access registers that reach them.
constexpr uint32_t kAccessFlag = 0x80000000;
constexpr uint32_t kEriExgmac = 0;
constexpr uint32_t kEriOob = 2u << 16;
constexpr uint32_t kEriAllBytes = 0xfu << 12;
constexpr uint32_t kEriLowBytes = 0x3u << 12;
constexpr uint32_t kEriFirstByte = 0x1u << 12;

// The 8168ep's out-of-band management controller, told when the driver starts and stops.
constexpr uint16_t kOobCommand = 0x180;
constexpr uint16_t kOobNotify = 0x30;
constexpr uint16_t kOobDashEnabled = 0x128;
constexpr uint16_t kOobDriverReady = 0x124;
constexpr uint32_t kOobDriverStart = 0x05;
constexpr uint32_t kOobDriverStop = 0x06;

// PHY registers: the standard ones are at 0xa400 in the PHY's OCP space, and register r >= 16 of
// page p at (p << 4) + (r - 16) * 2.
constexpr uint16_t kPhyStandard = 0xa400;
constexpr unsigned kBmcr = 0;
constexpr unsigned kAdvertise = 4;
constexpr unsigned kControl1000 = 9;
constexpr uint16_t kBmcrReset = 0x8000;
constexpr uint16_t kBmcrAutonegotiate = 0x1000;
constexpr uint16_t kBmcrPowerDown = 0x0800;
constexpr uint16_t kBmcrIsolate = 0x0400;
constexpr uint16_t kBmcrRestart = 0x0200;
// 10 and 100 Mb/s in both duplexes, symmetric and asymmetric pause.
constexpr uint16_t kAdvertiseAll = 0x0de0;
constexpr uint16_t kAdvertise1000Full = 0x0200;
constexpr uint16_t kAdvertise1000Mask = 0x0300;

// Energy-efficient Ethernet abilities, ours and the link partner's: bit 1 is 100 Mb/s, bit 2 1
// Gb/s.
constexpr uint16_t kEeeAdvertised = 0xa5d0;
constexpr uint16_t kEeePartner = 0xa5d2;

// The one chip this driver knows: the RTL8168ep/8111ep, Linux's RTL_GIGA_MAC_VER_51.
constexpr uint32_t kXidMask = 0x7cf;
constexpr uint32_t kXid8168ep = 0x502;

// Resets a transmit stall gets before the driver leaves the chip as it is.
constexpr uint32_t kStallResets = 3;

void pause(std::chrono::microseconds duration) {
  usleep(static_cast<useconds_t>(duration.count()));
}

std::chrono::steady_clock::time_point now() { return std::chrono::steady_clock::now(); }

// The monotonic clock in microseconds, which InterruptRef::acknowledge stamps arrivals with.
uint64_t microseconds() {
  timespec time{};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return uint64_t(time.tv_sec) * 1'000'000 + uint64_t(time.tv_nsec) / 1000;
}

class Controller : public ethernet::Device {
public:
  Controller(base::Executor &executor, std::string name)
      : Device(executor, std::move(name),
               {.receiveBuffers = kReceiveRingSize,
                .transmitBuffers = kTransmitRingSize,
                .bufferSize = kBufferSize,
                .receiveOffset = 0,
                .headroom = 0}),
        idleTimer(base::Timer::create()), linkMoved(executor), awoke(executor) {}

  base::Pageset configurationPages;
  base::Vmar configurationMapping;
  volatile uint8_t *configuration = nullptr;
  size_t configurationSize = 0;
  pci::Function pci;

  std::vector<base::Pageset> regions;
  std::vector<base::Vmar> regionMappings;
  volatile uint8_t *bars[6] = {};
  volatile uint8_t *registers = nullptr;

  base::Interrupt interrupt;
  uint64_t messageAddress = 0;
  uint32_t messageData = 0;

  // Interrupts the pump has serviced, and when the last of them arrived, for a stall's report.
  uint64_t interrupts = 0;
  uint64_t lastInterrupt = 0;

  base::Pageset dma;
  base::Vmar dmaMapping;
  uint8_t *rings = nullptr;
  uint64_t ringsAddress = 0;

  uint32_t xid = 0;
  bool dash = false;
  uint16_t cPlus = 0;

  // PciBus's channel for the function, through which it sleeps in D3hot while its link is down,
  // until the link comes up. `sleepable` is cleared by DASH, and by PciBus refusing.
  std::unique_ptr<base::rpc::Client> busTransport;
  std::unique_ptr<rpc::PciFunction::Client> bus;
  bool sleepable = false;
  bool sleeping = false;
  bool systemSuspended = false;
  std::chrono::steady_clock::time_point linkDownSince = now();
  base::Timer idleTimer;
  // Told when the link changes, the machine suspends or resumes, and the device wakes; `awoke`
  // when a sleep has ended and the device runs again.
  base::Waiters linkMoved;
  base::Waiters awoke;
  uint8_t wakeSaved[3] = {};

  // Ring positions, counted rather than wrapped. Posted receive descriptors are
  // [receiveTaken, receivePosted); queued transmit descriptors [transmitTaken, transmitQueued).
  uint32_t receivePosted = 0;
  uint32_t receiveTaken = 0;
  uint32_t transmitQueued = 0;
  uint32_t transmitTaken = 0;
  std::array<uint32_t, kReceiveRingSize> receiveSlots{};
  std::array<uint32_t, kTransmitRingSize> transmitSlots{};

  bool initialize();
  bool collect();
  void readLink();
  base::Async<bool> sleepUntilLink();

  // The pump's halves: takeEvents masks the chip's interrupts and reads and clears what it raised,
  // and handleEvents handles that and unmasks. Each returns false once it has shut the device down.
  bool takeEvents(uint16_t &raised);
  bool handleEvents(uint16_t raised);

  template <typename T> T read(size_t offset) const {
    return *reinterpret_cast<volatile T *>(registers + offset);
  }

  template <typename T> void write(size_t offset, T value) {
    *reinterpret_cast<volatile T *>(registers + offset) = value;
  }

  template <typename T> void modify(size_t offset, T clear, T set) {
    write<T>(offset, static_cast<T>((read<T>(offset) & ~clear) | set));
  }

  void enableInterrupts() { write<uint16_t>(kInterruptMask, interruptMask()); }
  void disableInterrupts() { write<uint16_t>(kInterruptMask, 0); }
  uint16_t interruptMask() const { return framePathOpen() ? kFramesInterrupts : kLinkChange; }

protected:
  void post(uint32_t index, uint64_t physical) override {
    auto slot = receivePosted++ % kReceiveRingSize;
    receiveSlots[slot] = index;
    auto descriptor = this->descriptor(kReceiveRing, slot);
    descriptor[1] = 0;
    *reinterpret_cast<volatile uint64_t *>(descriptor + 2) = physical;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    descriptor[0] = kOwn | (slot == kReceiveRingSize - 1 ? kRingEnd : 0) | kBufferSize;
  }

  bool opened() override;

  // One descriptor per frame. Frames shorter than the minimum are padded by the chip.
  void send(uint32_t index, uint64_t physical, uint32_t offset, uint32_t length) override {
    auto slot = transmitQueued++ % kTransmitRingSize;
    transmitSlots[slot] = index;
    auto descriptor = this->descriptor(kTransmitRing, slot);
    descriptor[1] = 0;
    *reinterpret_cast<volatile uint64_t *>(descriptor + 2) = physical + offset;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    descriptor[0] = kOwn | kFirst | kLast | (slot == kTransmitRingSize - 1 ? kRingEnd : 0) |
                    (length & kLengthMask);
  }

  void sent() override {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    write<uint8_t>(kTransmitPoll, kPollNormal);
  }

  bool reclaim() override;
  void halt() override;
  base::Async<bool> suspendDevice() override;
  base::Async<bool> resumeDevice() override;
  void transmitStalled(uint32_t checks) override;

private:
  void reportStall();

  // The rings empty and their positions back at the start, for a chip that was reset.
  void clearRings() {
    memset(rings, 0, kDmaSize);
    receivePosted = receiveTaken = transmitQueued = transmitTaken = 0;
  }

  volatile uint32_t *descriptor(size_t ring, uint32_t slot) {
    return reinterpret_cast<volatile uint32_t *>(rings + ring + slot * kDescriptorSize);
  }

  // Polls until (register & mask) == expected, every `interval`, at most `tries` times.
  template <typename T>
  bool waitFor(size_t offset, T mask, T expected, std::chrono::microseconds interval,
               unsigned tries) {
    for (unsigned attempt = 0; attempt < tries; ++attempt) {
      if ((read<T>(offset) & mask) == expected) {
        return true;
      }
      pause(interval);
    }
    return (read<T>(offset) & mask) == expected;
  }

  uint32_t eriRead(uint32_t address, uint32_t type = kEriExgmac);
  void eriWrite(uint32_t address, uint32_t bytes, uint32_t value, uint32_t type = kEriExgmac);
  void eriModify(uint32_t address, uint32_t clear, uint32_t set) {
    eriWrite(address, kEriAllBytes, (eriRead(address) & ~clear) | set);
  }

  uint16_t macOcpRead(uint32_t address);
  void macOcpWrite(uint32_t address, uint16_t value);
  void macOcpModify(uint32_t address, uint16_t clear, uint16_t set) {
    macOcpWrite(address, static_cast<uint16_t>((macOcpRead(address) & ~clear) | set));
  }

  uint16_t phyOcpRead(uint32_t address);
  void phyOcpWrite(uint32_t address, uint16_t value);
  static uint32_t phyAddress(uint16_t page, unsigned reg) {
    return page ? (uint32_t{page} << 4) + (reg - 16) * 2 : kPhyStandard + reg * 2;
  }
  uint16_t phyRead(uint16_t page, unsigned reg) { return phyOcpRead(phyAddress(page, reg)); }
  void phyWrite(uint16_t page, unsigned reg, uint16_t value) {
    phyOcpWrite(phyAddress(page, reg), value);
  }
  void phyModify(uint16_t page, unsigned reg, uint16_t clear, uint16_t set) {
    phyWrite(page, reg, static_cast<uint16_t>((phyRead(page, reg) & ~clear) | set));
  }
  void phyParameter(uint16_t parameter, uint16_t clear, uint16_t set) {
    phyWrite(0x0a43, 0x13, parameter);
    phyModify(0x0a43, 0x14, clear, set);
  }

  uint16_t ephyRead(unsigned reg);
  void ephyWrite(unsigned reg, uint16_t value);

  void stopManagement();
  void notifyManagement(uint32_t command);
  bool waitFifosEmpty();
  void gateReceive();
  bool reset();
  void readAddress();
  void disableAspm();
  void configurePhy();
  void start();
  void setTransmitLowPower(uint8_t phyStatus);
  void armLinkWake(bool armed);
};

uint32_t Controller::eriRead(uint32_t address, uint32_t type) {
  write<uint32_t>(kEriAccess, type | kEriAllBytes | address);
  if (!waitFor<uint32_t>(kEriAccess, kAccessFlag, kAccessFlag, std::chrono::microseconds(100),
                         100)) {
    base::logWarning("%s: extended register %#x did not read.", name().c_str(), address);
    return ~0u;
  }
  return read<uint32_t>(kEriData);
}

void Controller::eriWrite(uint32_t address, uint32_t bytes, uint32_t value, uint32_t type) {
  write<uint32_t>(kEriData, value);
  write<uint32_t>(kEriAccess, kAccessFlag | type | bytes | address);
  if (!waitFor<uint32_t>(kEriAccess, kAccessFlag, 0, std::chrono::microseconds(100), 100)) {
    base::logWarning("%s: extended register %#x did not write.", name().c_str(), address);
  }
}

uint16_t Controller::macOcpRead(uint32_t address) {
  write<uint32_t>(kMacOcp, address << 15);
  return static_cast<uint16_t>(read<uint32_t>(kMacOcp));
}

void Controller::macOcpWrite(uint32_t address, uint16_t value) {
  write<uint32_t>(kMacOcp, kAccessFlag | (address << 15) | value);
}

uint16_t Controller::phyOcpRead(uint32_t address) {
  write<uint32_t>(kPhyOcp, address << 15);
  if (!waitFor<uint32_t>(kPhyOcp, kAccessFlag, kAccessFlag, std::chrono::microseconds(25), 10)) {
    base::logWarning("%s: PHY register %#x did not read.", name().c_str(), address);
    return 0xffff;
  }
  return static_cast<uint16_t>(read<uint32_t>(kPhyOcp));
}

void Controller::phyOcpWrite(uint32_t address, uint16_t value) {
  write<uint32_t>(kPhyOcp, kAccessFlag | (address << 15) | value);
  if (!waitFor<uint32_t>(kPhyOcp, kAccessFlag, 0, std::chrono::microseconds(25), 10)) {
    base::logWarning("%s: PHY register %#x did not write.", name().c_str(), address);
  }
}

uint16_t Controller::ephyRead(unsigned reg) {
  write<uint32_t>(kEphyAccess, (reg & 0x1f) << 16);
  if (!waitFor<uint32_t>(kEphyAccess, kAccessFlag, kAccessFlag, std::chrono::microseconds(10),
                         100)) {
    base::logWarning("%s: PCIe PHY register %#x did not read.", name().c_str(), reg);
    return 0xffff;
  }
  return static_cast<uint16_t>(read<uint32_t>(kEphyAccess));
}

void Controller::ephyWrite(unsigned reg, uint16_t value) {
  write<uint32_t>(kEphyAccess, kAccessFlag | ((reg & 0x1f) << 16) | value);
  if (!waitFor<uint32_t>(kEphyAccess, kAccessFlag, 0, std::chrono::microseconds(10), 100)) {
    base::logWarning("%s: PCIe PHY register %#x did not write.", name().c_str(), reg);
  }
  pause(std::chrono::microseconds(10));
}

// Asks the management controller to stop using the MAC. Linux waits up to 100 s for the
// acknowledgement; a controller that has not answered in a second is not going to.
void Controller::stopManagement() {
  modify<uint8_t>(kOobControl2, 0x01, 0);
  if (!waitFor<uint8_t>(kOobStatus, 0x20, 0x20, std::chrono::milliseconds(1), 1000)) {
    base::logWarning("%s: the management controller did not release the MAC.", name().c_str());
  }
  modify<uint8_t>(kOobStatus, 0, 0x20);
  modify<uint8_t>(kOobControl0, 0x01, 0);
}

void Controller::notifyManagement(uint32_t command) {
  eriWrite(kOobCommand, kEriFirstByte, command, kEriOob);
  eriWrite(kOobNotify, kEriFirstByte, eriRead(kOobNotify, kEriOob) | 0x01, kEriOob);
  // With DASH enabled the controller acknowledges through the out-of-band space.
  if (dash) {
    auto wanted = command == kOobDriverStart;
    for (unsigned attempt = 0; attempt < 30; ++attempt) {
      if (((eriRead(kOobDriverReady, kEriOob) & 1) != 0) == wanted) {
        return;
      }
      pause(std::chrono::milliseconds(10));
    }
    base::logWarning("%s: the management controller did not acknowledge command %u.",
                     name().c_str(), command);
  }
}

bool Controller::waitFifosEmpty() {
  return waitFor<uint32_t>(kTransmitConfiguration, kTransmitEmpty, kTransmitEmpty,
                           std::chrono::microseconds(100), 42) &&
         waitFor<uint8_t>(kMcu, kFifosEmpty, kFifosEmpty, std::chrono::microseconds(100), 42);
}

// Stops frames reaching the receive FIFO and waits for both FIFOs to drain.
void Controller::gateReceive() {
  modify<uint32_t>(kMisc, 0, kReceiveGate);
  pause(std::chrono::milliseconds(2));
  if (!waitFifosEmpty()) {
    base::logWarning("%s: the FIFOs did not drain.", name().c_str());
  }
}

bool Controller::reset() {
  write<uint8_t>(kChipCommand, kCommandReset);
  if (!waitFor<uint8_t>(kChipCommand, kCommandReset, 0, std::chrono::microseconds(100), 100)) {
    base::logError("%s did not finish resetting.", name().c_str());
    return false;
  }
  return true;
}

// The address firmware programmed, from the extended registers and then the MAC registers, written
// back to the receive filter.
void Controller::readAddress() {
  auto low = eriRead(0xe0);
  auto high = eriRead(0xe4);
  uint8_t found[6] = {static_cast<uint8_t>(low),       static_cast<uint8_t>(low >> 8),
                      static_cast<uint8_t>(low >> 16), static_cast<uint8_t>(low >> 24),
                      static_cast<uint8_t>(high),      static_cast<uint8_t>(high >> 8)};

  auto valid = [](const uint8_t *candidate) {
    auto any = false;
    auto all = true;
    for (int index = 0; index < 6; ++index) {
      any |= candidate[index] != 0;
      all &= candidate[index] == 0xff;
    }
    return any && !all && !(candidate[0] & 1);
  };

  if (!valid(found)) {
    for (int index = 0; index < 6; ++index) {
      found[index] = read<uint8_t>(kMac0 + index);
    }
  }

  if (!valid(found)) {
    // A random one, marked locally administered and unicast.
    if (getentropy(found, sizeof(found))) {
      memset(found, 0, sizeof(found));
    }
    found[0] = static_cast<uint8_t>((found[0] & ~1u) | 2u);
    base::logWarning("%s has no address; using a random one.", name().c_str());
  }

  memcpy(address, found, sizeof(address));

  write<uint8_t>(kConfigurationLock, kUnlock);
  write<uint32_t>(kMac4, uint32_t{address[4]} | (uint32_t{address[5]} << 8));
  read<uint8_t>(kChipCommand);
  write<uint32_t>(kMac0, uint32_t{address[0]} | (uint32_t{address[1]} << 8) |
                             (uint32_t{address[2]} << 16) | (uint32_t{address[3]} << 24));
  read<uint8_t>(kChipCommand);
  write<uint8_t>(kConfigurationLock, kLock);
}

// Link power management stays off in the chip, as Linux leaves it when firmware has not given the
// operating system control of ASPM, which this laptop's has not.
void Controller::disableAspm() {
  modify<uint8_t>(kConfig2, kClockRequestEnable, 0);
  modify<uint8_t>(kConfig5, kAspmEnable, 0);
}

// Linux's rtl8168ep_2_hw_phy_config, then a reset and autonegotiation advertising every mode.
void Controller::configurePhy() {
  // Out of power down, which is where firmware may have left it.
  phyModify(0, kBmcr, kBmcrPowerDown, 0);
  pause(std::chrono::milliseconds(20));

  // 10 Mb/s and ALDPS adjustments.
  phyModify(0x0bcc, 0x14, 1u << 8, 0);
  phyModify(0x0a44, 0x11, 0, (1u << 7) | (1u << 6));
  phyParameter(0x8084, 0x6000, 0);
  phyModify(0x0a43, 0x10, 0, 0x1003);

  // UC LPF tune, and rg_sel_sdm_rate.
  phyParameter(0x8012, 0, 0x8000);
  phyModify(0x0c42, 0x11, 1u << 13, 1u << 14);

  // Channel estimation.
  static constexpr std::pair<uint16_t, uint16_t> kChannel[] = {
      {0x80f3, 0x8b00}, {0x80f0, 0x3a00}, {0x80ef, 0x0500}, {0x80f6, 0x6e00}, {0x80ec, 0x6800},
      {0x80ed, 0x7c00}, {0x80f2, 0xf400}, {0x80f4, 0x8500}, {0x8110, 0xa800}, {0x810f, 0x1d00},
      {0x8111, 0xf500}, {0x8113, 0x6100}, {0x8115, 0x9200}, {0x810e, 0x0400}, {0x810c, 0x7c00},
      {0x810b, 0x5a00}, {0x80d1, 0xff00}, {0x80cd, 0x9e00}, {0x80d3, 0x0e00}, {0x80d5, 0xca00},
      {0x80d7, 0x8400},
  };
  for (auto [parameter, value] : kChannel) {
    phyParameter(parameter, 0xff00, value);
  }

  // PWM mode.
  phyWrite(0x0bcd, 0x14, 0x5065);
  phyWrite(0x0bcd, 0x14, 0xd065);
  phyWrite(0x0bc8, 0x12, 0x00ed);
  phyWrite(0x0bcd, 0x14, 0x1065);
  phyWrite(0x0bcd, 0x14, 0x9065);
  phyWrite(0x0bcd, 0x14, 0x1065);

  // ALDPS off; energy-efficient Ethernet on.
  phyModify(0x0a43, 0x10, 1u << 2, 0);
  phyModify(0x0a43, 0x11, 0, 1u << 4);

  auto control = phyRead(0, kBmcr);
  phyWrite(0, kBmcr,
           static_cast<uint16_t>(control | kBmcrReset |
                                 ((control & kBmcrAutonegotiate) ? kBmcrRestart : 0)));
  for (unsigned attempt = 0; attempt < 60 && (phyRead(0, kBmcr) & kBmcrReset); ++attempt) {
    pause(std::chrono::milliseconds(10));
  }

  phyModify(0, kAdvertise, kAdvertiseAll, kAdvertiseAll);
  phyModify(0, kControl1000, kAdvertise1000Mask, kAdvertise1000Full);
  phyModify(0, kBmcr, kBmcrIsolate | kBmcrPowerDown, kBmcrAutonegotiate | kBmcrRestart);
}

// What Linux's probe does before the interface is opened: take the MAC from the management
// controller, reset it, and set the address; then bring up the PHY, which Linux does at open.
bool Controller::initialize() {
  dash = eriRead(kOobDashEnabled, kEriOob) & 1;
  cPlus = read<uint16_t>(kCPlusCommand) & kCPlusKept;

  write<uint32_t>(kReceiveConfiguration, kReceiveSettings);
  disableInterrupts();
  write<uint16_t>(kInterruptStatus, 0xffff);
  read<uint8_t>(kChipCommand);

  stopManagement();
  gateReceive();
  modify<uint8_t>(kChipCommand, kCommandTransmit | kCommandReceive, 0);
  pause(std::chrono::milliseconds(1));
  modify<uint8_t>(kMcu, kNowIsOob, 0);
  macOcpModify(0xe8de, 1u << 14, 0);
  if (!waitFor<uint8_t>(kMcu, kLinkListReady, kLinkListReady, std::chrono::microseconds(100), 42)) {
    base::logWarning("%s: the shared FIFO did not become ready.", name().c_str());
  }
  macOcpModify(0xe8de, 0, 1u << 15);
  if (!waitFor<uint8_t>(kMcu, kLinkListReady, kLinkListReady, std::chrono::microseconds(100), 42)) {
    base::logWarning("%s: the shared FIFO did not become ready.", name().c_str());
  }

  if (!reset()) {
    return false;
  }

  readAddress();
  write<uint16_t>(kCPlusCommand, cPlus);
  notifyManagement(kOobDriverStart);

  configurePhy();

  write<uint16_t>(kInterruptStatus, 0xffff);
  enableInterrupts();
  return true;
}

// Linux's rtl_hw_start for this chip: rtl_hw_start_8168ep_3 between the common steps.
void Controller::start() {
  write<uint8_t>(kConfigurationLock, kUnlock);
  disableAspm();
  write<uint16_t>(kCPlusCommand, cPlus);
  write<uint8_t>(kMaximumTransmit, 0x27);

  // The PCIe PHY changes are Linux's for this revision. Realtek's driver writes a longer list
  // (its MACFG_67 case in re_hw_ephy_config); these were what the laptop was brought up with.
  struct EphyChange {
    unsigned reg;
    uint16_t clear;
    uint16_t set;
  };
  static constexpr EphyChange kEphy[] = {
      {0x00, 0x0000, 0x0080},
      {0x0d, 0x0100, 0x0200},
      {0x19, 0x8021, 0x0000},
      {0x1e, 0x0000, 0x2000},
  };
  for (auto change : kEphy) {
    ephyWrite(change.reg,
              static_cast<uint16_t>((ephyRead(change.reg) & ~change.clear) | change.set));
  }

  stopManagement();

  // FIFO sizes and pause thresholds.
  eriWrite(0xc8, kEriAllBytes, (0x08u << 16) | 0x02);
  eriWrite(0xe8, kEriAllBytes, (0x10u << 16) | 0x06);
  eriWrite(0xcc, kEriFirstByte, 0x2f);
  eriWrite(0xd0, kEriFirstByte, 0x5f);

  // ASPM entry latency: L0s 7 us, L1 16 us.
  if (configurationSize > 0x70f) {
    configuration[0x70f] = 0x27;
  }

  // Reset the packet filter.
  eriModify(0xdc, 1, 0);
  eriModify(0xdc, 0, 1);

  eriWrite(0x5f0, kEriLowBytes, 0x4f87);
  modify<uint32_t>(kMisc, kReceiveGate, 0);
  eriWrite(0xc0, kEriLowBytes, 0);
  eriWrite(0xb8, kEriLowBytes, 0);
  eriModify(0x2fc, 0x06, 0x01);
  modify<uint8_t>(kPowerFlags, kTransmit10MPowerSave, 0);
  modify<uint8_t>(kConfig3, kReadyToL23, 0);

  modify<uint8_t>(kPowerFlags, kPfmEnable, 0);
  modify<uint8_t>(kMisc1, kPfmD3ColdEnable, 0);
  macOcpModify(0xd3e2, 0x0fff, 0x0271);
  macOcpModify(0xd3e4, 0x00ff, 0x0000);
  macOcpModify(0xe860, 0x0000, 0x0080);

  write<uint16_t>(kInterruptMitigation, 0);

  // Which events end L1, though ASPM itself stays off.
  macOcpModify(0xc0ac, 0, 0x1f80);
  disableAspm();

  write<uint16_t>(kReceiveMaximum, kBufferSize);
  write<uint32_t>(kTransmitRingHigh, static_cast<uint32_t>((ringsAddress + kTransmitRing) >> 32));
  write<uint32_t>(kTransmitRingLow, static_cast<uint32_t>(ringsAddress + kTransmitRing));
  write<uint32_t>(kReceiveRingHigh, static_cast<uint32_t>((ringsAddress + kReceiveRing) >> 32));
  write<uint32_t>(kReceiveRingLow, static_cast<uint32_t>(ringsAddress + kReceiveRing));
  write<uint8_t>(kConfigurationLock, kLock);
  read<uint8_t>(kChipCommand);

  write<uint8_t>(kChipCommand, kCommandTransmit | kCommandReceive);
  write<uint32_t>(kReceiveConfiguration, kReceiveSettings);
  write<uint32_t>(kTransmitConfiguration, kTransmitSettings);

  // Every multicast group: the network service's IPv6 needs several, and the hash filter would
  // need updating as it joins them.
  write<uint32_t>(kMulticast0 + 4, 0xffffffff);
  write<uint32_t>(kMulticast0, 0xffffffff);
  modify<uint32_t>(kReceiveConfiguration, kAcceptMask,
                   kAcceptBroadcast | kAcceptMulticast | kAcceptMine);
}

// The link is read again here in case the chip did not report a change while it was stopped.
bool Controller::opened() {
  // leaveSleep opens it again once it is awake.
  if (asleep()) {
    return true;
  }

  start();
  enableInterrupts();
  readLink();
  return true;
}

// Linux's rtl8169_cleanup: stop receiving, let the FIFOs drain and reset, which takes back every
// descriptor. The PHY and the address are untouched, so link changes are still reported.
bool Controller::reclaim() {
  if (asleep()) {
    clearRings();
    return true;
  }

  disableInterrupts();
  write<uint16_t>(kInterruptStatus, 0xffff);
  read<uint8_t>(kChipCommand);
  modify<uint32_t>(kReceiveConfiguration, kAcceptMask, 0);
  gateReceive();
  pause(std::chrono::milliseconds(2));
  auto done = reset();

  clearRings();

  write<uint16_t>(kInterruptStatus, 0xffff);
  enableInterrupts();
  return done;
}

// Stopped as halt() stops it, which also tells the management firmware the driver has gone, as
// Linux does on suspending. The chip loses power and its rings with it.
base::Async<bool> Controller::suspendDevice() {
  systemSuspended = true;
  linkMoved.notify();
  if (sleeping) {
    (void)co_await bus->wakeRequest().send();
    while (sleeping && !dead()) {
      co_await awoke;
    }
  }

  halt();
  clearRings();
  co_return true;
}

// Waking reset the chip and cleared its MSI-X table, which is in a register window PciBus does not
// restore. It is brought up as bind did, and opened() starts its rings again once the class has
// posted the receive buffers.
base::Async<bool> Controller::resumeDevice() {
  const char *reason = nullptr;
  if (!pci.programOneVector(bars, messageAddress, messageData, reason)) {
    base::logError("%s: could not program its interrupt after waking: %s.", name().c_str(),
                   reason ? reason : "no message interrupt");
    co_return false;
  }

  if (!initialize()) {
    co_return false;
  }

  clearRings();
  readLink();
  systemSuspended = false;
  linkDownSince = now();
  linkMoved.notify();
  co_return true;
}

// Before the chip sleeps, waking on a link coming up is armed, with the settings it replaces kept;
// after, they are put back.
void Controller::armLinkWake(bool armed) {
  write<uint8_t>(kConfigurationLock, kUnlock);
  if (armed) {
    wakeSaved[0] = read<uint8_t>(kConfig2);
    wakeSaved[1] = read<uint8_t>(kConfig3);
    wakeSaved[2] = read<uint8_t>(kPowerManagementControl);
    modify<uint8_t>(kConfig2, 0, kPmeSignal);
    modify<uint8_t>(kConfig3, 0, kWakeOnLinkUp);
    modify<uint8_t>(kPowerManagementControl, 0, kD3NoPllDown);
  } else {
    modify<uint8_t>(kConfig2, kPmeSignal, wakeSaved[0] & kPmeSignal);
    modify<uint8_t>(kConfig3, kWakeOnLinkUp, wakeSaved[1] & kWakeOnLinkUp);
    modify<uint8_t>(kPowerManagementControl, kD3NoPllDown, wakeSaved[2] & kD3NoPllDown);
  }
  write<uint8_t>(kConfigurationLock, kLock);
}

// Linux's runtime suspend for a link that stayed down (rtl8169_runtime_suspend): the chip stopped
// as halt() stops it, which tells the management controller the driver has gone, with the events
// that end L1 cleared (rtl_disable_exit_l1), and armed to wake on a link coming up. PciBus then
// holds it in D3hot until it signals that, and it is brought up again as bind did. False if PciBus
// would not, and the chip then runs again at once.
base::Async<bool> Controller::sleepUntilLink() {
  sleeping = true;
  halt();
  macOcpModify(0xc0ac, 0x1f80, 0);
  clearRings();
  enterSleep();
  armLinkWake(true);
  base::logInfo("%s: link down for %lld s; sleeping until one comes up.", name().c_str(),
                static_cast<long long>(kSleepAfter.count()));

  auto answer = co_await bus->sleepRequest().send();
  auto slept = answer.ok();
  if (!slept) {
    base::logInfo("%s: PciBus would not let it sleep (%ld); it stays awake.", name().c_str(),
                  static_cast<long>(answer.status()));
    sleepable = false;
  }

  // Waking reset the chip and cleared its MSI-X table, as after a suspend.
  const char *reason = nullptr;
  if (!pci.programOneVector(bars, messageAddress, messageData, reason)) {
    base::logError("%s: could not program its interrupt after sleeping: %s.", name().c_str(),
                   reason ? reason : "no message interrupt");
    sleeping = false;
    awoke.notify();
    shutdown();
    co_return false;
  }
  armLinkWake(false);
  if (!initialize()) {
    sleeping = false;
    awoke.notify();
    shutdown();
    co_return false;
  }
  clearRings();
  if (slept) {
    base::logInfo("%s: awake again%s.", name().c_str(),
                  answer.results().getSignaled() ? " for a link" : "");
  }
  readLink();
  linkDownSince = now();
  sleeping = false;
  auto started = leaveSleep();
  awoke.notify();
  linkMoved.notify();
  co_return started &&slept;
}

void Controller::halt() {
  // Asleep, it holds nothing and its registers do not answer.
  if (asleep()) {
    return;
  }

  disableInterrupts();
  write<uint16_t>(kInterruptStatus, 0xffff);
  modify<uint32_t>(kReceiveConfiguration, kAcceptMask, 0);
  gateReceive();
  reset();
  stopManagement();
  notifyManagement(kOobDriverStop);
}

// Transmit low-power idle, when both ends advertise energy-efficient Ethernet at the link's speed.
void Controller::setTransmitLowPower(uint8_t phyStatus) {
  uint16_t speed = (phyStatus & kPhy1000) ? 0x4 : (phyStatus & kPhy100) ? 0x2 : 0;
  auto enable =
      (phyStatus & kPhyLink) && (phyOcpRead(kEeeAdvertised) & phyOcpRead(kEeePartner) & speed);

  modify<uint8_t>(kEeeLed, 0x07, 0);
  if (enable) {
    eriModify(0x1b0, 0, 0x0003);
  } else {
    eriModify(0x1b0, 0x0003, 0);
  }
}

void Controller::readLink() {
  auto status = read<uint8_t>(kPhyStatus);
  auto up = (status & kPhyLink) != 0;
  uint64_t bitsPerSecond = !up                   ? 0
                           : (status & kPhy1000) ? 1000000000
                           : (status & kPhy100)  ? 100000000
                           : (status & kPhy10)   ? 10000000
                                                 : 0;

  auto state = up ? ::Ethernet::Link::UP : ::Ethernet::Link::DOWN;
  if (state == link() && bitsPerSecond == this->bitsPerSecond()) {
    return;
  }

  setTransmitLowPower(status);
  if (up) {
    base::logInfo("%s: link up at %llu Mb/s.", name().c_str(),
                  static_cast<unsigned long long>(bitsPerSecond / 1000000));
  } else {
    base::logInfo("%s: link down.", name().c_str());
    linkDownSince = now();
  }

  setLink(state, bitsPerSecond);
  linkMoved.notify();
}

// Reports what the chip has finished with. A received frame with an error, split across
// descriptors (longer than a buffer) or too short to hold a header is dropped by posting its
// buffer again.
bool Controller::collect() {
  while (receiveTaken != receivePosted) {
    auto slot = receiveTaken % kReceiveRingSize;
    auto descriptor = this->descriptor(kReceiveRing, slot);
    uint32_t status = descriptor[0];
    if (status & kOwn) {
      break;
    }

    std::atomic_thread_fence(std::memory_order_seq_cst);
    ++receiveTaken;

    auto index = receiveSlots[slot];
    auto length = status & kLengthMask;
    if ((status & kReceiveSummaryError) || (status & (kFirst | kLast)) != (kFirst | kLast) ||
        length < ethernet::kHeaderSize + kCheckSequence) {
      if (!repost(index)) {
        return false;
      }
      continue;
    }

    if (!completeReceive(index, length - kCheckSequence)) {
      return false;
    }
  }

  auto sentAny = false;
  while (transmitTaken != transmitQueued) {
    auto slot = transmitTaken % kTransmitRingSize;
    uint32_t status = descriptor(kTransmitRing, slot)[0];
    if (status & kOwn) {
      break;
    }

    ++transmitTaken;
    sentAny = true;
    if (!completeTransmit(transmitSlots[slot])) {
      return false;
    }
  }

  // The chip can miss a poll request that arrives while it is sending, so one is repeated while
  // frames remain queued.
  if (sentAny && transmitTaken != transmitQueued) {
    sent();
  }

  return true;
}

bool Controller::takeEvents(uint16_t &raised) {
  disableInterrupts();
  raised = read<uint16_t>(kInterruptStatus);
  if (raised == 0xffff) {
    base::logError("%s stopped responding.", name().c_str());
    shutdown();
    return false;
  }

  write<uint16_t>(kInterruptStatus, raised);
  if (raised & (kReceiveUnavailable | kReceiveOverflow)) {
    overran(1);
  }
  return true;
}

bool Controller::handleEvents(uint16_t raised) {
  if (raised & kLinkChange) {
    readLink();
  }

  if (framePathOpen() && !collect()) {
    base::logError("%s completed a buffer it was not given.", name().c_str());
    shutdown();
    return false;
  }

  enableInterrupts();
  return true;
}

// What the chip and its function show when frames stop being sent, which tells a chip that stopped
// from an interrupt that never arrived: the chip's status, mask and command, its transmitter's
// poll and oldest queued descriptor, the receive ring; the interrupts serviced, and whether the
// kernel holds one not yet taken; and whether the function still has its memory access and
// vector as programmed.
void Controller::reportStall() {
  auto oldest = descriptor(kTransmitRing, transmitTaken % kTransmitRingSize)[0];
  auto next = descriptor(kReceiveRing, receiveTaken % kReceiveRingSize)[0];
  base::logWarning("%s: status %04x, mask %04x, command %02x, poll %02x, transmit configuration "
                   "%08x, receive configuration %08x, PHY %02x; %u frame(s) queued, the oldest "
                   "descriptor %08x; %u receive buffer(s) posted, the next descriptor %08x.",
                   name().c_str(), read<uint16_t>(kInterruptStatus), read<uint16_t>(kInterruptMask),
                   read<uint8_t>(kChipCommand), read<uint8_t>(kTransmitPoll),
                   read<uint32_t>(kTransmitConfiguration), read<uint32_t>(kReceiveConfiguration),
                   read<uint8_t>(kPhyStatus), transmitQueued - transmitTaken, oldest,
                   receivePosted - receiveTaken, next);

  uint32_t signals = 0;
  auto held = base::objectSignals(interrupt.handle(), &signals) == SystemCallError::kSuccess &&
              (signals & kSignalReady);
  auto ago = lastInterrupt ? static_cast<long long>((microseconds() - lastInterrupt) / 1000) : -1;
  auto health = pci.health(bars, {messageAddress, messageData});
  base::logWarning("%s: %llu interrupt(s) serviced, the last %lld ms ago%s; PCI command %04x, "
                   "status %04x; %s %s, vector %s and %s%s.",
                   name().c_str(), static_cast<unsigned long long>(interrupts), ago,
                   held ? ", and the kernel holds one not yet taken" : "", health.command,
                   health.status, pci.usesMsix() ? "MSI-X" : "MSI", health.enabled ? "on" : "off",
                   health.unmasked ? "unmasked" : "masked",
                   health.matches ? "as programmed" : "not as programmed",
                   health.pending ? ", a message pending" : "");
}

// Frames the chip holds without finishing, while its link is up. The first check reports what it
// shows, programs its interrupt again if the function lost it, handles the events it raised as if
// the interrupt had come, and polls the transmitter again in case it missed a poll. Later checks
// reset the chip, as Linux's rtl8169_tx_timeout does, kStallResets times at most.
void Controller::transmitStalled(uint32_t checks) {
  if (checks > kStallResets + 1) {
    return;
  }

  reportStall();
  if (checks > 1) {
    base::logWarning("%s: resetting the chip, which still holds its frames (reset %u of %u).",
                     name().c_str(), checks - 1, kStallResets);
    if (!reclaim()) {
      shutdown();
      return;
    }
    restart();
    if (checks == kStallResets + 1) {
      base::logError("%s: the chip is left as it is if this reset does not get it sending.",
                     name().c_str());
    }
    return;
  }

  auto health = pci.health(bars, {messageAddress, messageData});
  if (!health.access || !health.enabled || !health.unmasked || !health.matches) {
    base::logWarning("%s: the function lost its memory access or its interrupt; setting them up "
                     "again.",
                     name().c_str());
    pci.probe(configuration);
    const char *reason = nullptr;
    if (!pci.programOneVector(bars, messageAddress, messageData, reason)) {
      base::logError("%s: could not program its interrupt again: %s.", name().c_str(),
                     reason ? reason : "no message interrupt");
    }
  }

  auto taken = transmitTaken;
  uint16_t raised = 0;
  if (!takeEvents(raised) || !handleEvents(raised)) {
    return;
  }

  if (transmitTaken != taken) {
    base::logWarning("%s: the chip had sent %u frame(s) without the driver hearing of it (status "
                     "%04x).",
                     name().c_str(), transmitTaken - taken, raised);
  }

  if (transmitTaken != transmitQueued) {
    base::logWarning("%s: polling its transmitter again.", name().c_str());
    sent();
  }
}

// Services the interrupt for the device's lifetime, in the order drivers/README.md gives. Masking
// the chip's interrupts first and unmasking them last means an event that arrives while this runs
// is still pending at the unmask, which sends a new message.
base::Task pump(Controller &device) {
  while (!device.dead()) {
    auto status = co_await base::Awaitable(device.executor(), device.interrupt.handle());
    if (device.dead()) {
      co_return;
    }

    if (status != SystemCallError::kSuccess) {
      base::logError("Waiting for %s's interrupt failed (%ld).", device.name().c_str(),
                     static_cast<long>(status));
      device.shutdown();
      co_return;
    }

    uint16_t raised = 0;
    if (!device.takeEvents(raised)) {
      co_return;
    }

    auto arrived = device.interrupt.acknowledge();
    ++device.interrupts;
    if (arrived) {
      device.lastInterrupt = arrived;
    }

    if (!device.handleEvents(raised)) {
      co_return;
    }
  }
}

// Puts the chip to sleep once its link has been down for kSleepAfter, while the machine is not
// suspending and DASH is off, as Linux's runtime power management does for this chip.
base::Task sleepWhileUnplugged(Controller &device) {
  while (!device.dead() && device.sleepable) {
    if (device.link() == ::Ethernet::Link::UP || device.sleeping || device.systemSuspended) {
      co_await device.linkMoved;
      continue;
    }

    auto down = now() - device.linkDownSince;
    if (down < kSleepAfter) {
      device.idleTimer.setAfter(kSleepAfter - down, std::chrono::seconds(1));
      auto status = co_await base::Awaitable(device.executor(), device.idleTimer.handle());
      if (status != SystemCallError::kSuccess) {
        co_return;
      }
      continue;
    }

    (void)co_await device.sleepUntilLink();
  }
}

class Rtl8168 : public rpc::DriverProvider::Service {
public:
  explicit Rtl8168(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel function = context.paramHandles.transport.take();
    base::Channel told = context.paramHandles.manager.take();
    base::Interrupt wired = context.paramHandles.interrupt.take();

    // Claimed first, so every exit path closes them; a decline leaves nothing behind.
    auto device = std::make_unique<Controller>(executor_, name);
    device->configurationSize = static_cast<size_t>(description.getRegisterSize());
    device->configurationPages = base::Pageset(context.paramHandles.registers.release());
    device->dma = base::Pageset(context.paramHandles.dma.release());
    device->access = context.paramHandles.access.take();

    if (!device->configurationPages.valid() || !device->dma.valid() ||
        description.getDmaSize() < kDmaSize) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    try {
      auto extent =
          static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
      auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
      device->configurationMapping = base::Vmar::reserve(kCurrentAddressSpace, rounded);
      device->configuration =
          reinterpret_cast<volatile uint8_t *>(device->configurationMapping.map(
              device->configurationPages, rounded, MemoryPermissions::kReadWrite,
              MemoryCache::kStrongUncacheable, 0, device->configurationMapping.start())) +
          description.getRegisterOffset();
      device->pci.probe(device->configuration);

      device->dmaMapping = base::Vmar::reserve(kCurrentAddressSpace, kDmaSize);
      device->rings = reinterpret_cast<uint8_t *>(
          device->dmaMapping.map(device->dma, kDmaSize, MemoryPermissions::kReadWrite,
                                 MemoryCache::kWriteBack, 0, device->dmaMapping.start()));
      device->ringsAddress = description.getDmaAddress();
      memset(device->rings, 0, kDmaSize);
    } catch (const std::exception &thrown) {
      base::logError("Could not map %s: %s.", name.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    base::rpc::Client transport(executor_, std::move(told), rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(transport);
    transport.start();

    // A driver before this one may have left the function asleep.
    if (function.valid()) {
      device->busTransport = std::make_unique<base::rpc::Client>(executor_, std::move(function),
                                                                 rpc::PciFunction::kInterfaceId);
      device->bus = std::make_unique<rpc::PciFunction::Client>(*device->busTransport);
      device->busTransport->start();
      (void)co_await device->bus->wakeRequest().send();
    }

    auto needed = device->pci.neededRegisters() | (1u << kRegisterBar);
    for (unsigned bar = 0; bar < 6; ++bar) {
      if (!(needed & (1u << bar))) {
        continue;
      }

      auto request = manager.regionRequest();
      request.setIndex(1 + bar);
      auto response = co_await request.send();
      if (!response.ok() || (bar == kRegisterBar && response.results().getSize() < 0x100)) {
        base::logWarning("Declining %s: register window %u is missing.", name.c_str(), bar);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }

      try {
        auto offset = static_cast<size_t>(response.results().getOffset());
        auto extent = offset + static_cast<size_t>(response.results().getSize());
        auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
        device->regions.emplace_back(response.handles.pages.release());
        device->regionMappings.push_back(base::Vmar::reserve(kCurrentAddressSpace, rounded));
        auto mapped = device->regionMappings.back().map(
            device->regions.back(), rounded, MemoryPermissions::kReadWrite,
            MemoryCache::kStrongUncacheable, 0, device->regionMappings.back().start());
        device->bars[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
      } catch (const std::exception &thrown) {
        base::logError("Could not map %s's register window %u: %s.", name.c_str(), bar,
                       thrown.what());
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    }
    device->registers = device->bars[kRegisterBar];

    auto configuration = device->read<uint32_t>(kTransmitConfiguration);
    device->xid = (configuration >> 20) & 0xfcf;
    if (configuration == ~0u || (device->xid & kXidMask) != kXid8168ep) {
      base::logInfo("Declining %s: chip XID %#x is not an RTL8168ep.", name.c_str(), device->xid);
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    try {
      device->interrupt = base::InterruptRef::createMessage(device->access, device->messageAddress,
                                                            device->messageData);
    } catch (const std::exception &thrown) {
      base::logWarning("Declining %s: it has no message interrupt (%s).", name.c_str(),
                       thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    const char *reason = nullptr;
    if (!device->pci.programOneVector(device->bars, device->messageAddress, device->messageData,
                                      reason)) {
      base::logWarning("Declining %s: %s.", name.c_str(), reason ? reason : "no message interrupt");
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    transport.stop();

    if (!device->initialize()) {
      device->shutdown();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto status = device->read<uint8_t>(kPhyStatus);
    device->startLink((status & kPhyLink) ? ::Ethernet::Link::UP : ::Ethernet::Link::DOWN, 0);
    device->sleepable = device->bus && !device->dash;

    auto provider = device->serve();
    auto &mac = device->address;
    base::logInfo("Took %s: RTL8168ep, XID %#x, address %02x:%02x:%02x:%02x:%02x:%02x, DASH %s, "
                  "%s interrupts.",
                  name.c_str(), device->xid, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                  device->dash ? "enabled" : "disabled", device->pci.usesMsix() ? "MSI-X" : "MSI");

    executor_.spawn(pump(*device));
    executor_.spawn(sleepWhileUnplugged(*device));

    context.handles.provider = std::move(provider);
    // initialize() reset the chip before giving it anything.
    context.results().setReset(true);
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<Controller>> devices_;
};

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Rtl8168 &driver)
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
  Rtl8168 &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::rtl8168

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

  rtl8168::Rtl8168 driver(executor);
  rtl8168::ProviderImplementation answering(executor, driver);
  rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run();

  base::logError("Executor returned unexpectedly.");
  return 1;
}
