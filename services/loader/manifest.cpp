/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Service manifests
 *   Desktop Loader
 **********************************************************/
#include "manifest.h"

#include <algorithm>
#include <applications/types.h>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/value.hpp>
#include <filesystem/name.h>
#include <iterator>
#include <network/hosts.h>
#include <string>
#include <utility>

namespace desktop::loader {
namespace {

// The keys a manifest may use. Anything else is rejected by name, so the error identifies the key
// rather than leaving the author to discover it had no effect. `application`, `media`, `tunnel` and
// `linux` are known but not read here: parseApplication, parseMedia, parseTunnel and parseLinuxTool
// are their parsers, for the desktop's readers.
bool isKnownKey(std::string_view key) {
  return (key == "program") || (key == "services") || (key == "system") || (key == "devices") ||
         (key == "class") || (key == "bus") || (key == "filesystems") || (key == "dma") ||
         (key == "start") || (key == "uses") || (key == "priority") || (key == "presents") ||
         (key == "jit") || (key == "files") || (key == "application") || (key == "media") ||
         (key == "tunnel") || (key == "linux") || (key == "essential");
}

// The manifest's names for the priorities a service may be given.
bool processPriority(std::string_view name, desktop::ProcessPriority &priority) {
  constexpr std::pair<std::string_view, desktop::ProcessPriority> kNames[] = {
      {"idle", desktop::ProcessPriority::kIdle},
      {"low", desktop::ProcessPriority::kLow},
      {"normal", desktop::ProcessPriority::kNormal},
      {"above-normal", desktop::ProcessPriority::kAboveNormal},
      {"high", desktop::ProcessPriority::kHigh},
  };

  for (const auto &[spelled, value] : kNames) {
    if (name == spelled) {
      priority = value;
      return true;
    }
  }

  return false;
}

bool isProgramName(std::string_view name) {
  return !name.empty() && (name != ".") && (name != "..") &&
         (name.find('/') == std::string_view::npos);
}

bool isBaseline(std::string_view service) {
  return std::find(std::begin(kBaseline), std::end(kBaseline), service) != std::end(kBaseline);
}

// One `uses` entry, split into the service name (or a wildcard's prefix, including its final dot)
// and the scope after the first colon.
struct Use {
  std::string_view name;
  std::string_view scope;
  bool scoped = false;
  bool wildcard = false;
};

Use splitUse(std::string_view entry) {
  Use use;
  auto colon = entry.find(':');
  use.name = entry.substr(0, colon);
  if (colon != std::string_view::npos) {
    use.scoped = true;
    use.scope = entry.substr(colon + 1);
  }

  if (use.name.ends_with(".*")) {
    use.wildcard = true;
    use.name.remove_suffix(1);
  }
  return use;
}

// Whether `entry` is a `uses` entry, with `error` saying why not. Checked when parsing, so grants()
// can assume every entry is well formed. A restriction names the baseline services it keeps, so
// `restriction` allows them.
bool checkUse(std::string_view entry, std::string &error, bool restriction = false) {
  auto use = splitUse(entry);
  auto quoted = "\"" + std::string(entry) + "\"";
  if (use.name.empty() || (use.wildcard && (use.name == "."))) {
    error = "use " + quoted + " names no service";
    return false;
  }

  if (use.name.find('*') != std::string_view::npos) {
    error = "use " + quoted + " has a wildcard that is not a whole last name component";
    return false;
  }

  if (use.scoped && (use.scope.empty() || (use.scope.find(':') != std::string_view::npos))) {
    error = "use " + quoted + " has an empty scope or more than one";
    return false;
  }

  // A scope's parts are what holdsScope compares, so none may be empty.
  if (use.scoped && (use.scope.starts_with('/') || use.scope.ends_with('/') ||
                     (use.scope.find("//") != std::string_view::npos))) {
    error = "use " + quoted + " has a scope with an empty part";
    return false;
  }

  // A wildcard reaches services discovered from other manifests, whose providers cannot know what
  // a scope written here would mean.
  if (use.wildcard && use.scoped) {
    error = "use " + quoted + " is a wildcard with a scope";
    return false;
  }

  // Every program has these, so declaring one would suggest a program without it could exist.
  if (!restriction && !use.wildcard && !use.scoped && isBaseline(use.name)) {
    error = "use " + quoted + " is granted to every program";
    return false;
  }

  return true;
}

bool systemRight(std::string_view name, desktop::SystemRights &right) {
  if (name == "physical-memory") {
    right = desktop::SystemRights::kCreatePhysicalPageset;
    return true;
  }

  if (name == "interrupts") {
    right = desktop::SystemRights::kCreateInterrupt;
    return true;
  }

  if (name == "devices") {
    right = desktop::SystemRights::kCreateDevice;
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

  if (name == "boot-variables") {
    right = desktop::SystemRights::kBootVariables;
    return true;
  }

  if (name == "vms") {
    right = desktop::SystemRights::kVms;
    return true;
  }

  if (name == "rank-processes") {
    right = desktop::SystemRights::kRankProcesses;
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
    error = "\"program\" is required and names the program";
    return false;
  }

  declaration.program = program->get_string().c_str();
  if (!isProgramName(declaration.program)) {
    error = "\"program\" is not a single program name";
    return false;
  }

  // Optional: an application provides nothing and declares only what it uses.
  auto services = object->if_contains("services");
  if (services) {
    if (!services->is_array()) {
      error = "\"services\" is an array of names";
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

      // The two characters `uses` gives meaning to.
      if (declaration.services.back().find_first_of(":*") != std::string::npos) {
        error = "service \"" + declaration.services.back() + "\" contains ':' or '*'";
        return false;
      }

      if (std::find(declaration.services.begin(), declaration.services.end() - 1,
                    declaration.services.back()) != declaration.services.end() - 1) {
        error = "service \"" + declaration.services.back() + "\" is repeated";
        return false;
      }
    }

    // A program declaring the key but no names cannot be requested, so the manifest is probably
    // incomplete. One without the key is an application.
    if (declaration.services.empty()) {
      error = "\"services\" is empty";
      return false;
    }
  }

  auto uses = object->if_contains("uses");
  if (uses) {
    if (!uses->is_array()) {
      error = "\"uses\" is an array of service names";
      return false;
    }

    for (const auto &entry : uses->get_array()) {
      if (!entry.is_string()) {
        error = "\"uses\" holds service names, which are strings";
        return false;
      }

      declaration.uses.emplace_back(entry.get_string().c_str());
      if (!checkUse(declaration.uses.back(), error)) {
        return false;
      }

      if (std::find(declaration.uses.begin(), declaration.uses.end() - 1,
                    declaration.uses.back()) != declaration.uses.end() - 1) {
        error = "use \"" + declaration.uses.back() + "\" is repeated";
        return false;
      }
    }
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

  auto presents = object->if_contains("presents");
  if (presents) {
    if (!presents->is_array()) {
      error = "\"presents\" is an array of device classes";
      return false;
    }

    for (const auto &entry : presents->get_array()) {
      if (!entry.is_string()) {
        error = "\"presents\" holds device classes, which are strings";
        return false;
      }

      declaration.presents.emplace_back(entry.get_string().c_str());
      if (declaration.presents.back().empty()) {
        error = "a presented class is empty";
        return false;
      }

      if ((declaration.presents.back() == declaration.deviceClass) ||
          (std::find(declaration.presents.begin(), declaration.presents.end() - 1,
                     declaration.presents.back()) != declaration.presents.end() - 1)) {
        error = "class \"" + declaration.presents.back() + "\" is repeated";
        return false;
      }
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

  auto essential = object->if_contains("essential");
  if (essential) {
    if (!essential->is_bool()) {
      error = "\"essential\" says whether the machine restarts when this ends, which is true or "
              "false";
      return false;
    }

    declaration.essential = essential->get_bool();
  }

  auto priority = object->if_contains("priority");
  if (priority) {
    if (!priority->is_string() || !processPriority(std::string_view(priority->get_string().data(),
                                                                    priority->get_string().size()),
                                                   declaration.priority)) {
      error = "\"priority\" is \"idle\", \"low\", \"normal\", \"above-normal\" or \"high\"";
      return false;
    }
  }

  auto jit = object->if_contains("jit");
  if (jit) {
    if (!jit->is_bool()) {
      error = "\"jit\" says whether this makes executable memory, which is true or false";
      return false;
    }

    declaration.jit = jit->get_bool();
  }

  // "all", or an object naming each path it sees and whether it may write there.
  auto files = object->if_contains("files");
  if (files) {
    if (files->is_string() && (files->get_string() == "all")) {
      declaration.allFiles = true;
    } else if (const auto *grants = files->if_object()) {
      for (const auto &grant : *grants) {
        const auto *access = grant.value().if_string();
        if (!access || ((*access != "read") && (*access != "write"))) {
          error = "file grant \"" + std::string(grant.key()) + "\" is \"read\" or \"write\"";
          return false;
        }
        declaration.files.push_back({std::string(grant.key()), *access == "write"});
      }
      if (!filesystem::view::checkGrants(declaration.files, error)) {
        return false;
      }
    } else {
      error = "\"files\" is \"all\" or an object of paths, each \"read\" or \"write\"";
      return false;
    }
  }

  // What a program may be given or started for belongs to a program the Loader starts as a service.
  // An application is started by name, with no system rights and nothing routed to it.
  if (declaration.services.empty()) {
    for (const char *key : {"system", "devices", "class", "presents", "bus", "filesystems", "dma",
                            "start", "priority", "essential"}) {
      if (object->contains(key)) {
        error = "\"" + std::string(key) + "\" belongs to a program that declares services";
        return false;
      }
    }
  }

  // The names the Device Manager's and the namespace's wildcard grants reach. Both open the first
  // service of each manifest they recognize.
  if (!declaration.devices.empty() && !declaration.services.front().starts_with("driver.")) {
    error = "a driver's first service is named driver.<name>";
    return false;
  }

  if (!declaration.filesystems.empty() &&
      !declaration.services.front().starts_with("filesystem.")) {
    error = "a file system's first service is named filesystem.<name>";
    return false;
  }

  if (declaration.bus && declaration.devices.empty()) {
    error = "\"bus\" belongs to a driver, which is a program that declares devices";
    return false;
  }

  if (presents && declaration.devices.empty()) {
    error = "\"presents\" belongs to a driver, which is a program that declares devices";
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
    // Program names are file names, which match ignoring case.
    if (desktop::filesystem::sameName(existing.program, declaration.program)) {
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

namespace {
bool grantsFrom(const std::vector<std::string> &uses, bool baseline, std::string_view service,
                std::vector<std::string> &scopes) {
  scopes.clear();
  auto granted = baseline && isBaseline(service);
  for (const auto &entry : uses) {
    auto use = splitUse(entry);
    if (use.wildcard) {
      granted = granted || ((service.size() > use.name.size()) && service.starts_with(use.name));
      continue;
    }

    if (use.name != service) {
      continue;
    }

    granted = true;
    if (use.scoped) {
      scopes.emplace_back(use.scope);
    }
  }

  return granted;
}

// Adds `entry` to `uses` unless it is there already.
void addUse(std::vector<std::string> &uses, std::string_view entry) {
  if (std::find(uses.begin(), uses.end(), entry) == uses.end()) {
    uses.emplace_back(entry);
  }
}

// What of `entry` `permissions` allows, added to `uses`: the entry itself if it allows all of it,
// and otherwise opening the service without the entry's scope, if it allows that.
void addCovered(const Permissions &permissions, std::string_view entry,
                std::vector<std::string> &uses) {
  if (covers(permissions, entry)) {
    addUse(uses, entry);
    return;
  }

  auto use = splitUse(entry);
  if (use.scoped && covers(permissions, use.name)) {
    addUse(uses, use.name);
  }
}

// The lower of two memory ceilings, where zero is none.
uint64_t lowerCeiling(uint64_t first, uint64_t second) {
  if (!first || !second) {
    return first ? first : second;
  }
  return std::min(first, second);
}
} // namespace

bool grants(const std::vector<std::string> &uses, std::string_view service,
            std::vector<std::string> &scopes) {
  return grantsFrom(uses, true, service, scopes);
}

Permissions fullAccess() {
  Permissions all;
  all.jit = true;
  all.full = true;
  return all;
}

Declaration approved(Declaration declaration, const Approval &approval) {
  std::erase_if(declaration.uses, [&](const std::string &entry) {
    return (bundleUse(entry) == BundleUse::kAsked) &&
           (std::ranges::find(approval.uses, entry) == approval.uses.end());
  });
  std::erase_if(declaration.files, [&](filesystem::FileGrant &folder) {
    auto found = std::ranges::find_if(approval.files, [&](const filesystem::FileGrant &approved) {
      return approved.path == folder.path;
    });
    if (found == approval.files.end()) {
      return true;
    }
    folder.write = folder.write && found->write;
    return false;
  });
  return declaration;
}

Permissions permissionsOf(const Declaration &declaration) {
  return {declaration.uses, false, declaration.jit};
}

bool allows(const Permissions &permissions, std::string_view service,
            std::vector<std::string> &scopes) {
  if (permissions.full) {
    static const std::vector<std::string> person(std::begin(kFullAccess), std::end(kFullAccess));
    return grantsFrom(person, false, service, scopes);
  }
  return grantsFrom(permissions.uses, !permissions.restricted, service, scopes);
}

bool covers(const Permissions &permissions, std::string_view entry) {
  auto use = splitUse(entry);
  if (use.wildcard) {
    // Every wildcard reaches the system's own services, as the Device Manager's driver.* does, so
    // the person's authority covers none.
    if (permissions.full) {
      return false;
    }
    // Only a wildcard reaches every name under a prefix, so only a wildcard as wide covers one.
    for (const auto &held : permissions.uses) {
      auto own = splitUse(held);
      if (own.wildcard && use.name.starts_with(own.name)) {
        return true;
      }
    }
    return false;
  }

  std::vector<std::string> scopes;
  if (!allows(permissions, use.name, scopes)) {
    return false;
  }
  return !use.scoped || std::ranges::any_of(scopes, [&](const std::string &held) {
    return holdsScope(held, use.scope);
  });
}

Permissions intersect(const Permissions &first, const Permissions &second) {
  // Full access is about services: the other set keeps what of its entries full access covers,
  // and executable memory if it has it. What each sees of the files, and its memory, is narrowed
  // either way.
  if (first.full || second.full) {
    auto both = first.full ? second : first;
    if (!both.full) {
      std::erase_if(both.uses,
                    [](const std::string &entry) { return !covers(fullAccess(), entry); });
    }
    both.files = filesystem::view::intersect(first.files, second.files);
    both.memory = lowerCeiling(first.memory, second.memory);
    return both;
  }

  Permissions both;
  both.restricted = first.restricted || second.restricted;
  both.jit = first.jit && second.jit;
  both.files = filesystem::view::intersect(first.files, second.files);
  both.memory = lowerCeiling(first.memory, second.memory);
  for (const auto &entry : first.uses) {
    addCovered(second, entry, both.uses);
  }
  for (const auto &entry : second.uses) {
    addCovered(first, entry, both.uses);
  }

  // A restricted set grants a baseline service only by name, so one that both grant implicitly, or
  // one implicitly and the other by name, is named.
  if (both.restricted) {
    for (auto service : kBaseline) {
      if (covers(first, service) && covers(second, service)) {
        addUse(both.uses, service);
      }
    }
  }
  return both;
}

bool checkRestriction(const Permissions &requested, std::string &error) {
  auto uses = requested.uses;
  uses.insert(uses.end(), requested.optional.begin(), requested.optional.end());
  for (size_t index = 0; index < uses.size(); ++index) {
    if (!checkUse(uses[index], error, true)) {
      return false;
    }
    if (std::find(uses.begin(), uses.begin() + static_cast<ptrdiff_t>(index), uses[index]) !=
        uses.begin() + static_cast<ptrdiff_t>(index)) {
      error = "use \"" + uses[index] + "\" is repeated";
      return false;
    }
  }
  return true;
}

bool narrow(const Permissions &declared, const Permissions *requested, const Permissions *ceiling,
            Permissions &result, std::string &error) {
  // A program without a declaration has its launcher's authority, whatever that is, and the
  // person's without a launcher; any other has what of its declaration its launcher's covers.
  auto bound = declared;
  if (ceiling && declared.full) {
    bound = *ceiling;
    bound.files = filesystem::view::intersect(declared.files, ceiling->files);
    bound.memory = lowerCeiling(declared.memory, ceiling->memory);
  } else if (ceiling) {
    bound = intersect(declared, *ceiling);
  }
  if (!requested) {
    result = std::move(bound);
    return true;
  }

  if (!checkRestriction(*requested, error)) {
    return false;
  }

  // A request's `temporary` names a private /tmp to make inside the launcher's; see
  // services/files.md#private-tmp.
  auto files = requested->files;
  auto temporary = std::move(files.temporary);
  files.temporary.clear();
  if (!files.full && !filesystem::view::checkGrants(files.grants, error)) {
    return false;
  }
  if (!temporary.empty() && !filesystem::view::checkTemporary(temporary)) {
    error = "\"" + temporary + "\" cannot name a private /tmp";
    return false;
  }

  if (requested->bounds) {
    auto limit = *requested;
    limit.restricted = true;
    limit.bounds = false;
    limit.files = std::move(files);
    limit.uses.insert(limit.uses.end(), limit.optional.begin(), limit.optional.end());
    limit.optional.clear();
    result = intersect(bound, limit);
    if (!temporary.empty()) {
      result.files = filesystem::view::withTemporary(std::move(result.files), temporary);
    }
    return true;
  }

  for (const auto &entry : requested->uses) {
    if (!covers(bound, entry)) {
      error = "use \"" + entry + "\" is more than " +
              (ceiling ? "the program and its launcher both have" : "the program declares");
      return false;
    }
  }

  if (requested->jit && !bound.jit) {
    error = ceiling ? "jit is more than the program and its launcher both have"
                    : "jit is more than the program declares";
    return false;
  }

  if (!files.full && !filesystem::view::within(files, bound.files)) {
    error = "its files are more than its launcher sees";
    return false;
  }

  result = *requested;
  result.restricted = true;
  result.memory = lowerCeiling(requested->memory, bound.memory);
  result.optional.clear();
  for (const auto &entry : requested->optional) {
    if (covers(bound, entry)) {
      result.uses.push_back(entry);
    }
  }
  if (files.full) {
    result.files = bound.files;
  } else {
    result.files = filesystem::view::canonical(std::move(files));
    result.files.temporary = bound.files.temporary;
  }
  if (!temporary.empty()) {
    result.files = filesystem::view::withTemporary(std::move(result.files), temporary);
  }
  return true;
}

Permissions authorityOf(const Permissions &permissions, const Permissions *ceiling) {
  std::vector<std::string> scopes;
  if (!permissions.full && allows(permissions, "loader", scopes) &&
      (std::find(scopes.begin(), scopes.end(), kDelegateScope) != scopes.end())) {
    return ceiling ? *ceiling : fullAccess();
  }
  return permissions;
}

std::string dataDirectory(std::string_view program) {
  return "/User/State/" + std::string(program);
}

bool opensWindows(const Permissions &declared) {
  return !declared.full && std::ranges::any_of(declared.uses, [](const std::string &entry) {
    return splitUse(entry).name == "windows" && entry != "windows:automate";
  });
}

bool installedBundle(std::string_view bundle) {
  return filesystem::view::checkPath(bundle) &&
         (filesystem::view::components(bundle).size() ==
          filesystem::view::components(kInstalledBundles).size() + 1) &&
         filesystem::view::holds(kInstalledBundles, bundle);
}

bool installedProgram(std::string_view program) {
  auto slash = program.rfind('/');
  if (slash == std::string_view::npos) {
    return false;
  }
  auto bundle = program.substr(0, slash);
  return installedBundle(bundle) && filesystem::view::checkPath(program) &&
         filesystem::sameName(program.substr(slash + 1), bundle.substr(bundle.rfind('/') + 1));
}

filesystem::FileView openedView(const Declaration *declaration, std::string_view program,
                                std::string_view bundle, bool application) {
  filesystem::FileView view;
  if (!declaration || declaration->allFiles || !application) {
    return view;
  }

  view.full = false;
  view.grants = {{"/Desktop", false},       {"/etc", false},        {"/dev", true},
                 {"/User/Settings", false}, {"/User/Fonts", false}, {dataDirectory(program), true}};
  if (!bundle.empty()) {
    view.grants.push_back({std::string(bundle), false});
  }
  view = filesystem::view::widen(std::move(view), declaration->files);

  // Named for the program, so each program opened sees its own, and kept within a name's length.
  auto temporary = "app-" + std::string(program);
  temporary.resize(std::min<size_t>(temporary.size(), 64));
  return filesystem::view::withTemporary(std::move(view), temporary);
}

// What the scope of `sockets` that names one socket in /dev starts with: `sockets:dev/<name>`.
constexpr std::string_view kSocketScope = "dev/";

BundleUse bundleUse(std::string_view entry) {
  // Everything a bundle may use, and nothing else, so that a service or scope added to the system
  // is the system's until it is added here.
  static constexpr std::pair<std::string_view, BundleUse> kUses[] = {
      // Within the application: its windows, its sound and loopback within its own sandbox.
      {"windows", BundleUse::kGiven},
      // An item of its own on the bar, which shows the application's name and its own icon, and
      // which the person can hide (library/bar/README.md#items-of-applications).
      {"windows:bar", BundleUse::kGiven},
      {"audio", BundleUse::kGiven},
      {"network", BundleUse::kGiven},
      // Reading what the computer is doing: its programs, memory, devices and free space.
      {"stats", BundleUse::kGiven},
      // Asking at the moment of use: Open shows the file dialogs, in which choosing a file is the
      // consent, and opens other applications only with what they were approved; the key agent
      // asks below.
      {"open", BundleUse::kGiven},
      {"keys", BundleUse::kGiven},
      // Launch entries an application keeps for itself, which only ever open it, so they give
      // nothing it did not have (services/open.md#kept-entries).
      {"open:entries", BundleUse::kGiven},
      // Keeping the machine awake, or the screen while it shows a window. Every hold is listed by
      // the battery command and on the bar's battery, by the program's name and its reason
      // (services/power.md#holding-the-machine-awake).
      {"power.hold", BundleUse::kGiven},
      // Drawing on a GPU is the one device access a bundle has as declared: `devices:gpu` opens a
      // `gpu` device, which cannot set modes, blank the screen or present on it, and whose driver
      // keeps
      // each client to its own memory and its share of contexts and stops serving a program whose
      // work keeps hanging it (drivers/gpu.md#client-isolation).
      {"devices:gpu", BundleUse::kGiven},
      // Hearing a phone nearby that offers a passkey: the bluetooth service gives only the hybrid
      // transport's advertisements, whose data only the program that made the phone's QR code can
      // read, and nothing to pair, connect or turn on (drivers/bluetooth.md#passkeys-from-a-phone).
      {"bluetooth.passkeys", BundleUse::kGiven},
      // Beyond the application and the computer's own programs.
      {"network:internet", BundleUse::kAsked},
      {"network:local", BundleUse::kAsked},
      {"wireless", BundleUse::kAsked},
      // Carrying other programs' traffic, as a VPN client does (services/network.md#tunnels).
      {kTunnelUse, BundleUse::kAsked},
      // The person's input devices, such as game controllers and security keys, by their `hid`
      // names: what is typed and pointed at is withheld whatever is approved
      // (drivers/i2c.md#programs).
      {"devices:hid", BundleUse::kAsked},
      // The computer's cameras, which the bar names a program for as long as it uses one
      // (drivers/camera.md#on-the-bar).
      {"camera", BundleUse::kAsked},
      // Its microphones, which the bar names a program for alike. Muting them is
      // `microphone.control`, the system's own (services/microphones.md#who-may-record).
      {"microphone", BundleUse::kAsked},
      // Showing a toast over whatever the person is doing, and over the lock screen, for what
      // cannot wait (services/status.md#who-may-interrupt).
      {kInterruptUse, BundleUse::kAsked},
      // Docker's engine in Linux, whose containers reach what Linux may and the folders shared
      // with it, each of which the person is asked about first (services/vms.md#docker).
      {"vms.docker", BundleUse::kAsked},
      // Guests the application runs itself, which reach only what it does
      // (services/vms.md#other-monitors).
      {"vms.guests", BundleUse::kAsked},
  };
  for (const auto &[known, use] : kUses) {
    if (entry == known) {
      return use;
    }
  }

  // The key sheet asks the first time an application uses one of the person's SSH keys or
  // passwords, so it is not asked before, and an application's secrets and keys are its own.
  // Changing what is kept is the system's (services/keys.md#scopes).
  auto use = splitUse(entry);
  if ((use.name == "keys") && use.scoped && !use.wildcard &&
      (holdsScope("ssh", use.scope) || holdsScope("password", use.scope) ||
       holdsScope("secret", use.scope) || (use.scope == "own"))) {
    return BundleUse::kGiven;
  }

  // One host of the internet, or the names under a domain (services/network.md#hosts).
  if (entry.starts_with(network::kHostUse) &&
      network::isHost(entry.substr(network::kHostUse.size()))) {
    return BundleUse::kAsked;
  }

  // An application's own socket in /dev, which checkBundleDeclaration checks is its own: what
  // connects there has the person's authority or was given the socket by name
  // (services/local-sockets.md#application-sockets).
  if ((use.name == "sockets") && use.scope.starts_with(kSocketScope)) {
    return BundleUse::kGiven;
  }
  return BundleUse::kRefused;
}

bool checkBundleDeclaration(const Declaration &declaration, std::string_view bundle,
                            std::string &error) {
  if (!desktop::filesystem::sameName(declaration.program, bundle)) {
    error = "\"program\" is \"" + declaration.program + "\" in the bundle " + std::string(bundle);
    return false;
  }

  // The rest of a provider's keys need services, so refusing services refuses them too.
  if (!declaration.services.empty()) {
    error = "a bundle provides no services";
    return false;
  }

  for (const auto &entry : declaration.uses) {
    if (bundleUse(entry) == BundleUse::kRefused) {
      error = "use \"" + entry + "\" is granted only by the system's manifests";
      return false;
    }

    auto use = splitUse(entry);
    if ((use.name == "sockets") &&
        !desktop::filesystem::sameName(use.scope.substr(kSocketScope.size()), bundle)) {
      error = "use \"" + entry + "\" names a socket that is not the bundle's own";
      return false;
    }
  }

  // Whatever a bundle may write, the settings and the bundles themselves stay read-only in every
  // view but the whole namespace's (services/files.md#file-views), which a bundle cannot ask for.
  if (declaration.allFiles) {
    error = "\"files\": \"all\" is granted only by the system's manifests";
    return false;
  }

  // Nor may it ask for a folder a Choose Folder dialog refuses (services/open.md#chosen-folders).
  for (const auto &folder : declaration.files) {
    if (filesystem::view::withheld(folder.path)) {
      error =
          "\"files\" names " + folder.path +
          (filesystem::view::same(folder.path, "/Volumes") ? ", which holds every volume attached"
                                                           : ", which holds applications' data");
      return false;
    }
  }

  return true;
}
namespace {

// Text a manifest gives the desktop: not empty unless `empty` allows it, within `limit` bytes, and
// with no control characters, which no row or argument has a use for and a NUL would end early.
bool checkText(const boost::json::value &value, size_t limit, bool empty, std::string_view what,
               std::string &into, std::string &error) {
  if (!value.is_string()) {
    error = std::string(what) + " is a string";
    return false;
  }

  const auto &text = value.get_string();
  if (!empty && text.empty()) {
    error = std::string(what) + " is empty";
    return false;
  }

  if (text.size() > limit) {
    error = std::string(what) + " is longer than " + std::to_string(limit) + " bytes";
    return false;
  }

  for (auto character : text) {
    auto byte = static_cast<unsigned char>(character);
    if ((byte < 0x20) || (byte == 0x7f)) {
      error = std::string(what) + " contains a control character";
      return false;
    }
  }

  into.assign(text.data(), text.size());
  return true;
}

// An array of strings, each checked as checkText does, of at most `count` entries.
bool checkTexts(const boost::json::value &value, size_t count, size_t limit, bool empty,
                std::string_view what, std::vector<std::string> &into, std::string &error) {
  if (!value.is_array()) {
    error = std::string(what) + " is an array of strings";
    return false;
  }

  if (value.get_array().size() > count) {
    error = std::string(what) + " has more than " + std::to_string(count) + " entries";
    return false;
  }

  for (const auto &entry : value.get_array()) {
    if (!checkText(entry, limit, empty, what, into.emplace_back(), error)) {
      return false;
    }
  }
  return true;
}

// An icon is named as the icon sets name them: lower-case letters, digits and hyphens.
bool isIconName(std::string_view name) {
  return std::all_of(name.begin(), name.end(), [](char character) {
    return ((character >= 'a') && (character <= 'z')) ||
           ((character >= '0') && (character <= '9')) || (character == '-');
  });
}

// Whether `extension` is written as `related` names one: lower-case letters and digits, without
// the dot, at most Opens::kMaximumExtension of them.
bool isExtension(std::string_view extension) {
  return !extension.empty() && (extension.size() <= Opens::kMaximumExtension) &&
         std::ranges::all_of(extension, [](char character) {
           return ((character >= 'a') && (character <= 'z')) ||
                  ((character >= '0') && (character <= '9'));
         });
}

// The types and schemes a handler opens and the extensions of files related to them, each named
// once.
bool parseOpens(const boost::json::value &value, Opens &opens, std::string &error) {
  auto object = value.if_object();
  if (!object || object->empty()) {
    error = "\"opens\" is an object naming types or schemes";
    return false;
  }
  for (const auto &member : *object) {
    if ((member.key() != "types") && (member.key() != "schemes") && (member.key() != "related")) {
      error = "unknown opens key \"" + std::string(member.key()) + "\"";
      return false;
    }
  }

  auto list = [&](const char *key, size_t count, bool (*valid)(std::string_view), const char *what,
                  std::vector<std::string> &into) {
    auto given = object->if_contains(key);
    if (!given) {
      return true;
    }
    if (!given->is_array() || given->get_array().empty()) {
      error = std::string("\"") + key + "\" is a non-empty array";
      return false;
    }
    if (!checkTexts(*given, count, 127, false, what, into, error)) {
      return false;
    }
    for (size_t index = 0; index < into.size(); ++index) {
      if (!valid(into[index])) {
        error = std::string(what) + " \"" + into[index] + "\" is not written as one is";
        return false;
      }
      if (std::find(into.begin(), into.begin() + static_cast<ptrdiff_t>(index), into[index]) !=
          into.begin() + static_cast<ptrdiff_t>(index)) {
        error = std::string(what) + " \"" + into[index] + "\" is repeated";
        return false;
      }
    }
    return true;
  };
  return list("types", Opens::kMaximumTypes, applications::isTypeName, "a media type",
              opens.types) &&
         list("schemes", Opens::kMaximumSchemes, applications::isScheme, "a URL scheme",
              opens.schemes) &&
         list("related", Opens::kMaximumRelated, isExtension, "an extension", opens.related);
}

bool parseLaunchEntry(const boost::json::value &value, LaunchEntry &entry, std::string &error) {
  auto object = value.if_object();
  if (!object) {
    error = "a launch entry is an object";
    return false;
  }

  for (const auto &member : *object) {
    auto key = member.key();
    if ((key != "name") && (key != "arguments") && (key != "keywords") && (key != "icon")) {
      error = "unknown launch entry key \"" + std::string(key) + "\"";
      return false;
    }
  }

  auto name = object->if_contains("name");
  if (!name) {
    error = "a launch entry's \"name\" is required";
    return false;
  }
  if (!checkText(*name, LaunchEntry::kMaximumName, false, "a launch entry's \"name\"", entry.name,
                 error)) {
    return false;
  }

  // An argument may be empty, as one on a command line may.
  if (auto arguments = object->if_contains("arguments");
      arguments &&
      !checkTexts(*arguments, LaunchEntry::kMaximumArguments, LaunchEntry::kMaximumArgument, true,
                  "\"arguments\"", entry.arguments, error)) {
    return false;
  }

  if (auto keywords = object->if_contains("keywords");
      keywords &&
      !checkTexts(*keywords, LaunchEntry::kMaximumKeywords, LaunchEntry::kMaximumKeyword, false,
                  "\"keywords\"", entry.keywords, error)) {
    return false;
  }

  if (auto icon = object->if_contains("icon"); icon) {
    if (!checkText(*icon, LaunchEntry::kMaximumIcon, false, "\"icon\"", entry.icon, error)) {
      return false;
    }
    if (!isIconName(entry.icon)) {
      error = "icon \"" + entry.icon + "\" is not lower-case letters, digits and hyphens";
      return false;
    }
  }

  return true;
}

// parseApplication, leaving in `application` what it read before any failure.
bool readApplication(std::string_view text, Application &application, std::string &error) {
  boost::json::value document;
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

  auto section = object->if_contains("application");
  if (!section) {
    return true;
  }

  auto members = section->if_object();
  if (!members) {
    error = "\"application\" is an object";
    return false;
  }

  for (const auto &member : *members) {
    if ((member.key() != "name") && (member.key() != "launch") && (member.key() != "reasons") &&
        (member.key() != "opens") && (member.key() != "instances")) {
      error = "unknown application key \"" + std::string(member.key()) + "\"";
      return false;
    }
  }

  // A section that declares nothing is probably incomplete, as an empty "services" is.
  auto name = members->if_contains("name");
  auto launch = members->if_contains("launch");
  auto reasons = members->if_contains("reasons");
  auto opens = members->if_contains("opens");
  auto instances = members->if_contains("instances");
  if (!name && !launch && !reasons && !opens && !instances) {
    error = "\"application\" declares nothing";
    return false;
  }

  if (name &&
      !checkText(*name, LaunchEntry::kMaximumName, false, "\"name\"", application.name, error)) {
    return false;
  }

  if (instances) {
    auto policy = instances->if_string();
    if (!policy || ((*policy != "single") && (*policy != "multiple"))) {
      error = "\"instances\" is \"single\" or \"multiple\"";
      return false;
    }
    application.single = (*policy == "single");
  }

  if (opens && !parseOpens(*opens, application.opens, error)) {
    return false;
  }

  if (reasons) {
    auto given = reasons->if_object();
    if (!given || given->empty() || (given->size() > Application::kMaximumReasons)) {
      error = "\"reasons\" is an object of at most " +
              std::to_string(Application::kMaximumReasons) + " reasons";
      return false;
    }
    for (const auto &reason : *given) {
      std::string key(reason.key());
      std::string text;
      if (key.empty() || (key.size() > Application::kMaximumReasonKey)) {
        error = "a reason's key is empty or longer than " +
                std::to_string(Application::kMaximumReasonKey) + " bytes";
        return false;
      }
      if (!checkText(reason.value(), Application::kMaximumReason, false, "a reason", text, error)) {
        return false;
      }
      application.reasons.emplace_back(std::move(key), std::move(text));
    }
  }

  if (!launch) {
    return true;
  }

  if (!launch->is_array() || launch->get_array().empty()) {
    error = "\"launch\" is a non-empty array of entries";
    return false;
  }

  if (launch->get_array().size() > LaunchEntry::kMaximumEntries) {
    error = "\"launch\" has more than " + std::to_string(LaunchEntry::kMaximumEntries) + " entries";
    return false;
  }

  for (const auto &value : launch->get_array()) {
    auto &entry = application.launch.emplace_back();
    if (!parseLaunchEntry(value, entry, error)) {
      return false;
    }

    // Two rows with one name could not be told apart.
    for (size_t index = 0; index + 1 < application.launch.size(); ++index) {
      if (application.launch[index].name == entry.name) {
        error = "launch entry \"" + entry.name + "\" is repeated";
        return false;
      }
    }
  }

  return true;
}

} // namespace

bool parseApplication(std::string_view text, Application &application, std::string &error) {
  application = Application();
  if (readApplication(text, application, error)) {
    return true;
  }
  application = Application();
  return false;
}

bool parseMedia(std::string_view text, Media &media, std::string &error) {
  media = Media();

  boost::json::value document;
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

  auto section = object->if_contains("media");
  if (!section) {
    return true;
  }

  auto members = section->if_object();
  if (!members) {
    error = "\"media\" is an object";
    return false;
  }

  for (const auto &member : *members) {
    auto key = std::string(member.key());
    if ((key != "reads") && (key != "decodes")) {
      error = "unknown media key \"" + key + "\"";
      return false;
    }
    auto names = member.value().if_array();
    if (!names) {
      error = "media \"" + key + "\" is a list of names";
      return false;
    }
    if (names->size() > Media::kMaximumClaims) {
      error = "media \"" + key + "\" names more than " + std::to_string(Media::kMaximumClaims);
      return false;
    }
    auto &into = key == "reads" ? media.reads : media.decodes;
    for (const auto &value : *names) {
      auto name = value.if_string();
      if (!name || name->empty() || name->size() > Media::kMaximumName) {
        error = "media \"" + key + "\" holds a name that is not text of 1 to " +
                std::to_string(Media::kMaximumName) + " bytes";
        return false;
      }
      std::string named(name->data(), name->size());
      if (std::ranges::find(into, named) != into.end()) {
        error = "media \"" + key + "\" names \"" + named + "\" twice";
        return false;
      }
      into.push_back(std::move(named));
    }
  }
  return true;
}

bool parseTunnel(std::string_view text, Tunnel &tunnel, std::string &error) {
  tunnel = Tunnel();

  boost::json::value document;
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

  auto section = object->if_contains("tunnel");
  if (!section) {
    return true;
  }

  auto members = section->if_object();
  if (!members) {
    error = "\"tunnel\" is an object";
    return false;
  }

  for (const auto &member : *members) {
    if (member.key() != "arguments") {
      error = "unknown tunnel key \"" + std::string(member.key()) + "\"";
      return false;
    }
    if (!checkTexts(member.value(), LaunchEntry::kMaximumArguments, LaunchEntry::kMaximumArgument,
                    true, "tunnel \"arguments\"", tunnel.arguments, error)) {
      return false;
    }
  }
  tunnel.provided = true;
  return true;
}

bool parseLinuxTool(std::string_view text, LinuxTool &tool, std::string &error) {
  tool = LinuxTool();

  boost::json::value document;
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

  auto section = object->if_contains("linux");
  if (!section) {
    return true;
  }

  auto members = section->if_object();
  if (!members) {
    error = "\"linux\" is an object";
    return false;
  }

  LinuxTool read;
  for (const auto &member : *members) {
    if (member.key() == "image") {
      if (!checkText(member.value(), LinuxTool::kMaximumImage, false, "linux \"image\"", read.image,
                     error)) {
        return false;
      }
    } else if (member.key() == "command") {
      if (!checkTexts(member.value(), LaunchEntry::kMaximumArguments, LaunchEntry::kMaximumArgument,
                      true, "linux \"command\"", read.command, error)) {
        return false;
      }
    } else if (member.key() == "desktop") {
      auto *profile = member.value().if_string();
      if (!profile || (std::string_view(*profile) != kInspectProfile)) {
        error = "linux \"desktop\" is \"" + std::string(kInspectProfile) + "\"";
        return false;
      }
      read.desktop = kInspectProfile;
    } else {
      error = "unknown linux key \"" + std::string(member.key()) + "\"";
      return false;
    }
  }
  if (read.image.empty() || read.command.empty() || read.command.front().empty()) {
    error = "\"linux\" needs an \"image\" and a \"command\"";
    return false;
  }
  // Such a registry may be on the local network, which the person is not asked about for it.
  if (read.image.starts_with("http://")) {
    error = "linux \"image\" is fetched without encryption";
    return false;
  }
  read.provided = true;
  tool = std::move(read);
  return true;
}

bool checkLinuxTool(const Declaration &declaration, const Application &application,
                    const Media &media, const Tunnel &tunnel, std::string &error) {
  // What its windows, sound and drawing take, the links and files its programs have the host open,
  // and the network.
  static constexpr std::string_view kGuestUses[] = {
      "windows", kInterruptUse, "windows:bar",      "audio",        "open", "power.hold",
      "network", "devices:gpu", "network:internet", "network:local"};
  for (const auto &entry : declaration.uses) {
    if (!std::ranges::contains(kGuestUses, entry) && !entry.starts_with(network::kHostUse)) {
      error = "a Linux tool cannot use \"" + entry + "\"";
      return false;
    }
  }
  const auto &opens = application.opens;
  const std::pair<bool, const char *> none[] = {
      {declaration.jit, "\"jit\""},
      {!opens.types.empty() || !opens.schemes.empty() || !opens.related.empty(), "\"opens\""},
      {application.single, "a single instance"},
      {!media.empty(), "\"media\""},
      {tunnel.provided, "\"tunnel\""},
  };
  for (const auto &[given, what] : none) {
    if (given) {
      error = std::string("a Linux tool cannot declare ") + what;
      return false;
    }
  }
  return true;
}

std::string shownName(const Application &application, std::string_view program) {
  if (!application.name.empty()) {
    return application.name;
  }
  return application.launch.empty() ? std::string(program) : application.launch.front().name;
}

bool checkInstances(const Declaration &declaration, const Application &application,
                    std::string &error) {
  if (!application.single) {
    return true;
  }
  for (const auto &use : declaration.uses) {
    if ((use == "open") || use.starts_with("open:")) {
      return true;
    }
  }
  error = "declares a single instance but not `open`, which claiming it takes";
  return false;
}

namespace {

// The longest application a kept entry names: a path within /User/Apps.
constexpr size_t kMaximumApplication = 1024;

// A launch entry as a manifest writes one, leaving out what it does not have.
boost::json::object launchValue(const LaunchEntry &launch) {
  boost::json::object value;
  value["name"] = launch.name;
  auto list = [](const std::vector<std::string> &texts) {
    boost::json::array made;
    for (const auto &text : texts) {
      made.emplace_back(text);
    }
    return made;
  };
  if (!launch.arguments.empty()) {
    value["arguments"] = list(launch.arguments);
  }
  if (!launch.keywords.empty()) {
    value["keywords"] = list(launch.keywords);
  }
  if (!launch.icon.empty()) {
    value["icon"] = launch.icon;
  }
  return value;
}

// One entry of a kept entries file, or false with `error` saying why not.
bool parseKeptEntry(const boost::json::value &value, KeptEntry &entry, std::string &error) {
  auto object = value.if_object();
  if (!object) {
    error = "a kept entry is an object";
    return false;
  }
  for (const auto &member : *object) {
    auto key = member.key();
    if ((key != "application") && (key != "id") && (key != "launch") && (key != "opens")) {
      error = "unknown kept entry key \"" + std::string(key) + "\"";
      return false;
    }
  }
  auto application = object->if_contains("application");
  auto id = object->if_contains("id");
  auto launch = object->if_contains("launch");
  if (!application || !id || !launch) {
    error = "a kept entry has an \"application\", an \"id\" and a \"launch\"";
    return false;
  }
  if (!checkText(*application, kMaximumApplication, false, "a kept entry's \"application\"",
                 entry.application, error) ||
      !checkText(*id, KeptEntry::kMaximumId, false, "a kept entry's \"id\"", entry.id, error) ||
      !parseLaunchEntry(*launch, entry.launch, error)) {
    return false;
  }
  if (auto opens = object->if_contains("opens")) {
    if (!parseOpens(*opens, entry.opens, error)) {
      return false;
    }
    if (!entry.opens.related.empty()) {
      error = "a kept entry opens no related files";
      return false;
    }
  }
  return true;
}

// What a kept entry opens, as a manifest's `opens` writes it, or null when it opens nothing.
boost::json::value opensValue(const Opens &opens) {
  if (opens.types.empty() && opens.schemes.empty() && opens.related.empty()) {
    return nullptr;
  }
  boost::json::object value;
  auto list = [&](const char *key, const std::vector<std::string> &texts) {
    if (texts.empty()) {
      return;
    }
    boost::json::array made;
    for (const auto &text : texts) {
      made.emplace_back(text);
    }
    value[key] = std::move(made);
  };
  list("types", opens.types);
  list("schemes", opens.schemes);
  list("related", opens.related);
  return value;
}
} // namespace

bool checkKeptEntry(const KeptEntry &entry, std::string &error) {
  // The same rules as reading one back, so that whatever is kept is read again.
  boost::json::object value;
  value["application"] = entry.application.empty() ? std::string("-") : entry.application;
  value["id"] = entry.id;
  value["launch"] = launchValue(entry.launch);
  if (auto opens = opensValue(entry.opens); !opens.is_null()) {
    value["opens"] = std::move(opens);
  }
  KeptEntry parsed;
  return parseKeptEntry(value, parsed, error);
}

bool parseKeptEntries(std::string_view text, std::vector<KeptEntry> &entries,
                      std::vector<std::string> &problems) {
  entries.clear();
  boost::system::error_code failure;
  auto value = boost::json::parse(boost::json::string_view(text.data(), text.size()), failure);
  auto object = failure ? nullptr : value.if_object();
  auto list = object ? object->if_contains("entries") : nullptr;
  if (!list || !list->is_array()) {
    return false;
  }
  for (const auto &item : list->get_array()) {
    KeptEntry entry;
    std::string error;
    if (parseKeptEntry(item, entry, error)) {
      entries.push_back(std::move(entry));
    } else {
      problems.push_back("A kept entry was left out: " + error + ".");
    }
  }
  return true;
}

std::string formatKeptEntries(const std::vector<KeptEntry> &entries) {
  boost::json::array list;
  for (const auto &entry : entries) {
    boost::json::object value;
    value["application"] = entry.application;
    value["id"] = entry.id;
    value["launch"] = launchValue(entry.launch);
    if (auto opens = opensValue(entry.opens); !opens.is_null()) {
      value["opens"] = std::move(opens);
    }
    list.emplace_back(std::move(value));
  }
  boost::json::object file;
  file["entries"] = std::move(list);
  return boost::json::serialize(file);
}
} // namespace desktop::loader
