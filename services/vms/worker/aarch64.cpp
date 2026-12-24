/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Linux guest on aarch64
 *   Desktop VM Manager
 **********************************************************/
#include "fdt.h"
#include "machine.h"
#include <algorithm>
#include <base/log.h>
#include <base/system/guest.h>
#include <base/system/handle.h>
#include <base/system/random.h>
#include <base/system/vmar.h>
#include <string.h>
#include <thread>

namespace desktop::vms::worker {
namespace {

// Where the kernel's image goes, from the start of memory: a 2 MB boundary, as Linux's arm64 boot
// protocol asks.
constexpr uint64_t kKernelBase = 0x200000;

// The image's header: "ARM\x64" at 56, and the offset from the 2 MB boundary, the bytes the
// kernel uses from its start, and its flags at 8, 16 and 24. Flag 0 is a big-endian kernel.
constexpr size_t kHeaderSize = 64;
constexpr uint32_t kImageMagic = 0x644d5241;
constexpr uint64_t kBigEndian = 1;

// The shared interrupt of the first device; each next device has the next.
constexpr unsigned kFirstInterrupt = 32;

// A 16550's transmit register and line status, for Linux's messages before its console is up.
// Only on the command line, when the log takes the worker's debug messages.
constexpr uint64_t kSerialStart = 0xe0000000;
constexpr uint64_t kSerialSize = 0x1000;
constexpr uint64_t kSerialStatus = 5;
constexpr uint8_t kSerialReady = 0x60;

// PSCI's functions, as the SMC Calling Convention numbers them: those with bit 30 take 64-bit
// arguments.
constexpr uint32_t kPsciVersion = 0x84000000;
constexpr uint32_t kCpuOff = 0x84000002;
constexpr uint32_t kCpuOn = 0x84000003;
constexpr uint32_t kAffinityInfo = 0x84000004;
constexpr uint32_t kMigrateInfoType = 0x84000006;
constexpr uint32_t kSystemOff = 0x84000008;
constexpr uint32_t kSystemReset = 0x84000009;
constexpr uint32_t kPsciFeatures = 0x8400000a;

// The SMC Calling Convention's own calls, and Arm's paravirtualized time (DEN0057A), through which
// Linux finds each processor's stolen time record. Those are 64-bit calls, which call() takes
// without their kWide.
constexpr uint32_t kSmcccVersion = 0x80000000;
constexpr uint32_t kSmcccFeatures = 0x80000001;
constexpr uint32_t kTimeFeatures = 0xc5000020;
constexpr uint32_t kStolenTime = 0xc5000021;
constexpr uint64_t kSmccc11 = 0x10001;

// The stolen time records, 64 bytes for each processor, in a page of memory the devicetree keeps
// from Linux, below its kernel.
constexpr uint64_t kStolenTimeStart = 0x100000;
constexpr uint64_t kStolenTimeSize = 0x1000;
static_assert(kGuestMostVcpus * 64 <= kStolenTimeSize);
constexpr uint32_t kWide = 1u << 30;

// PSCI 1.0, and its answers.
constexpr uint64_t kPsci10 = 0x10000;
constexpr int64_t kSuccess = 0;
constexpr int64_t kNotSupported = -1;
constexpr int64_t kInvalidParameters = -2;
constexpr int64_t kAlreadyOn = -4;
constexpr int64_t kOn = 0;
constexpr int64_t kOff = 1;
// No trusted operating system that would need moving.
constexpr int64_t kNoMigration = 2;

// The phandle of the interrupt controller in the devicetree.
constexpr uint32_t kInterruptController = 1;

// A devicetree interrupt: shared or private, its number within those, and edge or level.
constexpr uint32_t kShared = 0;
constexpr uint32_t kPrivate = 1;
constexpr uint32_t kRisingEdge = 1;
constexpr uint32_t kLevelHigh = 4;

// The fields of a system register's encoding (VcpuExitReason::kReadRegister).
unsigned op0(uint64_t encoding) { return (encoding >> 14) & 3; }
unsigned op1(uint64_t encoding) { return (encoding >> 11) & 7; }
unsigned crn(uint64_t encoding) { return (encoding >> 7) & 15; }

uint64_t mask(unsigned size) {
  return (size >= 8) ? ~uint64_t{0} : (uint64_t{1} << (size * 8)) - 1;
}

// The affinity a processor's number gives it: see vcpuCreate.
uint64_t affinity(uint32_t number) { return ((number / 16) << 8) | (number % 16); }

// What CNTVCT_EL0 reads here, which the kernel lets programs read.
uint64_t count() {
  uint64_t value;
  asm volatile("isb; mrs %0, cntvct_el0" : "=r"(value));
  return value;
}

template <typename T> T get(const uint8_t *at) {
  T value;
  memcpy(&value, at, sizeof(value));
  return value;
}
} // namespace

struct Machine::Processor {
  uint32_t number = 0;
  VcpuHandle vcpu;
  VcpuExit exit = {};

  uint64_t value(unsigned target) const { return (target < 31) ? exit.registers.x[target] : 0; }
  void set(unsigned target, uint64_t value) {
    if (target < 31) {
      exit.registers.x[target] = value;
    }
  }

  // Goes on at `next`, with the registers as the worker left them.
  void finish(uint64_t next) {
    exit.registers.pc = next;
    exit.changes = kVcpuRegisters;
  }

  // As a processor without the instruction or the register would.
  void undefined() {
    exit.exception = 0;
    exit.exceptionCode = 0;
    exit.changes = kVcpuException | kVcpuExceptionCode;
  }
};

Machine::Machine(const Configuration &configuration) : configuration_(configuration) {}

void Machine::makeInterruptController() {
  distributor_ =
      std::make_unique<Distributor>([this](uint32_t processor, uint32_t id, uint8_t priority) {
        deliver(processor, id, priority);
      });
}

std::function<void()> Machine::line(unsigned index) {
  return [this, id = kFirstInterrupt + index] { distributor_->raise(id); };
}

void Machine::startFirst() {
  started_[0] = true;
  std::thread([this] { run(0, entry_, deviceTree_); }).detach();
}

bool Machine::load() {
  auto size = configuration_.kernelSize;
  uintptr_t start = 0;
  VmarHandle window;
  auto pages = (size + 4095) & ~uint64_t{4095};
  if ((size < kHeaderSize) || (base::vmarReserve(kCurrentAddressSpace, pages, 0, &start, &window) !=
                               SystemCallError::kSuccess)) {
    base::logError("Linux's kernel could not be read.");
    return false;
  }
  VmarMapRequest request = {};
  request.vmar = window;
  request.requestedStart = start;
  request.size = pages;
  request.protection = request.maximumProtection = MemoryPermissions::kRead;
  request.cache = MemoryCache::kWriteBack;
  request.pageset = configuration_.kernel;
  if (base::vmarMap(&request, &start) != SystemCallError::kSuccess) {
    (void)base::handleClose(window);
    base::logError("Linux's kernel could not be read.");
    return false;
  }

  auto *file = reinterpret_cast<const uint8_t *>(start);
  auto offset = get<uint64_t>(file + 8);
  auto used = std::max(get<uint64_t>(file + 16), size);
  entry_ = kKernelBase + offset;
  auto *to = ((offset < (uint64_t{1} << 21)) && (used < memory_.bytes())) ? memory_.at(entry_, used)
                                                                          : nullptr;
  bool loaded =
      to && (get<uint32_t>(file + 56) == kImageMagic) && !(get<uint64_t>(file + 24) & kBigEndian);
  if (loaded) {
    memcpy(to, file, size);
    end_ = entry_ + used;
  }
  (void)base::handleClose(window);
  if (!loaded) {
    base::logError("Linux's kernel is not one this computer can start.");
  }
  return loaded;
}

std::string Machine::commandLine() const {
  std::string line = "console=hvc0 panic=-1";
  if (early_) {
    // Linux's messages from the start, on the serial port, when the log takes the worker's debug
    // messages; otherwise only its warnings, once its console is up.
    char serial[48];
    snprintf(serial, sizeof(serial), " earlycon=uart,mmio,%#llx",
             static_cast<unsigned long long>(kSerialStart));
    line += serial;
  } else {
    line += " quiet";
  }
  line += " root=/dev/pmem0 rootfstype=erofs rootflags=dax ro rootwait";
  line += " init=/usr/lib/desktop/agent";
  // Memory plugged in goes where it can be unplugged again, as far as Linux's own needs allow. An
  // allocation larger than the memory Linux has is not refused: Linux grows as it is touched.
  line += " memory_hotplug.online_policy=auto-movable sysctl.vm.overcommit_memory=1";
  // The most memory Linux may grow to, for the agent.
  line += " desktop.memory=" + std::to_string(configuration_.most);
  return line;
}

bool Machine::build() {
  DeviceTree tree;
  tree.begin("");
  tree.strings("compatible", {"linux,dummy-virt"});
  tree.property("model", "DesktopOS Linux");
  tree.cells("#address-cells", {2});
  tree.cells("#size-cells", {2});
  tree.cells("interrupt-parent", {kInterruptController});

  // Random bytes, which seed Linux's random numbers from the start.
  uint8_t seed[64];
  if (base::randomRead(seed, sizeof(seed), kDeadlineNever) != SystemCallError::kSuccess) {
    base::logError("Could not read random bytes for Linux.");
    return false;
  }
  tree.begin("chosen");
  tree.property("bootargs", commandLine().c_str());
  tree.property("rng-seed", seed, sizeof(seed));
  tree.end();

  char name[48];
  auto low = std::min(memory_.bytes(), kLowEnd);
  tree.begin("memory@0");
  tree.property("device_type", "memory");
  if (memory_.bytes() > kLowEnd) {
    tree.pairs("reg", {0, low, kHighStart, memory_.bytes() - kLowEnd});
  } else {
    tree.pairs("reg", {0, low});
  }
  tree.end();

  tree.begin("reserved-memory");
  tree.cells("#address-cells", {2});
  tree.cells("#size-cells", {2});
  tree.empty("ranges");
  snprintf(name, sizeof(name), "stolen-time@%llx",
           static_cast<unsigned long long>(kStolenTimeStart));
  tree.begin(name);
  tree.pairs("reg", {kStolenTimeStart, kStolenTimeSize});
  tree.empty("no-map");
  tree.end();
  tree.end();

  tree.begin("cpus");
  tree.cells("#address-cells", {1});
  tree.cells("#size-cells", {0});
  for (uint32_t i = 0; i < configuration_.processors; ++i) {
    auto id = static_cast<uint32_t>(affinity(i));
    snprintf(name, sizeof(name), "cpu@%x", id);
    tree.begin(name);
    tree.property("device_type", "cpu");
    tree.strings("compatible", {"arm,armv8"});
    tree.cells("reg", {id});
    tree.property("enable-method", "psci");
    tree.end();
  }
  tree.end();

  tree.begin("psci");
  tree.strings("compatible", {"arm,psci-1.0", "arm,psci-0.2"});
  tree.property("method", "hvc");
  tree.end();

  snprintf(name, sizeof(name), "interrupt-controller@%llx",
           static_cast<unsigned long long>(kDistributorStart));
  tree.begin(name);
  tree.strings("compatible", {"arm,gic-v3"});
  tree.cells("#interrupt-cells", {3});
  tree.empty("interrupt-controller");
  tree.pairs("reg", {kDistributorStart, kDistributorSize, kRedistributorsStart,
                     kRedistributorSize * configuration_.processors});
  tree.cells("#redistributor-regions", {1});
  tree.cells("phandle", {kInterruptController});
  tree.end();

  // The kernel gives a guest the virtual timer only; the others are listed as the binding asks.
  tree.begin("timer");
  tree.strings("compatible", {"arm,armv8-timer"});
  tree.cells("interrupts", {kPrivate, 13, kLevelHigh, kPrivate, 14, kLevelHigh, kPrivate, 11,
                            kLevelHigh, kPrivate, 10, kLevelHigh});
  tree.end();

  for (size_t i = 0; i < devices_.size(); ++i) {
    auto address = kDevicesStart + i * kDeviceSize;
    snprintf(name, sizeof(name), "virtio_mmio@%llx", static_cast<unsigned long long>(address));
    tree.begin(name);
    tree.strings("compatible", {"virtio,mmio"});
    tree.pairs("reg", {address, kDeviceSize});
    tree.cells("interrupts",
               {kShared, static_cast<uint32_t>(kFirstInterrupt - 32 + i), kRisingEdge});
    // The worker reads and writes the guest's memory through the cache.
    tree.empty("dma-coherent");
    tree.end();
  }
  tree.end();

  // After the kernel, where it leaves memory alone, at a page.
  auto blob = tree.finish();
  deviceTree_ = (end_ + 4095) & ~uint64_t{4095};
  auto *to = memory_.at(deviceTree_, blob.size());
  if (!to || (memory_.bytes() < 64 << 20)) {
    base::logError("Linux's devicetree does not fit.");
    return false;
  }
  memcpy(to, blob.data(), blob.size());
  return true;
}

uint64_t Machine::hostCount() { return count(); }

void Machine::setCount(Processor &processor) {
  VcpuSystemState system = {};
  auto error = base::vcpuReadState(processor.vcpu, VcpuStateKind::kSystem, &system, sizeof(system));
  if (error == SystemCallError::kSuccess) {
    system.counter = count() - zero_.load();
    error = base::vcpuWriteState(processor.vcpu, VcpuStateKind::kSystem, &system, sizeof(system));
  }
  if (error != SystemCallError::kSuccess) {
    base::logError("Could not set the count of Linux's processor %u (%d).", processor.number,
                   static_cast<int>(error));
    stop(1);
  }
}

void Machine::run(uint32_t number, uint64_t entry, uint64_t argument) {
  Processor processor;
  processor.number = number;
  // A processor's count starts at zero when it is made: the others are set to the first's.
  if (number == 0) {
    zero_ = count();
  }
  auto error = base::vcpuCreate(configuration_.guest, number, &processor.vcpu);
  if (error != SystemCallError::kSuccess) {
    base::logError("Could not make Linux's processor %u (%d).", number, static_cast<int>(error));
    stop(1);
  }

  // As Linux's boot protocol and PSCI's CPU_ON leave a processor: at EL1 with its interrupts
  // masked, its translation and caches off, and its argument in x0.
  VcpuSystemState system = {};
  VcpuGeneralState general = {};
  if (((error = base::vcpuReadState(processor.vcpu, VcpuStateKind::kSystem, &system,
                                    sizeof(system))) == SystemCallError::kSuccess) &&
      ((error = base::vcpuReadState(processor.vcpu, VcpuStateKind::kGeneral, &general,
                                    sizeof(general))) == SystemCallError::kSuccess)) {
    system.redistributors = kRedistributorsStart;
    if (number != 0) {
      system.counter = count() - zero_.load();
    }
    general.x[0] = argument;
    general.pc = entry;
    if ((error = base::vcpuWriteState(processor.vcpu, VcpuStateKind::kSystem, &system,
                                      sizeof(system))) == SystemCallError::kSuccess) {
      error =
          base::vcpuWriteState(processor.vcpu, VcpuStateKind::kGeneral, &general, sizeof(general));
    }
  }
  if (error != SystemCallError::kSuccess) {
    base::logError("Could not start Linux's processor %u (%d).", number, static_cast<int>(error));
    stop(1);
  }
  serve(processor);
}

void Machine::restart(SavedProcessor state) {
  Processor processor;
  processor.number = state.number;
  auto error = base::vcpuCreate(configuration_.guest, state.number, &processor.vcpu);
  auto write = [&](VcpuStateKind kind, const auto &value) {
    if (error == SystemCallError::kSuccess) {
      error = base::vcpuWriteState(processor.vcpu, kind, &value, sizeof(value));
    }
  };
  // The interrupt state after the general state, a write of which ends a wait.
  write(VcpuStateKind::kSystem, state.system);
  write(VcpuStateKind::kGeneral, state.general);
  write(VcpuStateKind::kVector, state.vector);
  write(VcpuStateKind::kInterrupts, state.interrupts);
  if (state.stolenTime) {
    VcpuParavirtualState shared = {.stolenTime = reinterpret_cast<uint64_t>(memory_.at(
                                       kStolenTimeStart + uint64_t{state.number} * 64, 64))};
    write(VcpuStateKind::kParavirtual, shared);
  }
  if (error != SystemCallError::kSuccess) {
    base::logError("Could not make Linux's processor %u as it was saved (%d).", state.number,
                   static_cast<int>(error));
    stop(1);
  }
  serve(processor);
}

void Machine::saveShared(uint32_t number, SavedProcessor &state) {
  VcpuParavirtualState shared = {};
  auto vcpu = VcpuHandle(processors_[number].load());
  state.stolenTime = (base::vcpuReadState(vcpu, VcpuStateKind::kParavirtual, &shared,
                                          sizeof(shared)) == SystemCallError::kSuccess) &&
                     shared.stolenTime;
}

uint64_t Machine::hostFeatures(const Configuration &) { return 0; }

void Machine::saveController(Saved &saved) { distributor_->save(saved); }

bool Machine::loadController(Loaded &loaded) { return distributor_->load(loaded); }

void Machine::serve(Processor &processor) {
  auto number = processor.number;
  processors_[number] = static_cast<uint64_t>(processor.vcpu);
  live_[number] = &processor;
  running_ += 1;

  auto &exit = processor.exit;
  for (;;) {
    if (pausing_.load()) {
      give(processor.vcpu, exit);
      park(processor);
    }
    auto error = base::vcpuRun(processor.vcpu, &exit);
    if (error != SystemCallError::kSuccess) {
      base::logError("Linux's processor %u stopped (%d).", number, static_cast<int>(error));
      stop(1);
    }
    switch (exit.reason) {
    case VcpuExitReason::kKicked:
      break;
    case VcpuExitReason::kMemoryAccess:
      device(processor);
      break;
    case VcpuExitReason::kReadRegister:
    case VcpuExitReason::kWriteRegister:
      systemRegister(processor);
      break;
    case VcpuExitReason::kHypervisorCall:
      if (!call(processor)) {
        // PSCI's CPU_OFF: this processor is off until a CPU_ON makes it again.
        live_[number] = nullptr;
        processors_[number] = 0;
        (void)base::handleClose(processor.vcpu);
        started_[number] = false;
        stopped();
        return;
      }
      break;
    case VcpuExitReason::kPortAccess:
    case VcpuExitReason::kProcessorIdentity:
    case VcpuExitReason::kHalted:
    case VcpuExitReason::kShutdown:
    case VcpuExitReason::kInterruptCommand:
    case VcpuExitReason::kInvalidState:
    case VcpuExitReason::kInterruptWindow:
      base::logError("Linux's processor %u stopped for an exit of x86_64's.", number);
      stop(1);
    }
  }
}

bool Machine::call(Processor &processor) {
  auto &r = processor.exit.registers;
  auto function = static_cast<uint32_t>(r.x[0]);
  // A 32-bit call's arguments are the low halves of its registers.
  auto argument = [&](unsigned n) { return (function & kWide) ? r.x[n] : (r.x[n] & 0xffffffff); };
  auto target = [&](uint64_t id) -> int64_t {
    for (uint32_t number = 0; number < configuration_.processors; ++number) {
      if (affinity(number) == (id & 0xff00ffffff)) {
        return number;
      }
    }
    return -1;
  };

  int64_t result = kNotSupported;
  switch (function & ~kWide) {
  case kPsciVersion:
    result = kPsci10;
    break;
  case kPsciFeatures:
    switch (static_cast<uint32_t>(r.x[1]) & ~kWide) {
    case kPsciVersion:
    case kCpuOff:
    case kCpuOn:
    case kAffinityInfo:
    case kMigrateInfoType:
    case kSystemOff:
    case kSystemReset:
    case kPsciFeatures:
    case kSmcccVersion:
      result = kSuccess;
      break;
    }
    break;
  case kSmcccVersion:
    result = kSmccc11;
    break;
  case kSmcccFeatures:
    if (static_cast<uint32_t>(r.x[1]) == kTimeFeatures) {
      result = kSuccess;
    }
    break;
  case kTimeFeatures & ~kWide:
    if ((static_cast<uint32_t>(r.x[1]) == kTimeFeatures) ||
        (static_cast<uint32_t>(r.x[1]) == kStolenTime)) {
      result = kSuccess;
    }
    break;
  case kStolenTime & ~kWide: {
    // The kernel writes the record from here on, through the worker's own mapping of it.
    auto address = kStolenTimeStart + uint64_t{processor.number} * 64;
    VcpuParavirtualState state = {.stolenTime =
                                      reinterpret_cast<uint64_t>(memory_.at(address, 64))};
    if (state.stolenTime &&
        (base::vcpuWriteState(processor.vcpu, VcpuStateKind::kParavirtual, &state, sizeof(state)) ==
         SystemCallError::kSuccess)) {
      result = static_cast<int64_t>(address);
    }
    break;
  }
  case kMigrateInfoType:
    result = kNoMigration;
    break;
  case kCpuOn: {
    auto number = target(argument(1));
    if (number < 0) {
      result = kInvalidParameters;
    } else if (started_[number].exchange(true)) {
      result = kAlreadyOn;
    } else {
      auto entry = argument(2);
      auto context = argument(3);
      std::thread([this, number, entry, context] {
        run(static_cast<uint32_t>(number), entry, context);
      }).detach();
      result = kSuccess;
    }
    break;
  }
  case kCpuOff:
    return false;
  case kAffinityInfo: {
    auto number = target(argument(1));
    result = ((number < 0) || (argument(2) != 0)) ? kInvalidParameters
             : started_[number]                   ? kOn
                                                  : kOff;
    break;
  }
  case kSystemOff:
    base::logInfo("Linux stopped.");
    stop(0);
  case kSystemReset:
    base::logError("Linux stopped: it restarted.");
    stop(1);
  default:
    base::logDebug("Linux's processor %u called function %#x, which is not supported.",
                   processor.number, function);
    break;
  }
  r.x[0] = static_cast<uint64_t>(result);
  processor.finish(r.pc);
  return true;
}

void Machine::systemRegister(Processor &processor) {
  auto &exit = processor.exit;
  auto encoding = exit.address;
  bool read = exit.reason == VcpuExitReason::kReadRegister;
  // Those the processor's maker defines, and the physical timer, which the kernel keeps for
  // itself, are absent. The rest the kernel traps, such as the debug, performance monitor and error
  // record registers, read as zero and ignore writes: the guest finds none of each.
  bool timer = (op0(encoding) == 3) && (op1(encoding) == 3) && (crn(encoding) == 14);
  if ((op0(encoding) == 3) && ((crn(encoding) == 11) || (crn(encoding) == 15) || timer)) {
    base::logDebug("Linux's processor %u %s system register %#llx.", processor.number,
                   read ? "read" : "wrote", static_cast<unsigned long long>(encoding));
    processor.undefined();
    return;
  }
  if (read) {
    processor.set(exit.target, 0);
  }
  processor.finish(exit.nextInstruction);
}

void Machine::device(Processor &processor) {
  auto &exit = processor.exit;
  if (windowFault(exit.address, exit.error)) {
    return;
  }
  if ((exit.error != SystemCallError::kFault) || (exit.access & kVcpuAccessFetch) || !exit.size) {
    base::logError("Linux's processor %u could not reach %#llx at %#llx (%d).", processor.number,
                   static_cast<unsigned long long>(exit.address),
                   static_cast<unsigned long long>(exit.registers.pc),
                   static_cast<int>(exit.error));
    stop(1);
  }
  {
    std::lock_guard held(lock_);
    if (exit.access & kVcpuAccessWrite) {
      write(exit.address, exit.size, processor.value(exit.target) & mask(exit.size));
    } else {
      auto value = read(exit.address, exit.size) & mask(exit.size);
      if ((exit.access & kVcpuAccessSignExtend) && (exit.size < 8)) {
        auto shift = 64 - exit.size * 8;
        value = static_cast<uint64_t>(static_cast<int64_t>(value << shift) >> shift);
      }
      if (!(exit.access & kVcpuAccessWide)) {
        value &= 0xffffffff;
      }
      processor.set(exit.target, value);
    }
  }
  processor.finish(exit.nextInstruction);
}

uint64_t Machine::readOther(uint64_t address, unsigned size) {
  if ((address >= kDistributorStart) && (address - kDistributorStart < kDistributorSize)) {
    return distributor_->read(address - kDistributorStart, size);
  }
  if ((address >= kSerialStart) && (address - kSerialStart < kSerialSize)) {
    return (address - kSerialStart == kSerialStatus) ? kSerialReady : 0;
  }
  // Nothing is there, as an absent device reads.
  return ~uint64_t{0};
}

void Machine::writeOther(uint64_t address, unsigned size, uint64_t value) {
  if ((address >= kDistributorStart) && (address - kDistributorStart < kDistributorSize)) {
    distributor_->write(address - kDistributorStart, size, value);
  } else if ((address == kSerialStart) && early_) {
    serial(static_cast<uint8_t>(value));
  }
}

void Machine::deliver(uint32_t processor, uint32_t id, uint8_t priority) {
  uint64_t handle = (processor < kGuestMostVcpus) ? processors_[processor].load() : 0;
  if (!handle) {
    handle = processors_[0].load();
  }
  if (handle) {
    (void)base::vcpuInterrupt(VcpuHandle(handle), id, priority);
  }
}
} // namespace desktop::vms::worker
