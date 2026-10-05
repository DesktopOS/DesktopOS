/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Service manifests
 *   Desktop Loader
 **********************************************************/
#include "manifest.h"

#include <algorithm>
#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <utility>

namespace loader {
namespace {

// The keys a manifest may use. Anything else is rejected by name, so the error identifies the key
// rather than leaving the author to discover it had no effect.
bool isKnownKey(std::string_view key) {
  return (key == "program") || (key == "services") || (key == "system") || (key == "devices") ||
         (key == "class") || (key == "bus") || (key == "filesystems") || (key == "dma") ||
         (key == "start");
}

bool isProgramName(std::string_view name) {
  return !name.empty() && (name != ".") && (name != "..") &&
         (name.find('/') == std::string_view::npos);
}

bool systemRight(std::string_view name, desktop::SystemRights &right) {
  if (name == "physical-memory") {
    right = desktop::SystemRights::kCreatePhysicalPageset;
    return true;
  }

  if (name == "contiguous-memory") {
    right = desktop::SystemRights::kCreateContiguousPageset;
    return true;
  }

  if (name == "scatter-memory") {
    right = desktop::SystemRights::kCreateScatterPageset;
    return true;
  }

  if (name == "interrupts") {
    right = desktop::SystemRights::kCreateInterrupt;
    return true;
  }

  if (name == "io-ports") {
    right = desktop::SystemRights::kGrantIoPorts;
    return true;
  }

  if (name == "seed-random") {
    right = desktop::SystemRights::kSeedRandom;
    return true;
  }

  if (name == "power") {
    right = desktop::SystemRights::kPowerOff;
    return true;
  }

  if (name == "read-log") {
    right = desktop::SystemRights::kReadLog;
    return true;
  }

  if (name == "processor-power") {
    right = desktop::SystemRights::kProcessorPower;
    return true;
  }

  if (name == "clock") {
    right = desktop::SystemRights::kSetClock;
    return true;
  }

  return false;
}
} // namespace

bool parseManifest(std::string_view text, Declaration &declaration, std::string &error) {
  boost::json::value document;

  // The parser throws on malformed JSON. Everything below checks this system's own structural
  // rules, which report errors rather than throwing.
  try {
    document = boost::json::parse(boost::json::string_view(text.data(), text.size()));
  } catch (const std::exception &thrown) {
    error = thrown.what();
    return false;
  }

  auto object = document.if_object();
  if (!object) {
    error = "a manifest is a JSON object";
    return false;
  }

  for (const auto &entry : *object) {
    if (!isKnownKey(entry.key())) {
      error = "unknown key \"" + std::string(entry.key()) + "\"";
      return false;
    }
  }

  // A caller may reuse its storage. Nothing from a previous document carries over, and a failed
  // parse never becomes a declaration since the Loader only adds successful results.
  declaration = Declaration();

  auto program = object->if_contains("program");
  if (!program || !program->is_string()) {
    error = "\"program\" is required and names a service program";
    return false;
  }

  declaration.program = program->get_string().c_str();
  if (!isProgramName(declaration.program)) {
    error = "\"program\" is not a single service name";
    return false;
  }

  auto services = object->if_contains("services");
  if (!services || !services->is_array()) {
    error = "\"services\" is required and is an array of names";
    return false;
  }

  for (const auto &name : services->get_array()) {
    if (!name.is_string()) {
      error = "\"services\" holds names, which are strings";
      return false;
    }

    declaration.services.emplace_back(name.get_string().c_str());
    if (declaration.services.back().empty()) {
      error = "a service name is empty";
      return false;
    }

    if (std::find(declaration.services.begin(), declaration.services.end() - 1,
                  declaration.services.back()) != declaration.services.end() - 1) {
      error = "service \"" + declaration.services.back() + "\" is repeated";
      return false;
    }
  }

  // A program declaring nothing cannot be requested, so the manifest is probably incomplete.
  if (declaration.services.empty()) {
    error = "\"services\" is empty";
    return false;
  }

  auto system = object->if_contains("system");
  if (system) {
    if (!system->is_array()) {
      error = "\"system\" is an array of rights";
      return false;
    }

    for (const auto &entry : system->get_array()) {
      if (!entry.is_string()) {
        error = "\"system\" holds right names, which are strings";
        return false;
      }

      auto name = std::string_view(entry.get_string().data(), entry.get_string().size());
      desktop::SystemRights right;
      if (!systemRight(name, right)) {
        error = "unknown system right \"" + std::string(name) + "\"";
        return false;
      }

      if (hasRights(declaration.system, right)) {
        error = "system right \"" + std::string(name) + "\" is repeated";
        return false;
      }

      declaration.system = declaration.system | right;
    }
  }

  auto devices = object->if_contains("devices");
  if (devices) {
    if (!devices->is_array()) {
      error = "\"devices\" is an array of device identifiers";
      return false;
    }

    for (const auto &entry : devices->get_array()) {
      if (!entry.is_string()) {
        error = "\"devices\" holds identifiers, which are strings";
        return false;
      }

      declaration.devices.emplace_back(entry.get_string().c_str());
      if (declaration.devices.back().empty()) {
        error = "a device identifier is empty";
        return false;
      }

      // Namespaced, so devicetree compatible strings and ACPI identifiers cannot collide. Checked
      // here rather than left to the matcher, since an unprefixed identifier matches nothing and
      // would silently never bind.
      if (declaration.devices.back().find(':') == std::string::npos) {
        error = "device identifier \"" + declaration.devices.back() + "\" names no namespace";
        return false;
      }

      if (std::find(declaration.devices.begin(), declaration.devices.end() - 1,
                    declaration.devices.back()) != declaration.devices.end() - 1) {
        error = "device \"" + declaration.devices.back() + "\" is repeated";
        return false;
      }
    }
  }

  auto filesystems = object->if_contains("filesystems");
  if (filesystems) {
    if (!filesystems->is_array()) {
      error = "\"filesystems\" is an array of format names";
      return false;
    }

    for (const auto &entry : filesystems->get_array()) {
      if (!entry.is_string()) {
        error = "\"filesystems\" holds format names, which are strings";
        return false;
      }

      declaration.filesystems.emplace_back(entry.get_string().c_str());
      if (declaration.filesystems.back().empty()) {
        error = "a format name is empty";
        return false;
      }

      if (std::find(declaration.filesystems.begin(), declaration.filesystems.end() - 1,
                    declaration.filesystems.back()) != declaration.filesystems.end() - 1) {
        error = "format \"" + declaration.filesystems.back() + "\" is repeated";
        return false;
      }
    }
  }

  auto deviceClass = object->if_contains("class");
  if (deviceClass) {
    if (!deviceClass->is_string()) {
      error = "\"class\" names a device class, which is a string";
      return false;
    }

    declaration.deviceClass = deviceClass->get_string().c_str();
    if (declaration.deviceClass.empty()) {
      error = "\"class\" is empty";
      return false;
    }
  }

  auto bus = object->if_contains("bus");
  if (bus) {
    if (!bus->is_bool()) {
      error = "\"bus\" says whether this drives a bus, which is true or false";
      return false;
    }

    declaration.bus = bus->get_bool();
  }

  auto dma = object->if_contains("dma");
  if (dma) {
    if (!dma->is_uint64() && !dma->is_int64()) {
      error = "\"dma\" is a byte count";
      return false;
    }

    uint64_t size = 0;
    if (dma->is_uint64()) {
      size = dma->get_uint64();
    } else {
      auto signedSize = dma->get_int64();
      if (signedSize < 0) {
        error = "\"dma\" is not negative";
        return false;
      }
      size = static_cast<uint64_t>(signedSize);
    }

    constexpr uint64_t kPageSize = 0x1000;
    if (size && ((size < kPageSize) || (size > Declaration::kMaximumDmaSize) ||
                 (size & (size - 1)) || (size % kPageSize))) {
      error = "\"dma\" is zero or a page-sized power of two no larger than 4 MB";
      return false;
    }

    declaration.dmaSize = static_cast<size_t>(size);
  }

  auto start = object->if_contains("start");
  if (start) {
    if (!start->is_string() ||
        ((start->get_string() != "demand") && (start->get_string() != "boot"))) {
      error = "\"start\" is \"demand\" or \"boot\"";
      return false;
    }

    declaration.startAtBoot = start->get_string() == "boot";
  }

  if (declaration.bus && declaration.devices.empty()) {
    error = "\"bus\" belongs to a driver, which is a program that declares devices";
    return false;
  }

  if (dma && declaration.devices.empty()) {
    error = "\"dma\" belongs to a driver, which is a program that declares devices";
    return false;
  }

  // The two go together. A program that claims devices without naming their class would bind
  // devices nothing can request, and a class without devices names something this program never
  // has.
  if (declaration.devices.empty() != declaration.deviceClass.empty()) {
    error = "\"devices\" and \"class\" are declared together or not at all";
    return false;
  }

  return true;
}

bool addDeclaration(Declaration declaration, std::vector<Declaration> &declarations,
                    std::string &error) {
  for (const auto &existing : declarations) {
    if (existing.program == declaration.program) {
      error = "program \"" + declaration.program + "\" is already declared";
      return false;
    }

    for (const auto &service : declaration.services) {
      if (std::find(existing.services.begin(), existing.services.end(), service) !=
          existing.services.end()) {
        error = "service \"" + service + "\" is already declared";
        return false;
      }
    }
  }

  declarations.push_back(std::move(declaration));
  return true;
}
} // namespace loader
