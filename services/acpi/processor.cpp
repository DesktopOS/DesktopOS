/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Processor idle states
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <algorithm>
#include <base/log.h>
#include <base/process.h>
#include <base/system/system.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// Reads each processor's _CST and hands the states to the kernel through systemIdleStates, which
// chooses between them in the idle loop. See services/acpi/acpi.md.
namespace desktop::acpi {
namespace {
// _CST's state types. C3 also requires the bus master arbitration the FADT describes, which the
// kernel does not do, so C3 states are left out.
constexpr uint64_t kTypeC1 = 1;
constexpr uint64_t kTypeC2 = 2;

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

  if ((type.Integer.Value != kTypeC1) && (type.Integer.Value != kTypeC2)) {
    skipped = "C" + std::to_string(type.Integer.Value);
    return false;
  }

  state.exitLatency = static_cast<uint32_t>(std::min<uint64_t>(latency.Integer.Value, UINT32_MAX));
  state.address = static_cast<uint32_t>(address);

  if ((space == ACPI_ADR_SPACE_FIXED_HARDWARE) && (classCode == kFixedHardwareMwait)) {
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
} // namespace

void setProcessorIdleStates() {
  std::vector<Processor> processors;
  AcpiWalkNamespace(ACPI_TYPE_PROCESSOR, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX, takeProcessorObject,
                    nullptr, &processors, nullptr);
  char hardwareId[] = "ACPI0007";
  AcpiGetDevices(hardwareId, takeProcessorDevice, &processors, nullptr);

  auto system = base::systemHandle();
  unsigned given = 0;
  std::string summary;
  for (const auto &processor : processors) {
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
