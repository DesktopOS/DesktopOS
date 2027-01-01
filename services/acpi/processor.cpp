/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Processor idle states
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <algorithm>
#include <base/commandline.h>
#include <base/log.h>
#include <base/process.h>
#include <base/system/system.h>
#include <cpuid.h>
#include <cstdio>
#include <cstring>
#include <deque>
#include <optional>
#include <string>
#include <vector>

// Reads each processor's _CST and hands the states to the kernel through systemIdleStates, which
// chooses between them in the idle loop. See services/acpi/acpi.md.
namespace desktop::acpi {
namespace {
// _CST's state types. C3 in general also requires the bus master arbitration the FADT describes,
// which the kernel does not do; see decode for the one kind kept.
constexpr uint64_t kTypeC1 = 1;
constexpr uint64_t kTypeC2 = 2;
constexpr uint64_t kTypeC3 = 3;

// A functional fixed hardware MWAIT register's access size, bit 1: the OS must keep bus masters
// from running while the processor is in the state (Intel's Processor Vendor-Specific ACPI). Clear,
// an Intel processor's C3-type state needs nothing done about them.
constexpr uint8_t kMwaitBusMasterAvoidance = 0x02;

// The capabilities an OS declares to firmware through each processor's _OSC, or the older _PDC,
// from the same document, as Linux names them. Firmware decides from them what _CST and _PSS
// return: the Dell XPS 13 DX13260's _CST asks for MWAIT hint 0 in every state until the OS has
// declared C2 and C3 through functional fixed hardware.
constexpr uint32_t kCapabilityPerformanceFfh = 0x0001;
constexpr uint32_t kCapabilityC1Halt = 0x0002;
constexpr uint32_t kCapabilityThrottlingFfh = 0x0004;
constexpr uint32_t kCapabilitySmpC1 = 0x0008;
constexpr uint32_t kCapabilitySmpC2C3 = 0x0010;
constexpr uint32_t kCapabilitySmpPerformanceSoftware = 0x0020;
constexpr uint32_t kCapabilitySmpThrottlingSoftware = 0x0080;
constexpr uint32_t kCapabilityC1Ffh = 0x0100;
constexpr uint32_t kCapabilityC2C3Ffh = 0x0200;
constexpr uint32_t kCapabilitySmpPerformanceHardware = 0x0800;
constexpr uint32_t kCapabilityCollaborativePerformance = 0x1000;

// The processor _OSC's UUID, 4077A616-290C-47BE-9EBD-D87058713953, in ToUUID's byte order.
constexpr uint8_t kProcessorOscUuid[16] = {0x16, 0xa6, 0x77, 0x40, 0x0c, 0x29, 0xbe, 0x47,
                                           0x9e, 0xbd, 0xd8, 0x70, 0x58, 0x71, 0x39, 0x53};

// _OSC's first returned dword: a failure, an unrecognized UUID or revision, or capabilities the
// firmware masked. Masking still accepts the rest.
constexpr uint32_t kOscFailure = 0x02;
constexpr uint32_t kOscUnrecognizedUuid = 0x04;
constexpr uint32_t kOscUnrecognizedRevision = 0x08;
constexpr uint32_t kOscMasked = 0x10;

// A Generic Register Descriptor (ACPI 6.5, 6.4.3.7): tag, length, then the GAS fields.
constexpr uint8_t kGenericRegisterTag = 0x82;
constexpr size_t kGenericRegisterSize = 15;

// Functional fixed hardware on x86 (Intel's processor vendor-specific ACPI, adopted by AMD): the
// bit offset is the class, 1 for HLT and 2 for MWAIT with the address as its hint.
constexpr uint8_t kFixedHardwareHalt = 1;
constexpr uint8_t kFixedHardwareMwait = 2;

struct Processor {
  ACPI_HANDLE object = nullptr;
  uint32_t firmwareId = 0;
};

std::string pathOf(ACPI_HANDLE object) {
  char path[128] = {};
  ACPI_BUFFER name = {sizeof(path), path};
  if (ACPI_FAILURE(AcpiGetName(object, ACPI_FULL_PATHNAME, &name))) {
    return "?";
  }
  return path;
}

// Processor objects carry their ID; the newer processor devices name it with _UID.
ACPI_STATUS takeProcessorObject(ACPI_HANDLE object, UINT32, void *context, void **) {
  ACPI_OBJECT value = {};
  ACPI_BUFFER buffer = {sizeof(value), &value};
  if (ACPI_SUCCESS(AcpiEvaluateObject(object, nullptr, nullptr, &buffer)) &&
      (value.Type == ACPI_TYPE_PROCESSOR)) {
    static_cast<std::vector<Processor> *>(context)->push_back({object, value.Processor.ProcId});
  }
  return AE_OK;
}

ACPI_STATUS takeProcessorDevice(ACPI_HANDLE object, UINT32, void *context, void **) {
  ACPI_OBJECT value = {};
  ACPI_BUFFER buffer = {sizeof(value), &value};
  char method[] = "_UID";
  if (ACPI_SUCCESS(AcpiEvaluateObjectTyped(object, method, nullptr, &buffer, ACPI_TYPE_INTEGER))) {
    static_cast<std::vector<Processor> *>(context)->push_back(
        {object, static_cast<uint32_t>(value.Integer.Value)});
  }
  return AE_OK;
}

bool intelProcessor() {
  unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
  __get_cpuid(0, &eax, &ebx, &ecx, &edx);
  // "GenuineIntel", by the first four bytes in EBX.
  return ebx == 0x756e6547;
}

// What this OS declares, as Linux does on x86 (arch_acpi_set_proc_cap_bits), so firmware gives the
// _CST and _PSS it gives Linux: idle states by MWAIT or HLT on every processor, performance states
// through the model-specific register with either coordination, throttling with software
// coordination, and collaborative performance where the processor has HWP. Without MONITOR and
// MWAIT, the functional fixed hardware idle states are left out.
uint32_t processorCapabilities() {
  unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
  __get_cpuid(1, &eax, &ebx, &ecx, &edx);
  auto speedStep = (ecx & (1u << 7)) != 0;
  auto monitor = (ecx & (1u << 3)) != 0;
  auto thermalControl = (edx & (1u << 22)) != 0;

  unsigned powerEax = 0, powerEbx = 0, powerEcx = 0, powerEdx = 0;
  auto hwp = __get_cpuid(6, &powerEax, &powerEbx, &powerEcx, &powerEdx) && (powerEax & (1u << 7));

  uint32_t capabilities = kCapabilitySmpC2C3 | kCapabilitySmpC1 | kCapabilityC1Halt |
                          kCapabilityC1Ffh | kCapabilityC2C3Ffh | kCapabilitySmpThrottlingSoftware;
  if (speedStep) {
    capabilities |= kCapabilitySmpC1 | kCapabilityC1Halt | kCapabilitySmpPerformanceSoftware |
                    kCapabilitySmpPerformanceHardware | kCapabilityPerformanceFfh;
  }
  if (thermalControl) {
    capabilities |= kCapabilityThrottlingFfh;
  }
  if (hwp) {
    capabilities |= kCapabilityCollaborativePerformance;
  }
  if (!monitor) {
    capabilities &= ~(kCapabilityC1Ffh | kCapabilityC2C3Ffh);
  }
  return capabilities;
}

// Declares the capabilities to one processor's firmware, by _OSC if it has one and by _PDC
// otherwise. Returns false if it has neither or firmware refused them.
bool declareCapabilities(ACPI_HANDLE processor, uint32_t capabilities) {
  ACPI_HANDLE method = nullptr;
  char osc[] = "_OSC";
  if (ACPI_SUCCESS(AcpiGetHandle(processor, osc, &method))) {
    uint32_t dwords[2] = {0, capabilities};
    ACPI_OBJECT arguments[4] = {};
    arguments[0].Type = ACPI_TYPE_BUFFER;
    arguments[0].Buffer.Length = sizeof(kProcessorOscUuid);
    arguments[0].Buffer.Pointer = const_cast<uint8_t *>(kProcessorOscUuid);
    arguments[1].Type = ACPI_TYPE_INTEGER;
    arguments[1].Integer.Value = 1;
    arguments[2].Type = ACPI_TYPE_INTEGER;
    arguments[2].Integer.Value = 2;
    arguments[3].Type = ACPI_TYPE_BUFFER;
    arguments[3].Buffer.Length = sizeof(dwords);
    arguments[3].Buffer.Pointer = reinterpret_cast<uint8_t *>(dwords);
    ACPI_OBJECT_LIST list = {4, arguments};

    ACPI_BUFFER result = {ACPI_ALLOCATE_BUFFER, nullptr};
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(method, nullptr, &list, &result, ACPI_TYPE_BUFFER))) {
      return false;
    }

    const auto &answer = *static_cast<const ACPI_OBJECT *>(result.Pointer);
    uint32_t status = 0;
    if (answer.Buffer.Length >= sizeof(status)) {
      memcpy(&status, answer.Buffer.Pointer, sizeof(status));
    }
    ACPI_FREE(result.Pointer);
    if (status & (kOscFailure | kOscUnrecognizedUuid | kOscUnrecognizedRevision | kOscMasked)) {
      base::logDebug("%s's _OSC answered %#x.", pathOf(processor).c_str(), status);
    }
    return !(status & (kOscFailure | kOscUnrecognizedUuid | kOscUnrecognizedRevision));
  }

  char pdc[] = "_PDC";
  if (ACPI_FAILURE(AcpiGetHandle(processor, pdc, &method))) {
    return false;
  }

  uint32_t dwords[3] = {1, 1, capabilities};
  ACPI_OBJECT argument = {};
  argument.Type = ACPI_TYPE_BUFFER;
  argument.Buffer.Length = sizeof(dwords);
  argument.Buffer.Pointer = reinterpret_cast<uint8_t *>(dwords);
  ACPI_OBJECT_LIST list = {1, &argument};
  return ACPI_SUCCESS(AcpiEvaluateObject(method, nullptr, &list, nullptr));
}

// One _CST entry as the kernel takes it, or false for one it cannot use.
bool decode(const ACPI_OBJECT &entry, IdleState &state, std::string &skipped) {
  if ((entry.Type != ACPI_TYPE_PACKAGE) || (entry.Package.Count < 4)) {
    skipped = "malformed";
    return false;
  }

  const auto &registerObject = entry.Package.Elements[0];
  const auto &type = entry.Package.Elements[1];
  const auto &latency = entry.Package.Elements[2];
  if ((registerObject.Type != ACPI_TYPE_BUFFER) ||
      (registerObject.Buffer.Length < kGenericRegisterSize) ||
      (registerObject.Buffer.Pointer[0] != kGenericRegisterTag) ||
      (type.Type != ACPI_TYPE_INTEGER) || (latency.Type != ACPI_TYPE_INTEGER)) {
    skipped = "malformed";
    return false;
  }

  const auto *bytes = registerObject.Buffer.Pointer;
  auto space = bytes[3];
  auto classCode = bytes[5];
  uint64_t address = 0;
  memcpy(&address, bytes + 7, sizeof(address));

  auto accessSize = bytes[6];
  auto mwait = (space == ACPI_ADR_SPACE_FIXED_HARDWARE) && (classCode == kFixedHardwareMwait);
  auto c3WithoutArbitration = (type.Integer.Value == kTypeC3) && mwait && intelProcessor() &&
                              !(accessSize & kMwaitBusMasterAvoidance);
  if ((type.Integer.Value != kTypeC1) && (type.Integer.Value != kTypeC2) && !c3WithoutArbitration) {
    skipped = "C" + std::to_string(type.Integer.Value);
    return false;
  }

  state.exitLatency = static_cast<uint32_t>(std::min<uint64_t>(latency.Integer.Value, UINT32_MAX));
  state.address = static_cast<uint32_t>(address);

  if (mwait) {
    state.entry = IdleEntry::kMwait;
  } else if ((space == ACPI_ADR_SPACE_FIXED_HARDWARE) && (classCode == kFixedHardwareHalt)) {
    state.entry = IdleEntry::kHalt;
  } else if ((space == ACPI_ADR_SPACE_SYSTEM_IO) && (type.Integer.Value != kTypeC1)) {
    state.entry = IdleEntry::kIoRead;
  } else if (type.Integer.Value == kTypeC1) {
    // C1 is HLT whatever register firmware names for it.
    state.entry = IdleEntry::kHalt;
  } else {
    skipped = "C2 in address space " + std::to_string(space);
    return false;
  }
  return true;
}

// The processor's usable states, shallowest first, beginning with a C1. Empty without _CST.
std::vector<IdleState> readStates(const Processor &processor) {
  std::vector<IdleState> states;

  ACPI_BUFFER held = {ACPI_ALLOCATE_BUFFER, nullptr};
  char method[] = "_CST";
  if (ACPI_FAILURE(
          AcpiEvaluateObjectTyped(processor.object, method, nullptr, &held, ACPI_TYPE_PACKAGE))) {
    return states;
  }

  // The first element is the count; the states follow.
  const auto &package = *static_cast<const ACPI_OBJECT *>(held.Pointer);
  for (unsigned index = 1; index < package.Package.Count; ++index) {
    IdleState state = {};
    std::string skipped;
    if (decode(package.Package.Elements[index], state, skipped)) {
      states.push_back(state);
    } else {
      base::logDebug("Skipping a %s state in %s's _CST.", skipped.c_str(),
                     pathOf(processor.object).c_str());
    }
  }
  ACPI_FREE(held.Pointer);

  std::stable_sort(states.begin(), states.end(), [](const IdleState &left, const IdleState &right) {
    return left.exitLatency < right.exitLatency;
  });
  if (states.empty() || (states.front().entry == IdleEntry::kIoRead)) {
    states.insert(states.begin(), IdleState{IdleEntry::kHalt, 0, 0});
  }
  if (states.size() > kMaxIdleStates) {
    states.resize(kMaxIdleStates);
  }
  return states;
}

const char *entryName(IdleEntry entry) {
  switch (entry) {
  case IdleEntry::kHalt:
    return "halt";
  case IdleEntry::kMwait:
    return "mwait";
  case IdleEntry::kIoRead:
    return "port read";
  case IdleEntry::kWait: // aarch64's own
    break;
  }
  return "?";
}

std::string describe(const std::vector<IdleState> &states) {
  std::string text;
  for (size_t index = 0; index < states.size(); ++index) {
    char line[64];
    snprintf(line, sizeof(line), "%s%s %#x, %u us", index ? "; " : "",
             entryName(states[index].entry), states[index].address, states[index].exitLatency);
    text += line;
  }
  return text;
}
// Every processor the namespace describes, as Processor objects or ACPI0007 devices.
std::vector<Processor> findProcessors() {
  std::vector<Processor> processors;
  AcpiWalkNamespace(ACPI_TYPE_PROCESSOR, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX, takeProcessorObject,
                    nullptr, &processors, nullptr);
  char hardwareId[] = "ACPI0007";
  AcpiGetDevices(hardwareId, takeProcessorDevice, &processors, nullptr);
  return processors;
}

// One processor's performance states as given to the kernel, kept so a change to _PPC can be
// applied by giving them again with the new limit.
struct Performance {
  Processor processor;
  uint32_t controlRegister = 0;
  std::vector<PerformanceState> states;
  std::string path;
};

// Kept for the life of the service, since notification handlers point into it. A deque, so adding
// one does not move the others.
std::deque<Performance> Performances;

// Intel's IA32_PERF_CTL and AMD's P-state control register.
constexpr uint32_t kIntelPerformanceControl = 0x199;
constexpr uint32_t kAmdPerformanceControl = 0xc0010062;

// _PCT's control register, if it is functional fixed hardware: the only kind the kernel writes. As
// Linux's acpi-cpufreq reads it, functional fixed hardware means the vendor's performance control
// register whatever address it gives: the Dell XPS 13 DX13260's gives 0. An AMD address that is
// not zero is taken as given. The status register is not used.
std::optional<uint32_t> readControlRegister(ACPI_HANDLE object) {
  ACPI_BUFFER held = {ACPI_ALLOCATE_BUFFER, nullptr};
  char method[] = "_PCT";
  if (ACPI_FAILURE(AcpiEvaluateObjectTyped(object, method, nullptr, &held, ACPI_TYPE_PACKAGE))) {
    return std::nullopt;
  }

  std::optional<uint32_t> found;
  const auto &package = *static_cast<const ACPI_OBJECT *>(held.Pointer);
  if (package.Package.Count >= 1) {
    const auto &control = package.Package.Elements[0];
    if ((control.Type == ACPI_TYPE_BUFFER) && (control.Buffer.Length >= kGenericRegisterSize) &&
        (control.Buffer.Pointer[0] == kGenericRegisterTag) &&
        (control.Buffer.Pointer[3] == ACPI_ADR_SPACE_FIXED_HARDWARE)) {
      uint64_t address = 0;
      memcpy(&address, control.Buffer.Pointer + 7, sizeof(address));
      if (intelProcessor()) {
        found = kIntelPerformanceControl;
      } else {
        found = address ? static_cast<uint32_t>(address) : kAmdPerformanceControl;
      }
    }
  }
  ACPI_FREE(held.Pointer);
  return found;
}

// _PSS: six integers per state, of which the frequency, power and control value are used.
std::vector<PerformanceState> readPerformanceStates(ACPI_HANDLE object) {
  std::vector<PerformanceState> states;
  ACPI_BUFFER held = {ACPI_ALLOCATE_BUFFER, nullptr};
  char method[] = "_PSS";
  if (ACPI_FAILURE(AcpiEvaluateObjectTyped(object, method, nullptr, &held, ACPI_TYPE_PACKAGE))) {
    return states;
  }

  const auto &package = *static_cast<const ACPI_OBJECT *>(held.Pointer);
  for (unsigned index = 0; index < package.Package.Count; ++index) {
    const auto &entry = package.Package.Elements[index];
    if ((entry.Type != ACPI_TYPE_PACKAGE) || (entry.Package.Count < 6) ||
        std::any_of(entry.Package.Elements, entry.Package.Elements + 6,
                    [](const ACPI_OBJECT &field) { return field.Type != ACPI_TYPE_INTEGER; })) {
      states.clear();
      break;
    }
    states.push_back({static_cast<uint32_t>(entry.Package.Elements[0].Integer.Value),
                      static_cast<uint32_t>(entry.Package.Elements[1].Integer.Value),
                      entry.Package.Elements[4].Integer.Value});
  }
  ACPI_FREE(held.Pointer);

  if (states.size() > kMaxPerformanceStates) {
    states.resize(kMaxPerformanceStates);
  }
  return states;
}

// _PPC, the fastest state the platform allows now, as an index. Absent means all of them.
uint32_t readLimit(ACPI_HANDLE object, size_t count) {
  ACPI_OBJECT value = {};
  ACPI_BUFFER buffer = {sizeof(value), &value};
  char method[] = "_PPC";
  if (ACPI_FAILURE(AcpiEvaluateObjectTyped(object, method, nullptr, &buffer, ACPI_TYPE_INTEGER))) {
    return 0;
  }
  return static_cast<uint32_t>(std::min<uint64_t>(value.Integer.Value, count ? count - 1 : 0));
}

SystemCallError givePerformance(const Performance &performance, uint32_t limit) {
  return base::systemPerformanceStates(base::systemHandle(), performance.processor.firmwareId,
                                       performance.controlRegister, performance.states.data(),
                                       performance.states.size(), limit);
}

// The platform changed _PPC (notification 0x80), as the HP EliteBook 745 G6's embedded controller
// does. Runs on a worker thread, which may run the interpreter.
constexpr UINT32 kPerformanceChanged = 0x80;

void performanceNotified(ACPI_HANDLE, UINT32 value, void *context) {
  if (value != kPerformanceChanged) {
    return;
  }

  const auto &performance = *static_cast<const Performance *>(context);
  auto limit = readLimit(performance.processor.object, performance.states.size());
  auto result = givePerformance(performance, limit);
  if (result == SystemCallError::kSuccess) {
    base::logInfo("%s may now run at up to %u MHz.", performance.path.c_str(),
                  performance.states[limit].frequency);
  } else {
    base::logWarning("Applying %s's new performance limit failed: %ld.", performance.path.c_str(),
                     static_cast<long>(result));
  }
}
} // namespace

void setProcessorPerformanceStates() {
  // pstates=0 leaves every processor at the frequency firmware chose, for asking whether a fault
  // needs the kernel choosing them.
  if (base::commandLineOption("pstates") == "0") {
    base::logInfo("pstates=0: processors keep the frequency firmware left them at.");
    return;
  }

  unsigned given = 0;
  std::string summary;
  uint32_t limit = 0;

  for (const auto &processor : findProcessors()) {
    auto controlRegister = readControlRegister(processor.object);
    auto states = readPerformanceStates(processor.object);
    if (!controlRegister || (states.size() <= 1)) {
      continue;
    }

    auto &performance = Performances.emplace_back(
        Performance{processor, *controlRegister, std::move(states), pathOf(processor.object)});
    limit = readLimit(processor.object, performance.states.size());
    auto result = givePerformance(performance, limit);
    if (result == SystemCallError::kNotFound) {
      // Described but not started, as with smp=.
      Performances.pop_back();
      continue;
    }
    if (result == SystemCallError::kNoCall) {
      // The processor chooses its own frequency
      // (kernel/performance.md#hardware-controlled-performance), so none of them want the table.
      base::logInfo("The processors choose their own frequencies; %s's _PSS is not used.",
                    performance.path.c_str());
      Performances.pop_back();
      return;
    }
    if (result != SystemCallError::kSuccess) {
      base::logWarning("The kernel refused %s's performance states (register %#x): %ld.",
                       performance.path.c_str(), performance.controlRegister,
                       static_cast<long>(result));
      Performances.pop_back();
      continue;
    }

    auto status = AcpiInstallNotifyHandler(processor.object, ACPI_DEVICE_NOTIFY,
                                           performanceNotified, &performance);
    if (ACPI_FAILURE(status)) {
      base::logWarning("Could not watch %s for performance limits: %s", performance.path.c_str(),
                       AcpiFormatException(status));
    }

    ++given;
    std::string described;
    for (const auto &state : performance.states) {
      described += (described.empty() ? "" : ", ") + std::to_string(state.frequency);
    }
    described += " MHz";
    if (summary.empty()) {
      summary = described;
    } else if (summary != described) {
      summary = "differing by processor";
    }
  }

  if (given) {
    base::logInfo("Gave %u processor(s) performance states: %s, the fastest allowed %u MHz.", given,
                  summary.c_str(), Performances.front().states[limit].frequency);
  }
}

void declareProcessorCapabilities() {
  auto capabilities = processorCapabilities();
  unsigned declared = 0;
  unsigned processors = 0;
  for (const auto &processor : findProcessors()) {
    ++processors;
    if (declareCapabilities(processor.object, capabilities)) {
      ++declared;
    }
  }

  if (declared) {
    base::logInfo("Declared processor capabilities %#x to %u of %u processor(s).", capabilities,
                  declared, processors);
  }
}

void setProcessorIdleStates() {
  auto system = base::systemHandle();
  unsigned given = 0;
  std::string summary;
  for (const auto &processor : findProcessors()) {
    auto states = readStates(processor);
    if (states.size() <= 1) {
      continue;
    }

    auto result =
        base::systemIdleStates(system, processor.firmwareId, states.data(), states.size());

    // MWAIT the processor cannot use as the kernel needs it, as under some hypervisors: HLT
    // instead, which ends the same way but cannot be measured.
    if (result == SystemCallError::kInvalid) {
      for (auto &state : states) {
        if (state.entry == IdleEntry::kMwait) {
          state.entry = IdleEntry::kHalt;
          state.address = 0;
        }
      }
      result = base::systemIdleStates(system, processor.firmwareId, states.data(), states.size());
    }

    if (result == SystemCallError::kNotFound) {
      // Described but not started, as with smp=.
      continue;
    }
    if (result != SystemCallError::kSuccess) {
      base::logWarning("The kernel refused %s's idle states (%s): %ld.",
                       pathOf(processor.object).c_str(), describe(states).c_str(),
                       static_cast<long>(result));
      continue;
    }

    ++given;
    auto described = describe(states);
    if (summary.empty()) {
      summary = described;
    } else if (summary != described) {
      summary = "differing by processor";
    }
  }

  if (given) {
    base::logInfo("Gave %u processor(s) idle states: %s.", given, summary.c_str());
  }
}
} // namespace desktop::acpi
