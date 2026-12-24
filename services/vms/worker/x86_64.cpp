/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Linux guest on x86_64
 *   Desktop VM Manager
 **********************************************************/
#include "machine.h"
#include <algorithm>
#include <base/log.h>
#include <base/system/guest.h>
#include <base/system/handle.h>
#include <base/system/time.h>
#include <base/system/vmar.h>
#include <cpuid.h>
#include <elf.h>
#include <string.h>
#include <thread>
#include <unistd.h>
#include <x86intrin.h>

namespace desktop::vms::worker {
namespace {

// Where the boot loader's part is in low memory.
constexpr uint64_t kBiosData = 0x400;
constexpr uint64_t kSegments = 0x1000;
constexpr uint64_t kBootParameters = 0x7000;
constexpr uint64_t kStack = 0x8ff0;
constexpr uint64_t kTables = 0x9000;
constexpr uint64_t kCommandLine = 0x20000;
constexpr size_t kMostCommandLine = 2048;
constexpr uint64_t kMultiprocessorTable = 0xf0000;

// The first 640 KB but its last, and memory from 1 MB up, are Linux's to use.
constexpr uint64_t kBaseMemoryEnd = 0x9fc00;
constexpr uint64_t kExtendedMemory = 0x100000;

// The identity map Linux is entered with, in 2 MB pages: enough for its image.
constexpr uint64_t kIdentityMapped = uint64_t{4} << 30;

constexpr uint16_t kCodeSelector = 0x10;
constexpr uint16_t kDataSelector = 0x18;

// The I/O APIC pin of the first device; each next device has the next.
constexpr unsigned kFirstPin = 5;

// The port of the serial line's status, and the bits that say it is ready to send.
constexpr uint16_t kSerialData = 0x3f8;
constexpr uint16_t kSerialStatus = 0x3fd;
constexpr uint8_t kSerialReady = 0x60;

// A PC's ways to reset it.
constexpr uint16_t kKeyboardCommand = 0x64;
constexpr uint8_t kKeyboardReset = 0xfe;
constexpr uint16_t kResetControl = 0xcf9;

// Linux's model-specific registers that the guest may read and write and that change nothing here:
// the microcode revision, debugging control, Intel's miscellaneous features, the memory type
// ranges, and AMD's configuration registers that Linux sets for errata.
constexpr uint32_t kMiscEnable = 0x1a0;
constexpr uint32_t kMemoryTypeRanges = 0xfe;
constexpr uint32_t kMemoryTypeDefault = 0x2ff;
constexpr uint32_t kKeptRegisters[] = {
    0x8b,       0x1d9,      kMiscEnable, kMemoryTypeRanges, kMemoryTypeDefault, 0xc0010015,
    0xc0011020, 0xc0011021, 0xc0011022,  0xc0011023,        0xc0011029};

// Fast string operations on, and branch trace and precise event sampling not there.
constexpr uint64_t kMiscEnableDefault = 0x1801;

// KVM's registers for what it shares with a processor, its steal time record and its end of
// interrupt byte (VcpuParavirtualState). Each is written with the address, and the low bit set to
// turn it on.
constexpr uint32_t kStealTime = 0x4b564d03;
constexpr uint32_t kEndOfInterrupt = 0x4b564d04;
constexpr uint64_t kShared = 1;

// Memory type ranges that are on, with none but the default, write-back. Without them Linux maps
// what is not RAM, such as the system image, uncached.
constexpr uint64_t kWriteBackDefault = 0x806;

constexpr uint64_t kPaging = uint64_t{1} << 31;
constexpr uint64_t kLongModeActive = uint64_t{1} << 10;
constexpr uint64_t kOsXsaveEnabled = uint64_t{1} << 18;

template <typename T> void put(uint8_t *at, T value) { memcpy(at, &value, sizeof(value)); }

uint8_t checksum(const uint8_t *bytes, size_t size) {
  uint8_t sum = 0;
  for (size_t i = 0; i < size; ++i) {
    sum = static_cast<uint8_t>(sum + bytes[i]);
  }
  return static_cast<uint8_t>(-sum);
}

uint64_t mask(unsigned size) {
  return (size >= 8) ? ~uint64_t{0} : (uint64_t{1} << (size * 8)) - 1;
}

// The host's answer to cpuid.
Identity::Leaf hostIdentity(uint32_t leaf, uint32_t subleaf) {
  Identity::Leaf answer;
  __cpuid_count(leaf, subleaf, answer.eax, answer.ebx, answer.ecx, answer.edx);
  return answer;
}

// The host's time stamp counter's rate, in kHz, as the kernel counts it.
uint64_t counterRate() {
  PagesetHandle page;
  if (base::clockPage(&page) != SystemCallError::kSuccess) {
    return 0;
  }
  uintptr_t start = 0;
  VmarHandle window;
  uint64_t rate = 0;
  if (base::vmarReserve(kCurrentAddressSpace, 4096, 0, &start, &window) ==
      SystemCallError::kSuccess) {
    VmarMapRequest request = {};
    request.vmar = window;
    request.requestedStart = start;
    request.size = 4096;
    request.protection = request.maximumProtection = MemoryPermissions::kRead;
    request.cache = MemoryCache::kWriteBack;
    request.pageset = page;
    if (base::vmarMap(&request, &start) == SystemCallError::kSuccess) {
      rate = reinterpret_cast<const ClockPage *>(start)->ticksPerMicrosecond * 1000;
    }
    (void)base::handleClose(window);
  }
  (void)base::handleClose(page);
  return rate;
}
} // namespace

struct Machine::Processor {
  uint32_t number = 0;
  VcpuHandle vcpu;
  VcpuExit exit = {};
  Registers numbered = {};
  // What Linux last wrote to kStealTime and kEndOfInterrupt.
  uint64_t stealTime = 0;
  uint64_t endOfInterrupt = 0;

  Processor() {
    auto &r = exit.registers;
    uint64_t *order[16] = {&r.rax, &r.rcx, &r.rdx, &r.rbx, &r.rsp, &r.rbp, &r.rsi, &r.rdi,
                           &r.r8,  &r.r9,  &r.r10, &r.r11, &r.r12, &r.r13, &r.r14, &r.r15};
    memcpy(numbered.numbered, order, sizeof(order));
  }

  // Goes on after the instruction, with the registers as the worker left them.
  void finish(uint64_t next) {
    exit.registers.rip = next;
    exit.changes = kVcpuRegisters;
  }
};

Machine::Machine(const Configuration &configuration)
    : configuration_(configuration), identity_(hostIdentity, configuration.processors) {
  registers_[kMemoryTypeDefault] = kWriteBackDefault;
  registers_[kMiscEnable] = kMiscEnableDefault;
}

void Machine::makeInterruptController() {
  ioApic_ = std::make_unique<IoApic>(
      static_cast<uint8_t>(configuration_.processors),
      [this](uint32_t processor, uint8_t vector) { deliver(processor, vector); });
}

std::function<void()> Machine::line(unsigned index) {
  return [this, pin = kFirstPin + index] { ioApic_->raise(pin); };
}

void Machine::startFirst() {
  started_[0] = true;
  std::thread([this] { run(0, 0); }).detach();
}

bool Machine::load() {
  auto size = configuration_.kernelSize;
  uintptr_t start = 0;
  VmarHandle window;
  auto pages = (size + 4095) & ~uint64_t{4095};
  if ((size < sizeof(Elf64_Ehdr)) || (base::vmarReserve(kCurrentAddressSpace, pages, 0, &start,
                                                        &window) != SystemCallError::kSuccess)) {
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
  Elf64_Ehdr header;
  memcpy(&header, file, sizeof(header));
  bool loaded = !memcmp(header.e_ident, ELFMAG, SELFMAG) &&
                (header.e_ident[EI_CLASS] == ELFCLASS64) && (header.e_machine == EM_X86_64) &&
                (header.e_phentsize == sizeof(Elf64_Phdr)) && (header.e_phoff <= size) &&
                (header.e_phnum <= (size - header.e_phoff) / sizeof(Elf64_Phdr));
  for (unsigned i = 0; loaded && (i < header.e_phnum); ++i) {
    Elf64_Phdr segment;
    memcpy(&segment, file + header.e_phoff + i * sizeof(Elf64_Phdr), sizeof(segment));
    if (segment.p_type != PT_LOAD) {
      continue;
    }
    auto *to = memory_.at(segment.p_paddr, segment.p_memsz);
    if (!to || (segment.p_paddr < kExtendedMemory) || (segment.p_filesz > segment.p_memsz) ||
        (segment.p_offset > size) || (segment.p_filesz > size - segment.p_offset)) {
      loaded = false;
      break;
    }
    memcpy(to, file + segment.p_offset, segment.p_filesz);
  }
  entry_ = header.e_entry;
  (void)base::handleClose(window);
  if (!loaded) {
    base::logError("Linux's kernel is not one this computer can start.");
  }
  return loaded;
}

std::string Machine::commandLine() const {
  std::string line = "console=hvc0 panic=-1 reboot=t tsc=reliable";
  line += " tsc_early_khz=" + std::to_string(counterRate());
  // Linux's messages from the start, on the serial port, when the log takes the worker's debug
  // messages; otherwise only its warnings, once its console is up.
  line += early_ ? " earlyprintk=serial,ttyS0" : " quiet";
  line += " root=/dev/pmem0 rootfstype=erofs rootflags=dax ro rootwait";
  line += " init=/usr/lib/desktop/agent";
  // Memory plugged in goes where it can be unplugged again, as far as Linux's own needs allow. An
  // allocation larger than the memory Linux has is not refused: Linux grows as it is touched.
  line += " memory_hotplug.online_policy=auto-movable sysctl.vm.overcommit_memory=1";
  // The most memory Linux may grow to, for the agent.
  line += " desktop.memory=" + std::to_string(configuration_.most);
  char device[96];
  for (size_t i = 0; i < devices_.size(); ++i) {
    snprintf(device, sizeof(device), " virtio_mmio.device=4K@%#llx:%zu",
             static_cast<unsigned long long>(kDevicesStart + i * kDeviceSize), kFirstPin + i);
    line += device;
  }
  return line;
}

bool Machine::build() {
  auto line = commandLine();
  auto *parameters = memory_.at(kBootParameters, 4096);
  auto *tables = memory_.at(kTables, 6 * 4096);
  auto *segments = memory_.at(kSegments, 32);
  auto *command = memory_.at(kCommandLine, kMostCommandLine);
  auto *bios = memory_.at(kBiosData, 0x100);
  if (!parameters || !tables || !segments || !command || !bios ||
      (line.size() >= kMostCommandLine) || (memory_.bytes() < 64 << 20)) {
    base::logError("Linux's boot parameters do not fit.");
    return false;
  }
  memcpy(command, line.c_str(), line.size() + 1);

  // The base memory's size in KB, where a PC's firmware leaves it.
  put<uint16_t>(bios + 0x13, kBaseMemoryEnd >> 10);

  // Segments for Linux's 64-bit entry: its code at 0x10 and data at 0x18.
  put<uint64_t>(segments + kCodeSelector, 0x00af9b000000ffff);
  put<uint64_t>(segments + kDataSelector, 0x00cf93000000ffff);

  // The first 4 GB mapped as they are.
  put<uint64_t>(tables, (kTables + 0x1000) | 3);
  for (uint64_t gigabyte = 0; gigabyte < kIdentityMapped >> 30; ++gigabyte) {
    auto directory = kTables + 0x2000 + gigabyte * 0x1000;
    put<uint64_t>(tables + 0x1000 + gigabyte * 8, directory | 3);
    for (uint64_t i = 0; i < 512; ++i) {
      put<uint64_t>(tables + (directory - kTables) + i * 8, (gigabyte << 30) | (i << 21) | 0x83);
    }
  }

  // The boot parameters: the setup header's fields a 64-bit boot loader fills in, and the memory
  // map.
  put<uint16_t>(parameters + 0x1fe, 0xaa55);
  put<uint32_t>(parameters + 0x202, 0x53726448);
  put<uint16_t>(parameters + 0x206, 0x020f);
  parameters[0x210] = 0xff;
  parameters[0x211] = 1;
  put<uint32_t>(parameters + 0x228, static_cast<uint32_t>(kCommandLine));
  put<uint32_t>(parameters + 0x230, 0x1000000);
  put<uint32_t>(parameters + 0x238, kMostCommandLine - 1);
  struct Range {
    uint64_t start;
    uint64_t size;
  };
  auto low = std::min(memory_.bytes(), kLowEnd);
  Range ranges[3] = {{0, kBaseMemoryEnd}, {kExtendedMemory, low - kExtendedMemory}, {}};
  unsigned count = 2;
  if (memory_.bytes() > kLowEnd) {
    ranges[count++] = {kHighStart, memory_.bytes() - kLowEnd};
  }
  parameters[0x1e8] = static_cast<uint8_t>(count);
  for (unsigned i = 0; i < count; ++i) {
    auto *range = parameters + 0x2d0 + i * 20;
    put<uint64_t>(range, ranges[i].start);
    put<uint64_t>(range + 8, ranges[i].size);
    put<uint32_t>(range + 16, 1);
  }

  // The multiprocessor table: the processors, one ISA bus, the I/O APIC, and each of its pins
  // routed as the bus's interrupt of the same number, an edge.
  auto processors = configuration_.processors;
  size_t length = 44 + 20 * processors + 8 + 8 + 8 * IoApic::kPins;
  auto *pointer = memory_.at(kMultiprocessorTable, 16 + length);
  if (!pointer) {
    return false;
  }
  memcpy(pointer, "_MP_", 4);
  put<uint32_t>(pointer + 4, static_cast<uint32_t>(kMultiprocessorTable + 16));
  pointer[8] = 1;
  pointer[9] = 4;
  pointer[10] = checksum(pointer, 16);
  auto *table = pointer + 16;
  memcpy(table, "PCMP", 4);
  put<uint16_t>(table + 4, static_cast<uint16_t>(length));
  table[6] = 4;
  memcpy(table + 8, "DESKTOP LINUX       ", 20);
  put<uint16_t>(table + 34, static_cast<uint16_t>(processors + 2 + IoApic::kPins));
  put<uint32_t>(table + 36, 0xfee00000);
  auto identity = identity_.answer(1, 0, {});
  auto *at = table + 44;
  for (uint32_t i = 0; i < processors; ++i, at += 20) {
    at[0] = 0;
    at[1] = static_cast<uint8_t>(i);
    at[2] = 0x14;
    at[3] = i ? 1 : 3;
    put<uint32_t>(at + 4, identity.eax);
    put<uint32_t>(at + 8, identity.edx);
  }
  at[0] = 1;
  memcpy(at + 2, "ISA   ", 6);
  at += 8;
  auto ioApic = static_cast<uint8_t>(processors);
  at[0] = 2;
  at[1] = ioApic;
  at[2] = 0x11;
  at[3] = 1;
  put<uint32_t>(at + 4, static_cast<uint32_t>(kIoApicStart));
  at += 8;
  for (unsigned pin = 0; pin < IoApic::kPins; ++pin, at += 8) {
    at[0] = 3;
    at[5] = static_cast<uint8_t>(pin);
    at[6] = ioApic;
    at[7] = static_cast<uint8_t>(pin);
  }
  table[7] = checksum(table, length);
  return true;
}

uint64_t Machine::hostCount() { return __rdtsc(); }

void Machine::setCount(Processor &processor) {
  VcpuSystemState system = {};
  auto error = base::vcpuReadState(processor.vcpu, VcpuStateKind::kSystem, &system, sizeof(system));
  if (error == SystemCallError::kSuccess) {
    system.timeStampCounter = __rdtsc() - zero_.load();
    error = base::vcpuWriteState(processor.vcpu, VcpuStateKind::kSystem, &system, sizeof(system));
  }
  if (error != SystemCallError::kSuccess) {
    base::logError("Could not set the time stamp counter of Linux's processor %u (%d).",
                   processor.number, static_cast<int>(error));
    stop(1);
  }
}

void Machine::run(uint32_t number, uint8_t vector) {
  Processor processor;
  processor.number = number;
  auto error = base::vcpuCreate(configuration_.guest, number, &processor.vcpu);
  if (error != SystemCallError::kSuccess) {
    base::logError("Could not make Linux's processor %u (%d).", number, static_cast<int>(error));
    stop(1);
  }

  VcpuSystemState system = {};
  error = base::vcpuReadState(processor.vcpu, VcpuStateKind::kSystem, &system, sizeof(system));
  VcpuGeneralState general = {};
  general.rflags = 2;
  if (number == 0) {
    zero_ = __rdtsc();
    system.cs = {kCodeSelector, 0xa9b, 0xffffffff, 0};
    system.ds = system.es = system.fs = system.gs =
        system.ss = {kDataSelector, 0xc93, 0xffffffff, 0};
    system.gdtr = {0, 0, 31, kSegments};
    system.cr0 = 0x80010033;
    system.cr3 = kTables;
    system.cr4 = 0x20;
    system.efer = 0x500;
    // Linux's 64-bit entry, which takes its boot parameters in rsi.
    general.rip = entry_;
    general.rsi = kBootParameters;
    general.rsp = kStack;
  } else {
    // In real mode at the start-up page, with the first processor's time.
    system.cs.selector = static_cast<uint16_t>(vector) << 8;
    system.cs.base = uint64_t{vector} << 12;
    system.timeStampCounter = __rdtsc() - zero_.load();
  }
  if ((error != SystemCallError::kSuccess) ||
      ((error = base::vcpuWriteState(processor.vcpu, VcpuStateKind::kSystem, &system,
                                     sizeof(system))) != SystemCallError::kSuccess) ||
      ((error = base::vcpuWriteState(processor.vcpu, VcpuStateKind::kGeneral, &general,
                                     sizeof(general))) != SystemCallError::kSuccess) ||
      !share(processor)) {
    base::logError("Could not start Linux's processor %u (%d).", number, static_cast<int>(error));
    stop(1);
  }
  serve(processor);
}

void Machine::restart(SavedProcessor state) {
  Processor processor;
  processor.number = state.number;
  processor.stealTime = state.stolenTime;
  processor.endOfInterrupt = state.endOfInterrupt;
  auto error = base::vcpuCreate(configuration_.guest, state.number, &processor.vcpu);
  auto write = [&](VcpuStateKind kind, const auto &value) {
    if (error == SystemCallError::kSuccess) {
      error = base::vcpuWriteState(processor.vcpu, kind, &value, sizeof(value));
    }
  };
  // The interrupt state last: its timer is kept against the time stamp counter the system state
  // sets, and a write of the general state ends a halt.
  write(VcpuStateKind::kSystem, state.system);
  write(VcpuStateKind::kGeneral, state.general);
  write(VcpuStateKind::kVector, state.vector);
  write(VcpuStateKind::kInterrupts, state.interrupts);
  if ((error != SystemCallError::kSuccess) || !share(processor)) {
    base::logError("Could not make Linux's processor %u as it was saved (%d).", state.number,
                   static_cast<int>(error));
    stop(1);
  }
  serve(processor);
}

void Machine::saveShared(uint32_t number, SavedProcessor &state) {
  if (auto *processor = live_[number].load()) {
    state.stolenTime = processor->stealTime;
    state.endOfInterrupt = processor->endOfInterrupt;
  }
}

bool Machine::share(const Processor &processor) {
  VcpuParavirtualState state = {.flags = kVcpuCalls};
  auto locate = [this](uint64_t value, uint64_t size, uint64_t &address) {
    if (value & kShared) {
      address = reinterpret_cast<uint64_t>(memory_.at(value & ~kShared, size));
    }
    return !(value & kShared) || address;
  };
  return locate(processor.stealTime, 64, state.stolenTime) &&
         locate(processor.endOfInterrupt, 4, state.endOfInterrupt) &&
         (base::vcpuWriteState(processor.vcpu, VcpuStateKind::kParavirtual, &state,
                               sizeof(state)) == SystemCallError::kSuccess);
}

uint64_t Machine::hostFeatures(const Configuration &configuration) {
  return Identity(hostIdentity, configuration.processors).features();
}

void Machine::saveController(Saved &saved) {
  identity_.save(saved);
  ioApic_->save(saved);
  saved.put(static_cast<uint32_t>(registers_.size()));
  for (auto [number, value] : registers_) {
    saved.put(number).put(value);
  }
}

bool Machine::loadController(Loaded &loaded) {
  uint32_t count = 0;
  if (!identity_.load(loaded) || !ioApic_->load(loaded) || !loaded.get(count)) {
    return false;
  }
  registers_.clear();
  for (uint32_t index = 0; index < count; ++index) {
    uint32_t number = 0;
    uint64_t value = 0;
    if (!loaded.get(number) || !loaded.get(value)) {
      return false;
    }
    registers_[number] = value;
  }
  return true;
}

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
    case VcpuExitReason::kPortAccess:
      port(processor);
      break;
    case VcpuExitReason::kProcessorIdentity:
      identify(processor);
      break;
    case VcpuExitReason::kReadRegister:
    case VcpuExitReason::kWriteRegister:
      modelRegister(processor);
      break;
    case VcpuExitReason::kInterruptCommand:
      command(processor);
      break;
    case VcpuExitReason::kHalted:
      // With its interrupts off nothing wakes it: Linux has stopped this processor for good.
      live_[number] = nullptr;
      stopped();
      return;
    case VcpuExitReason::kShutdown:
      base::logError("Linux stopped: its processor %u reset.", number);
      stop(1);
    case VcpuExitReason::kInvalidState:
      base::logError("Linux's processor %u was refused its registers.", number);
      stop(1);
    case VcpuExitReason::kHypervisorCall:
    case VcpuExitReason::kInterruptWindow:
      base::logError("Linux's processor %u stopped for what it was not asked to.", number);
      stop(1);
    }
  }
}

void Machine::identify(Processor &processor) {
  auto &r = processor.exit.registers;
  auto leaf = static_cast<uint32_t>(r.rax);

  // Linux reads the extended state the guest enabled from leaves 1 and 13.
  Identity::Asker asker = {.number = processor.number};
  if ((leaf == 1) || (leaf == 0xd)) {
    VcpuSystemState system = {};
    (void)base::vcpuReadState(processor.vcpu, VcpuStateKind::kSystem, &system, sizeof(system));
    asker.extendedStates = system.cr4 & kOsXsaveEnabled;
    asker.states = system.xcr0;
  }

  auto answer = identity_.answer(leaf, static_cast<uint32_t>(r.rcx), asker);
  r.rax = answer.eax;
  r.rbx = answer.ebx;
  r.rcx = answer.ecx;
  r.rdx = answer.edx;
  processor.finish(processor.exit.nextInstruction);
}

void Machine::modelRegister(Processor &processor) {
  auto &exit = processor.exit;
  auto &r = exit.registers;
  auto number = static_cast<uint32_t>(r.rcx);
  if ((number == kStealTime) || (number == kEndOfInterrupt)) {
    sharedRegister(processor,
                   (number == kStealTime) ? processor.stealTime : processor.endOfInterrupt);
    return;
  }
  if (std::find(std::begin(kKeptRegisters), std::end(kKeptRegisters), number) ==
      std::end(kKeptRegisters)) {
    // One Linux does not have, as on a processor without it.
    base::logDebug("Linux's processor %u %s model-specific register %#x.", processor.number,
                   (exit.reason == VcpuExitReason::kReadRegister) ? "read" : "wrote", number);
    exit.exception = 13;
    exit.exceptionCode = 0;
    exit.changes = kVcpuException | kVcpuExceptionCode;
    return;
  }
  std::lock_guard held(lock_);
  if (exit.reason == VcpuExitReason::kWriteRegister) {
    registers_[number] = (r.rdx << 32) | (r.rax & 0xffffffff);
  } else {
    auto value = registers_[number];
    r.rax = value & 0xffffffff;
    r.rdx = value >> 32;
  }
  processor.finish(exit.nextInstruction);
}

void Machine::sharedRegister(Processor &processor, uint64_t &kept) {
  auto &exit = processor.exit;
  auto &r = exit.registers;
  if (exit.reason == VcpuExitReason::kReadRegister) {
    r.rax = kept & 0xffffffff;
    r.rdx = kept >> 32;
    processor.finish(exit.nextInstruction);
    return;
  }

  // The kernel uses the address from here on, through the worker's own mapping of it. One that is
  // not in memory or not aligned is refused as KVM refuses it.
  auto before = kept;
  kept = (r.rdx << 32) | (r.rax & 0xffffffff);
  if (!share(processor)) {
    kept = before;
    exit.exception = 13;
    exit.exceptionCode = 0;
    exit.changes = kVcpuException | kVcpuExceptionCode;
    return;
  }
  processor.finish(exit.nextInstruction);
}

void Machine::port(Processor &processor) {
  auto &exit = processor.exit;
  auto &r = exit.registers;
  if (exit.access & kVcpuAccessString) {
    // Nothing here moves strings: they move nothing.
    if (exit.access & kVcpuAccessRepeat) {
      r.rcx = 0;
    }
  } else if (exit.access & kVcpuAccessWrite) {
    auto value = static_cast<uint32_t>(r.rax & mask(exit.size));
    if ((exit.port == kSerialData) && early_) {
      std::lock_guard held(lock_);
      serial(static_cast<uint8_t>(value));
    } else if (((exit.port == kKeyboardCommand) && (value == kKeyboardReset)) ||
               ((exit.port == kResetControl) && (value & 4))) {
      base::logError("Linux stopped: it restarted.");
      stop(1);
    }
  } else {
    // An absent device reads as zero, which tells Linux there is no interrupt controller or timer
    // of a PC's at once.
    uint64_t value = (exit.port == kSerialStatus) ? kSerialReady : 0;
    if (exit.size == 4) {
      r.rax = value;
    } else {
      r.rax = (r.rax & ~mask(exit.size)) | value;
    }
  }
  processor.finish(exit.nextInstruction);
}

void Machine::command(Processor &processor) {
  auto command = processor.exit.interruptCommand;
  auto mode = (command >> 8) & 7;
  // Only a start-up does anything here: an INIT before it has nothing to reset.
  if (mode != 6) {
    return;
  }
  auto vector = static_cast<uint8_t>(command);
  auto destination = static_cast<uint32_t>(command >> 32);
  auto shorthand = (command >> 18) & 3;
  for (uint32_t number = 1; number < configuration_.processors; ++number) {
    bool chosen = (shorthand == 0) ? (destination == number)
                                   : ((shorthand == 2) || (number != processor.number));
    if (chosen && (shorthand != 1) && !started_[number].exchange(true)) {
      std::thread([this, number, vector] { run(number, vector); }).detach();
    }
  }
}

void Machine::deliver(uint32_t processor, uint8_t vector) {
  uint64_t handle = (processor < kGuestMostVcpus) ? processors_[processor].load() : 0;
  if (!handle) {
    handle = processors_[0].load();
  }
  if (handle) {
    (void)base::vcpuInterrupt(VcpuHandle(handle), vector, 0);
  }
}

bool Machine::translate(const VcpuSystemState &system, uint64_t linear, uint64_t &physical) const {
  if (!(system.cr0 & kPaging)) {
    physical = linear & 0xffffffff;
    return true;
  }
  // Linux runs in long mode whenever it touches a device.
  if (!(system.efer & kLongModeActive)) {
    return false;
  }
  constexpr uint64_t kAddress = 0x000ffffffffff000;
  auto table = system.cr3 & kAddress;
  for (int level = 3; level >= 0; --level) {
    auto *entry = memory_.at(table + ((linear >> (12 + 9 * level)) & 511) * 8, 8);
    if (!entry) {
      return false;
    }
    uint64_t value;
    memcpy(&value, entry, sizeof(value));
    if (!(value & 1)) {
      return false;
    }
    if ((level == 1 || level == 2) && (value & 0x80)) {
      auto span = (uint64_t{1} << (12 + 9 * level)) - 1;
      physical = (value & kAddress & ~span) | (linear & span);
      return true;
    }
    table = value & kAddress;
  }
  physical = table | (linear & 0xfff);
  return true;
}

size_t Machine::fetch(Processor &processor, uint8_t *code) {
  VcpuSystemState system = {};
  if (base::vcpuReadState(processor.vcpu, VcpuStateKind::kSystem, &system, sizeof(system)) !=
      SystemCallError::kSuccess) {
    return 0;
  }
  auto linear = system.cs.base + processor.exit.registers.rip;
  size_t fetched = 0;
  while (fetched < 15) {
    uint64_t physical = 0;
    if (!translate(system, linear + fetched, physical)) {
      break;
    }
    auto count = std::min<size_t>(15 - fetched, 4096 - ((linear + fetched) & 4095));
    auto *bytes = memory_.at(physical, count);
    if (!bytes) {
      break;
    }
    memcpy(code + fetched, bytes, count);
    fetched += count;
  }
  return fetched;
}

void Machine::device(Processor &processor) {
  auto &exit = processor.exit;
  if (windowFault(exit.address, exit.error)) {
    return;
  }
  if (exit.error != SystemCallError::kFault) {
    base::logError("Linux's processor %u could not reach %#llx (%d).", processor.number,
                   static_cast<unsigned long long>(exit.address), static_cast<int>(exit.error));
    stop(1);
  }
  uint8_t code[15];
  size_t available = exit.instructionLength;
  if (available) {
    memcpy(code, exit.instruction, std::min<size_t>(available, sizeof(code)));
  } else {
    available = fetch(processor, code);
  }
  Access access;
  if (!decode(code, available, processor.numbered, access)) {
    char bytes[64] = {};
    for (size_t i = 0, used = 0; i < std::min<size_t>(available, 15); ++i) {
      used += static_cast<size_t>(
          snprintf(bytes + used, sizeof(bytes) - used, " %02x", static_cast<unsigned>(code[i])));
    }
    base::logError("Linux's processor %u touched device memory at %#llx with an instruction the "
                   "worker does not take:%s.",
                   processor.number, static_cast<unsigned long long>(exit.address), bytes);
    stop(1);
  }
  {
    std::lock_guard held(lock_);
    if (access.write) {
      write(exit.address, access.size, access.value);
    } else {
      complete(access, read(exit.address, access.size), processor.numbered);
    }
  }
  processor.finish(exit.registers.rip + access.length);
}

uint64_t Machine::readOther(uint64_t address, unsigned) {
  if ((address >= kIoApicStart) && (address - kIoApicStart < kIoApicSize)) {
    return ioApic_->read(address - kIoApicStart);
  }
  // Nothing is there, as an absent device reads.
  return ~uint64_t{0};
}

void Machine::writeOther(uint64_t address, unsigned, uint64_t value) {
  if ((address >= kIoApicStart) && (address - kIoApicStart < kIoApicSize)) {
    ioApic_->write(address - kIoApicStart, static_cast<uint32_t>(value));
  }
}
} // namespace desktop::vms::worker
