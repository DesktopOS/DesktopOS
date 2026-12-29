/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Service manifest tests
 **********************************************************/
#include "manifest.h"

#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace desktop::loader {
namespace {

// Scopes as a connection's list of text gives them, for view::fromScopes.
struct ScopeText {
  std::string text;
  const char *cStr() const { return text.c_str(); }
};
std::vector<ScopeText> scopeTexts(const std::vector<std::string> &scopes) {
  std::vector<ScopeText> texts;
  for (const auto &scope : scopes) {
    texts.push_back({scope});
  }
  return texts;
}

int expectManifest(std::string_view text, desktop::SystemRights rights) {
  loader::Declaration declaration;
  std::string error;
  if (!loader::parseManifest(text, declaration, error)) {
    std::fprintf(stderr, "A valid manifest was refused: %s.\n", error.c_str());
    return 1;
  }

  if ((declaration.program != "Program") || (declaration.services.size() != 1) ||
      (declaration.services.front() != "service") || (declaration.system != rights)) {
    std::fprintf(stderr, "A valid manifest produced the wrong declaration.\n");
    return 1;
  }

  return 0;
}

int expectRefused(std::string_view text, const char *expected) {
  loader::Declaration declaration;
  std::string error;
  if (loader::parseManifest(text, declaration, error)) {
    std::fprintf(stderr, "An invalid manifest was accepted.\n");
    return 1;
  }

  if (error.find(expected) == std::string::npos) {
    std::fprintf(stderr, "A manifest failed with \"%s\", expecting \"%s\".\n", error.c_str(),
                 expected);
    return 1;
  }

  return 0;
}

int expectDriver(std::string_view text) {
  loader::Declaration declaration;
  std::string error;
  if (!loader::parseManifest(text, declaration, error)) {
    std::fprintf(stderr, "A driver manifest was refused: %s.\n", error.c_str());
    return 1;
  }

  if ((declaration.devices.size() != 2) || (declaration.devices.front() != "dt:virtio,mmio") ||
      (declaration.devices.back() != "pci:1af4:1001") || (declaration.deviceClass != "block")) {
    std::fprintf(stderr, "A driver manifest produced the wrong declaration.\n");
    return 1;
  }

  return 0;
}

int expectFileSystem(std::string_view text) {
  loader::Declaration declaration;
  std::string error;
  if (!loader::parseManifest(text, declaration, error)) {
    std::fprintf(stderr, "A file system manifest was refused: %s.\n", error.c_str());
    return 1;
  }

  if ((declaration.filesystems.size() != 1) || (declaration.filesystems.front() != "fat")) {
    std::fprintf(stderr, "A file system manifest produced the wrong declaration.\n");
    return 1;
  }

  return 0;
}

loader::Declaration declaration(const char *program, const char *service) {
  loader::Declaration result;
  result.program = program;
  result.services.emplace_back(service);
  return result;
}

int run() {
  int failures = 0;
  failures += expectManifest(R"({"program":"Program","services":["service"]})",
                             desktop::SystemRights::kNone);
  constexpr char kBounded[] = "{\"program\":\"Program\",\"services\":[\"service\"]}trailing";
  failures += expectManifest(std::string_view(kBounded, sizeof(kBounded) - sizeof("trailing")),
                             desktop::SystemRights::kNone);
  failures += expectManifest(R"({"program":"Program","services":["service"],"system":[]})",
                             desktop::SystemRights::kNone);
  failures += expectManifest(
      R"({"program":"Program","services":["service"],"system":["physical-memory","devices","io-ports"]})",
      desktop::SystemRights::kCreatePhysicalPageset | desktop::SystemRights::kCreateDevice |
          desktop::SystemRights::kGrantIoPorts);
  failures += expectManifest(R"({"program":"Program","services":["service"],"system":["power"]})",
                             desktop::SystemRights::kPowerOff);

  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"system":true})", "array");
  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"system":[1]})", "strings");
  failures += expectRefused(R"({"program":"Program","services":["service"],"system":["unknown"]})",
                            "unknown");
  failures += expectRefused(
      R"({"program":"Program","services":["service"],"system":["physical-memory","physical-memory"]})",
      "repeated");
  failures +=
      expectRefused(R"({"program":"Program","services":["service","service"]})", "repeated");

  // A driver names the devices it drives and the class it presents them as, and the two are
  // declared together: devices with no class bind something nothing can then ask for, and a class
  // with no devices names a kind of thing this program will never have one of.
  failures += expectDriver(
      R"({"program":"Program","services":["driver.service"],"devices":["dt:virtio,mmio","pci:1af4:1001"],"class":"block"})");

  {
    loader::Declaration driver;
    std::string dmaError;
    if (!loader::parseManifest(
            R"({"program":"Program","services":["driver.service"],"devices":["dt:x"],"class":"c","dma":0})",
            driver, dmaError) ||
        driver.dmaSize != 0) {
      std::fprintf(stderr, "A zero-DMA driver manifest was not preserved: %s.\n", dmaError.c_str());
      ++failures;
    }
  }

  {
    loader::Declaration driver;
    std::string dmaError;
    if (!loader::parseManifest(
            R"({"program":"Program","services":["driver.service"],"devices":["dt:x"],"class":"c","dma":4194304})",
            driver, dmaError) ||
        driver.dmaSize != loader::Declaration::kMaximumDmaSize) {
      std::fprintf(stderr, "A 4 MB DMA driver manifest was not preserved: %s.\n", dmaError.c_str());
      ++failures;
    }
  }

  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"devices":["dt:x"],"class":"c","dma":4097})",
      "power of two");
  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"devices":["dt:x"],"class":"c","dma":8388608})",
      "4 MB");
  failures +=
      expectRefused(R"({"program":"Program","services":["driver.service"],"dma":0})", "driver");

  // A driver may present more classes than its own, which each device it binds may or may not
  // have; a class it presents is named once, and not as its own class again.
  {
    loader::Declaration driver;
    std::string presentsError;
    if (!loader::parseManifest(
            R"({"program":"Program","services":["driver.service"],"devices":["dt:x"],"class":"display","presents":["gpu"]})",
            driver, presentsError) ||
        (driver.presents.size() != 1) || (driver.presents.front() != "gpu")) {
      std::fprintf(stderr, "A presented class was not preserved: %s.\n", presentsError.c_str());
      ++failures;
    }
  }

  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"devices":["dt:x"],"class":"c","presents":"gpu"})",
      "array");
  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"devices":["dt:x"],"class":"c","presents":[""]})",
      "empty");
  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"devices":["dt:x"],"class":"c","presents":["c"]})",
      "repeated");
  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"devices":["dt:x"],"class":"c","presents":["g","g"]})",
      "repeated");
  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"presents":["gpu"]})", "driver");

  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"devices":"dt:x"})", "array");
  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"devices":[1],"class":"c"})",
      "strings");
  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"devices":["dt:x","dt:x"],"class":"c"})",
      "repeated");

  // An identifier with no namespace matches nothing, which would be a driver that quietly never
  // binds rather than one that was written wrong.
  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"devices":["virtio,mmio"],"class":"c"})",
      "namespace");

  // A file system names the formats it reads. That is not what matches it to a volume (every file
  // system is asked to recognise a volume's first block), so unlike `devices` nothing else has to
  // be declared with it.
  failures += expectFileSystem(
      R"({"program":"Program","services":["filesystem.service"],"filesystems":["fat"]})");

  failures += expectRefused(
      R"({"program":"Program","services":["filesystem.service"],"filesystems":"fat"})", "array");
  failures += expectRefused(
      R"({"program":"Program","services":["filesystem.service"],"filesystems":[1]})", "strings");
  failures += expectRefused(
      R"({"program":"Program","services":["filesystem.service"],"filesystems":["fat","fat"]})",
      "repeated");

  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"devices":["dt:x"]})", "together");
  failures += expectRefused(
      R"({"program":"Program","services":["driver.service"],"class":"block"})", "together");

  // A service the Loader starts without a caller. On demand is the default and may be said.
  {
    loader::Declaration started;
    std::string startError;
    if (!loader::parseManifest(R"({"program":"Program","services":["service"],"start":"boot"})",
                               started, startError) ||
        !started.startAtBoot) {
      std::fprintf(stderr, "A boot-started manifest was not preserved: %s.\n", startError.c_str());
      ++failures;
    }

    if (!loader::parseManifest(R"({"program":"Program","services":["service"],"start":"demand"})",
                               started, startError) ||
        started.startAtBoot) {
      std::fprintf(stderr, "An on-demand manifest was started at boot: %s.\n", startError.c_str());
      ++failures;
    }
  }

  // A service the machine cannot run on without. Not essential is the default.
  {
    loader::Declaration declared;
    std::string essentialError;
    if (!loader::parseManifest(R"({"program":"Program","services":["service"],"essential":true})",
                               declared, essentialError) ||
        !declared.essential) {
      std::fprintf(stderr, "An essential manifest was not preserved: %s.\n",
                   essentialError.c_str());
      ++failures;
    }

    declared = {};
    if (!loader::parseManifest(R"({"program":"Program","services":["service"]})", declared,
                               essentialError) ||
        declared.essential) {
      std::fprintf(stderr, "A manifest that did not say so was essential: %s.\n",
                   essentialError.c_str());
      ++failures;
    }
  }

  {
    constexpr std::pair<const char *, desktop::ProcessPriority> kPriorities[] = {
        {"idle", desktop::ProcessPriority::kIdle},
        {"low", desktop::ProcessPriority::kLow},
        {"normal", desktop::ProcessPriority::kNormal},
        {"above-normal", desktop::ProcessPriority::kAboveNormal},
        {"high", desktop::ProcessPriority::kHigh},
    };

    for (const auto &[name, expected] : kPriorities) {
      loader::Declaration prioritized;
      std::string priorityError;
      auto text = std::string(R"({"program":"Program","services":["service"],"priority":")") +
                  name + R"("})";
      if (!loader::parseManifest(text, prioritized, priorityError) ||
          (prioritized.priority != expected)) {
        std::fprintf(stderr, "Priority \"%s\" was not preserved: %s.\n", name,
                     priorityError.c_str());
        ++failures;
      }
    }

    loader::Declaration unprioritized;
    std::string unprioritizedError;
    if (!loader::parseManifest(R"({"program":"Program","services":["service"]})", unprioritized,
                               unprioritizedError) ||
        (unprioritized.priority != desktop::ProcessPriority::kNormal)) {
      std::fprintf(stderr, "A manifest without a priority was not normal.\n");
      ++failures;
    }
  }

  failures += expectRefused(R"({"program":"Program","services":["service"],"priority":"critical"})",
                            "above-normal");
  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"priority":6})", "above-normal");

  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"start":true})", "demand");
  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"start":"later"})", "demand");
  failures += expectRefused(R"({"program":"Program","services":["service"],"essential":1})",
                            "true or false");

  // The names the Device Manager's and the namespace's wildcard grants reach.
  failures += expectRefused(
      R"({"program":"Program","services":["service"],"devices":["dt:x"],"class":"c"})", "driver.");
  failures += expectRefused(R"({"program":"Program","services":["service"],"filesystems":["fat"]})",
                            "filesystem.");
  failures += expectRefused(R"({"program":"Program","services":["a:b"]})", "contains");
  failures += expectRefused(R"({"program":"Program","services":["a.*"]})", "contains");

  // An application declares what it uses and provides nothing, so nothing that is given to or
  // started for a service applies to it.
  {
    loader::Declaration application;
    std::string applicationError;
    if (!loader::parseManifest(
            R"({"program":"Program","uses":["windows","devices:display","driver.*"]})", application,
            applicationError) ||
        !application.services.empty() || (application.uses.size() != 3) ||
        (application.uses[1] != "devices:display")) {
      std::fprintf(stderr, "An application manifest was not preserved: %s.\n",
                   applicationError.c_str());
      ++failures;
    }
  }

  failures += expectManifest(R"({"program":"Program","services":["service"],"uses":[]})",
                             desktop::SystemRights::kNone);
  failures += expectRefused(R"({"program":"Program","services":[]})", "empty");
  failures += expectRefused(R"({"program":"Program","system":["power"]})", "services");
  failures += expectRefused(R"({"program":"Program","start":"boot"})", "services");
  failures += expectRefused(R"({"program":"Program","devices":["dt:x"],"class":"c"})", "services");
  failures += expectRefused(R"({"program":"Program","filesystems":["fat"]})", "services");
  failures += expectRefused(R"({"program":"Program","priority":"high"})", "services");
  failures += expectRefused(R"({"program":"Program","essential":true})", "services");

  // Whether a program compiles code, for an application as for a service.
  failures += expectRefused(R"({"program":"Program","jit":1})", "true or false");
  {
    loader::Declaration compiler;
    std::string compilerError;
    if (!loader::parseManifest(R"({"program":"Program","jit":true})", compiler, compilerError) ||
        !compiler.jit) {
      std::fprintf(stderr, "A program asking for jit was not granted it: %s.\n",
                   compilerError.c_str());
      ++failures;
    }

    loader::Declaration plain;
    if (!loader::parseManifest(R"({"program":"Program"})", plain, compilerError) || plain.jit) {
      std::fprintf(stderr, "A program that did not ask for jit was granted it.\n");
      ++failures;
    }
  }

  failures += expectRefused(R"({"program":"Program","uses":"windows"})", "array");
  failures += expectRefused(R"({"program":"Program","uses":[1]})", "strings");
  failures += expectRefused(R"({"program":"Program","uses":["windows","windows"]})", "repeated");
  failures += expectRefused(R"({"program":"Program","uses":[""]})", "names no service");
  failures += expectRefused(R"({"program":"Program","uses":[":scope"]})", "names no service");
  failures += expectRefused(R"({"program":"Program","uses":[".*"]})", "names no service");
  failures += expectRefused(R"({"program":"Program","uses":["devices:"]})", "scope");
  failures += expectRefused(R"({"program":"Program","uses":["devices:a:b"]})", "scope");
  failures += expectRefused(R"({"program":"Program","uses":["keys:ssh/"]})", "empty part");
  failures += expectRefused(R"({"program":"Program","uses":["keys:/ssh"]})", "empty part");
  failures += expectRefused(R"({"program":"Program","uses":["keys:ssh//a"]})", "empty part");
  failures += expectRefused(R"({"program":"Program","uses":["*"]})", "wildcard");
  failures += expectRefused(R"({"program":"Program","uses":["driver*"]})", "wildcard");
  failures += expectRefused(R"({"program":"Program","uses":["a.*.b"]})", "wildcard");
  failures += expectRefused(R"({"program":"Program","uses":["driver.*:scope"]})", "wildcard");
  failures += expectRefused(R"({"program":"Program","uses":["logger"]})", "every program");
  {
    loader::Declaration scopedBaseline;
    std::string scopedError;
    if (!loader::parseManifest(R"({"program":"Program","uses":["loader:end"]})", scopedBaseline,
                               scopedError)) {
      std::fprintf(stderr, "A scope of a baseline service was refused: %s.\n", scopedError.c_str());
      ++failures;
    }
  }

  // What a list of uses lets a program open, and the scopes its provider is told.
  {
    const std::vector<std::string> uses = {"windows", "devices:block", "devices:keyboard",
                                           "driver.*", "loader:end"};
    std::vector<std::string> scopes;
    auto expectGrant = [&](const char *service, bool granted, std::vector<std::string> expected) {
      if ((loader::grants(uses, service, scopes) != granted) || (scopes != expected)) {
        std::fprintf(stderr, "The grant for %s was wrong.\n", service);
        ++failures;
      }
    };

    expectGrant("windows", true, {});
    expectGrant("devices", true, {"block", "keyboard"});
    expectGrant("driver.nvme", true, {});
    expectGrant("driver.", false, {});
    expectGrant("driver", false, {});
    expectGrant("drivers.nvme", false, {});
    expectGrant("audio", false, {});
    expectGrant("logger", true, {});
    expectGrant("vfs", true, {});
    expectGrant("loader", true, {"end"});

    if (loader::grants({}, "windows", scopes) || !loader::grants({}, "logger", scopes)) {
      std::fprintf(stderr, "An empty list granted more or less than the baseline.\n");
      ++failures;
    }
  }

  // Which programs open windows of their own, and so do not start in a Terminal.
  {
    auto expectWindows = [&](std::vector<std::string> uses, bool opens) {
      loader::Permissions declared;
      declared.uses = std::move(uses);
      if (loader::opensWindows(declared) != opens) {
        std::fprintf(stderr, "A program was wrongly said %sto open windows.\n",
                     opens ? "not " : "");
        ++failures;
      }
    };
    expectWindows({"windows", "windows:automate"}, true);
    expectWindows({"network:internet", "windows:bar"}, true);
    expectWindows({"windows:automate"}, false);
    expectWindows({"network:internet"}, false);
    expectWindows({}, false);
    if (loader::opensWindows(loader::fullAccess())) {
      std::fprintf(stderr, "A program with no declaration was said to open windows.\n");
      ++failures;
    }
  }

  // Restricted launches: what a request may ask for, what a restricted set allows, and what a
  // restricted launcher passes on. See library/loader.md#restricted-launch.
  {
    const loader::Permissions declared = {{"stats", "devices:block", "driver.*"}, false, true};
    std::vector<std::string> scopes;

    auto expectCovers = [&](const loader::Permissions &held, const char *entry, bool covered) {
      if (loader::covers(held, entry) != covered) {
        std::fprintf(stderr, "Covering %s was wrong.\n", entry);
        ++failures;
      }
    };
    expectCovers(declared, "stats", true);
    expectCovers(declared, "logger", true);
    expectCovers(declared, "devices", true);
    expectCovers(declared, "devices:block", true);
    expectCovers(declared, "devices:gpu", false);
    expectCovers(declared, "driver.usb", true);
    expectCovers(declared, "driver.usb.*", true);
    expectCovers(declared, "filesystem.*", false);
    expectCovers(declared, "loader:end", false);
    expectCovers(declared, "windows", false);

    // A scope holds the scopes below it, after a slash, and nothing else that starts the same.
    const loader::Permissions keys = {{"keys:ssh", "keys:password/example.com"}, false, false};
    expectCovers(keys, "keys:ssh", true);
    expectCovers(keys, "keys:ssh/github", true);
    expectCovers(keys, "keys:ssh/github/more", true);
    expectCovers(keys, "keys:sshx", false);
    expectCovers(keys, "keys:password", false);
    expectCovers(keys, "keys:password/example.com", true);
    expectCovers(keys, "keys:password/example.com.au", false);
    expectCovers(keys, "keys:manage", false);
    expectCovers(keys, "keys", true);

    // What both allow keeps the narrower scope, whichever side has it.
    const loader::Permissions one = {{"keys:ssh/github"}, false, false};
    auto both = loader::intersect(keys, one);
    auto other = loader::intersect(one, keys);
    if (!loader::allows(both, "keys", scopes) ||
        (scopes != std::vector<std::string>{"ssh/github"}) ||
        !loader::covers(other, "keys:ssh/github") || loader::covers(both, "keys:ssh") ||
        loader::covers(other, "keys:ssh")) {
      std::fprintf(stderr, "Intersecting a scope with one below it was wrong.\n");
      ++failures;
    }

    // Exactly what was asked, with the baseline named.
    loader::Permissions result;
    std::string narrowError;
    const loader::Permissions asked = {{"logger", "stats", "devices"}, true, false};
    if (!loader::narrow(declared, &asked, nullptr, result, narrowError) || (result != asked) ||
        !loader::allows(result, "logger", scopes) || loader::allows(result, "vfs", scopes) ||
        !loader::allows(result, "devices", scopes) || !scopes.empty() ||
        loader::allows(result, "driver.usb", scopes)) {
      std::fprintf(stderr, "A restriction did not give exactly what it asked for.\n");
      ++failures;
    }

    auto expectRefused = [&](loader::Permissions request, const loader::Permissions *ceiling,
                             const char *expected) {
      request.restricted = true;
      std::string refusal;
      if (loader::narrow(declared, &request, ceiling, result, refusal) ||
          (refusal.find(expected) == std::string::npos)) {
        std::fprintf(stderr, "A restriction asking for %s was not refused as expected: %s.\n",
                     expected, refusal.c_str());
        ++failures;
      }
    };
    expectRefused({{"windows"}}, nullptr, "\"windows\" is more than the program declares");
    expectRefused({{"devices:gpu"}}, nullptr, "\"devices:gpu\"");
    expectRefused({{"stats", "stats"}}, nullptr, "repeated");
    expectRefused({{"st*ts"}}, nullptr, "wildcard");

    // An optional entry is had if it is within the bound and left out if it is not, and is checked
    // as `uses` are.
    loader::Permissions some = {{"logger"}, true, false};
    some.optional = {"stats", "windows"};
    if (!loader::narrow(declared, &some, nullptr, result, narrowError) ||
        !result.optional.empty() || !loader::allows(result, "stats", scopes) ||
        loader::allows(result, "windows", scopes)) {
      std::fprintf(stderr, "An optional entry was not given only where it was allowed.\n");
      ++failures;
    }
    loader::Permissions malformed;
    malformed.optional = {"st*ts"};
    expectRefused(malformed, nullptr, "wildcard");
    loader::Permissions repeated = {{"stats"}};
    repeated.optional = {"stats"};
    expectRefused(repeated, nullptr, "repeated");

    // One that only bounds the program leaves out what the program does not declare, `jit` too, but
    // is checked as any other is.
    loader::Permissions bounding = {{"logger", "vfs", "stats", "windows"}, true, true};
    bounding.bounds = true;
    if (!loader::narrow(declared, &bounding, nullptr, result, narrowError) || !result.restricted ||
        result.bounds || (result.jit != declared.jit) || !loader::allows(result, "stats", scopes) ||
        !loader::allows(result, "vfs", scopes) || loader::allows(result, "loader", scopes) ||
        loader::allows(result, "windows", scopes) || loader::allows(result, "devices", scopes)) {
      std::fprintf(stderr, "A bounding request was not narrowed to what was declared.\n");
      ++failures;
    }
    loader::Permissions host = {{"network", "network:internet/example.com"}, true};
    host.bounds = true;
    const loader::Permissions internet = {{"network:internet"}};
    if (!loader::narrow(internet, &host, nullptr, result, narrowError) ||
        !loader::allows(result, "network", scopes) ||
        (scopes != std::vector<std::string>{"internet/example.com"})) {
      std::fprintf(stderr, "A bounding request did not narrow a scope.\n");
      ++failures;
    }
    loader::Permissions repeating = {{"stats", "stats"}, true};
    repeating.bounds = true;
    expectRefused(repeating, nullptr, "repeated");

    // A restricted launcher bounds what it starts, with or without a request of its own.
    const loader::Permissions ceiling = {
        {"logger", "loader", "stats", "devices", "windows"}, true, false};
    if (!loader::narrow(declared, nullptr, &ceiling, result, narrowError) || !result.restricted ||
        result.jit || !loader::allows(result, "stats", scopes) ||
        !loader::allows(result, "devices", scopes) || !scopes.empty() ||
        !loader::allows(result, "loader", scopes) || loader::allows(result, "vfs", scopes) ||
        loader::allows(result, "windows", scopes) || loader::allows(result, "driver.usb", scopes)) {
      std::fprintf(stderr, "A restricted launcher did not bound what it started.\n");
      ++failures;
    }
    expectRefused({{"logger"}, true, true}, &ceiling,
                  "jit is more than the program and its launcher both have");
    expectRefused({{"devices:block"}}, &ceiling, "both have");

    // A memory ceiling is the lower of a request's and its launcher's, and a launcher's bounds what
    // it starts with no request.
    auto capped = ceiling;
    capped.memory = 64ull << 20;
    loader::Permissions more = {{"stats"}, true};
    more.memory = 128ull << 20;
    loader::Permissions less = {{"stats"}, true};
    less.memory = 32ull << 20;
    const loader::Permissions none = {{"stats"}, true};
    if (!loader::narrow(declared, &more, &capped, result, narrowError) ||
        (result.memory != capped.memory) ||
        !loader::narrow(declared, &less, &capped, result, narrowError) ||
        (result.memory != less.memory) ||
        !loader::narrow(declared, &none, &capped, result, narrowError) ||
        (result.memory != capped.memory) ||
        !loader::narrow(declared, nullptr, &capped, result, narrowError) ||
        (result.memory != capped.memory) ||
        !loader::narrow(declared, &less, nullptr, result, narrowError) ||
        (result.memory != less.memory) ||
        (loader::intersect(loader::fullAccess(), capped).memory != capped.memory) ||
        (loader::intersect(less, capped).memory != less.memory)) {
      std::fprintf(stderr, "A memory ceiling was not the lower of a request's and a launcher's.\n");
      ++failures;
    }
  }

  // Every launch is bounded by its launcher's authority, a program without a manifest has that
  // authority, and one given loader:delegate passes on its launcher's rather than its own. See
  // library/loader.md#bounded-launches.
  {
    const auto full = loader::fullAccess();
    const loader::Permissions declared = {{"stats", "devices:block"}, false, false};
    const loader::Permissions launcher = {{"stats", "windows"}, false, true};
    std::vector<std::string> scopes;
    loader::Permissions result;
    std::string error;

    // Full access is the person's authority: the services their programs use and the scopes
    // kFullAccess names, never the system's own.
    if (loader::covers(full, "devices:block") || loader::covers(full, "driver.*") ||
        loader::covers(full, "volumes") || loader::covers(full, "filesystem.desktopfs") ||
        loader::covers(full, "policy:manage") || loader::covers(full, "windows:trusted") ||
        loader::covers(full, "loader:remote") || loader::covers(full, "loader:open") ||
        loader::covers(full, "windows:automate") || loader::covers(full, "windows:screenshots") ||
        loader::covers(full, "windows:insert") || loader::covers(full, "devices:display") ||
        loader::covers(full, "loader:open") || loader::covers(full, "keys:wireless") ||
        loader::covers(full, "network:tunnel") || !loader::covers(full, "windows") ||
        !loader::covers(full, "windows:bar") || !loader::covers(full, "windows:interrupt") ||
        !loader::covers(full, "devices:gpu") || !loader::covers(full, "logger:read") ||
        !loader::covers(full, "keys:ssh/github") || !loader::covers(full, "sockets:dev/Doom") ||
        !loader::covers(full, "bluetooth.passkeys") || !loader::covers(full, "camera") ||
        !loader::covers(full, "microphone") || !loader::allows(full, "devices", scopes) ||
        (scopes != std::vector<std::string>{"gpu", "hid"}) || !full.jit) {
      std::fprintf(stderr, "Full access covered the system's uses, or missed the person's.\n");
      ++failures;
    }
    if (!loader::allows(full, "network", scopes) ||
        (scopes != std::vector<std::string>{"internet", "local"})) {
      std::fprintf(stderr, "Full access did not reach the internet and the local network.\n");
      ++failures;
    }
    if (!loader::allows(full, "keys", scopes) ||
        (scopes !=
         std::vector<std::string>{"manage", "ntlm", "own", "password", "secret", "ssh"})) {
      std::fprintf(stderr, "Full access did not use the person's keys, and its own and secrets.\n");
      ++failures;
    }
    if (!loader::allows(full, "loader", scopes) ||
        (scopes != std::vector<std::string>{"delegate", "profile", "signal"})) {
      std::fprintf(stderr, "Full access could not end other programs, or could do more.\n");
      ++failures;
    }

    // A restriction keeps only what it names of those.
    loader::Permissions internet = {{"network:internet"}, true, false};
    if (!loader::narrow(full, &internet, nullptr, result, error) ||
        !loader::allows(result, "network", scopes) ||
        (scopes != std::vector<std::string>{"internet"})) {
      std::fprintf(stderr, "A restriction to the internet kept something else: %s.\n",
                   error.c_str());
      ++failures;
    }
    // Intersected with full access, a set keeps what of it the person's authority covers.
    const loader::Permissions ordinary = {{"stats"}, false, false};
    if ((loader::intersect(full, declared) != ordinary) ||
        (loader::intersect(declared, full) != ordinary) ||
        (loader::intersect(full, full) != full)) {
      std::fprintf(stderr, "Full access kept the system's uses of what it was intersected with.\n");
      ++failures;
    }

    // A manifest with no ceiling, as the Loader starts and opens programs, is the whole
    // declaration, scopes included; launched from full access, what of it full access covers.
    if (!loader::narrow(declared, nullptr, nullptr, result, error) || (result != declared) ||
        !loader::allows(result, "devices", scopes) ||
        (scopes != std::vector<std::string>{"block"})) {
      std::fprintf(stderr, "A declaration with no ceiling was not whole.\n");
      ++failures;
    }
    if (!loader::narrow(declared, nullptr, &full, result, error) || (result != ordinary)) {
      std::fprintf(stderr, "A declaration launched from full access kept the system's uses.\n");
      ++failures;
    }

    // A manifest under a launcher is what both have.
    if (!loader::narrow(declared, nullptr, &launcher, result, error) || result.restricted ||
        result.jit || !loader::allows(result, "stats", scopes) ||
        loader::allows(result, "devices", scopes) || loader::allows(result, "windows", scopes) ||
        !loader::allows(result, "logger", scopes)) {
      std::fprintf(stderr, "A launcher did not bound what it started.\n");
      ++failures;
    }

    // No manifest: the launcher's authority, or full access from the Loader.
    if (!loader::narrow(full, nullptr, &launcher, result, error) || (result != launcher)) {
      std::fprintf(stderr, "A program without a manifest did not inherit its launcher's.\n");
      ++failures;
    }
    if (!loader::narrow(full, nullptr, nullptr, result, error) || !result.full) {
      std::fprintf(stderr, "A program without a manifest did not have full access.\n");
      ++failures;
    }

    // A restriction of a program without a manifest is within its launcher's authority.
    loader::Permissions asked = {{"logger", "windows"}, true, false};
    if (!loader::narrow(full, &asked, &launcher, result, error) || (result != asked)) {
      std::fprintf(stderr, "A restriction within a launcher's authority was refused: %s.\n",
                   error.c_str());
      ++failures;
    }
    asked.uses = {"network"};
    if (loader::narrow(full, &asked, &launcher, result, error)) {
      std::fprintf(stderr, "A restriction beyond a launcher's authority was accepted.\n");
      ++failures;
    }

    // Authority: a program's own permissions, or with loader:delegate, its launcher's.
    const loader::Permissions delegating = {{"windows", "loader:delegate"}, false, false};
    if ((loader::authorityOf(declared, &launcher) != declared) ||
        (loader::authorityOf(declared, nullptr) != declared) ||
        (loader::authorityOf(delegating, &launcher) != launcher) ||
        !loader::authorityOf(delegating, nullptr).full ||
        (loader::authorityOf(launcher, nullptr) != launcher)) {
      std::fprintf(stderr, "A program's authority was wrong.\n");
      ++failures;
    }

    // Under a launcher without it, loader:delegate is narrowed away, and with it the delegation.
    if (!loader::narrow(delegating, nullptr, &launcher, result, error) ||
        (loader::authorityOf(result, &launcher) != result) ||
        loader::allows(result, "stats", scopes)) {
      std::fprintf(stderr, "loader:delegate passed on what its launcher did not have.\n");
      ++failures;
    }
  }

  // File views: what both see, whether one is within another, and a restriction's view checked
  // against its launcher's. See services/files.md#file-views.
  {
    namespace view = desktop::filesystem::view;
    using desktop::filesystem::FileView;
    const FileView launcher = {false, {{"/Desktop", false}, {"/User/Home", true}}};

    if (!view::visible(launcher, "/User") || view::covered(launcher, "/User") ||
        !view::covered(launcher, "/user/home/code") || !view::writable(launcher, "/User/Home/x") ||
        view::writable(launcher, "/Desktop/Apps") || view::visible(launcher, "/Volumes") ||
        view::divided(launcher, "/User/Home") || !view::divided(launcher, "/User")) {
      std::fprintf(stderr, "A view's paths were judged wrongly.\n");
      ++failures;
    }
    const view::PlaceLess less;
    auto together = [&](std::string_view first, std::string_view second) {
      return !less(first, second) && !less(second, first);
    };
    if (!together("/User/Home", "//user//HOME/") || !view::same("/User/Home", "//user//HOME/") ||
        together("/User/Home", "/User/Homes") || !less("/User", "/User/Home") ||
        less("/User/Home", "/User") || !less("/User/a/z", "/User/b") ||
        less("/User/b", "/User/a/z") || !together("/", "")) {
      std::fprintf(stderr, "Paths were not ordered by the places they name.\n");
      ++failures;
    }

    const FileView narrower = {false, {{"/User/Home/Code", true}, {"/Desktop/Apps", false}}};
    if (!view::within(narrower, launcher) ||
        !view::within(FileView{false, {{"/User/Home", false}}}, launcher) ||
        view::within(FileView{false, {{"/Desktop", true}}}, launcher) ||
        view::within(FileView{false, {{"/User", false}}}, launcher) ||
        view::within(FileView{}, launcher) || !view::within(launcher, FileView{})) {
      std::fprintf(stderr, "Whether a view was within another was wrong.\n");
      ++failures;
    }

    // A writable grant inside a read-only one, and the read-only rights where they meet.
    auto both = view::intersect(FileView{false, {{"/A", true}}},
                                FileView{false, {{"/A", false}, {"/A/B", true}}});
    if (!view::equivalent(both, FileView{false, {{"/A", false}, {"/A/B", true}}})) {
      std::fprintf(stderr, "Two views' intersection was wrong.\n");
      ++failures;
    }

    // A grant that changes nothing is dropped, and spelling does not matter.
    if (!view::equivalent(view::canonical(FileView{false, {{"/a", true}, {"/A/b//", true}}}),
                          FileView{false, {{"/A", true}}})) {
      std::fprintf(stderr, "A view was not made canonical.\n");
      ++failures;
    }

    // A hidden grant takes what it holds out of the grant above it, and nothing else.
    const FileView hiding = {false, {{"/User", true}, {"/User/State/KeyAgent", false, true}}};
    if (view::visible(hiding, "/User/State/KeyAgent") ||
        view::covered(hiding, "/User/State/keyagent/a") ||
        view::writable(hiding, "/User/State/KeyAgent/a") ||
        !view::writable(hiding, "/User/State/Kept") || !view::covered(hiding, "/User/State") ||
        !view::visible(hiding, "/User/State") || !view::divided(hiding, "/User/State") ||
        (view::canonical(hiding).grants.size() != 2) ||
        !view::canonical(FileView{false, {{"/User/State/KeyAgent", false, true}}}).grants.empty() ||
        !view::equivalent(view::fromScopes(scopeTexts(view::scopesOf(hiding))),
                          view::canonical(hiding)) ||
        view::within(hiding, FileView{false, {{"/User", false}}}) ||
        !view::within(hiding, FileView{false, {{"/User", true}}})) {
      std::fprintf(stderr, "A hidden grant was judged wrongly.\n");
      ++failures;
    }
    auto hidden = view::intersect(FileView{false, {{"/", true}}}, hiding);
    if (view::visible(hidden, "/User/State/KeyAgent") || !view::writable(hidden, "/User/Home") ||
        view::visible(hidden, "/Desktop")) {
      std::fprintf(stderr, "A hidden grant did not survive an intersection.\n");
      ++failures;
    }

    // A file a person chose keeps its mark through scopes and the canonical form, and is chosen in
    // an intersection only where both views chose it.
    const FileView choosing = {false, {{"/User", true}, {"/User/Home/.zshrc", true, false, true}}};
    if ((view::canonical(choosing).grants.size() != 2) ||
        !view::equivalent(view::fromScopes(scopeTexts(view::scopesOf(choosing))),
                          view::canonical(choosing)) ||
        view::canonical(FileView{false, {{"/A", false, false, true}}}).grants.front().chosen ||
        (view::intersect(choosing, FileView{false, {{"/User", true}}}).grants.size() != 2) ||
        view::intersect(choosing, FileView{false, {{"/User", true}}}).grants.back().chosen ||
        !view::intersect(choosing, FileView{}).grants.back().chosen ||
        view::within(choosing, FileView{false, {{"/User", true}}}) ||
        !view::within(choosing, FileView{})) {
      std::fprintf(stderr, "A chosen grant was judged wrongly.\n");
      ++failures;
    }

    // The namespace's protection: a folder's grant does not reach the home directory's dot entries,
    // a grant naming one shows it to read, one a person chose writes it, and nothing reaches the
    // system's policy or the key store.
    const std::string user = "/User";
    auto guarded = view::protect(FileView{false,
                                          {{user, true},
                                           {user + "/Home/.zshrc", true, false, true},
                                           {user + "/Home/.ssh/config", true, false, true},
                                           {user + "/Settings/system.json", true, false, true}}});
    std::string entry;
    std::string_view reader;
    auto named = view::protect(FileView{
        false,
        {{user, true}, {user + "/Home/.gitconfig", false}, {user + "/Home/.config/app", true}}});
    if (!view::writable(guarded, user + "/Home/notes") ||
        !view::writable(guarded, user + "/Home/.zshrc") ||
        view::writable(guarded, user + "/Home/.zshenv") ||
        view::visible(guarded, user + "/Home/.zshenv") ||
        view::visible(guarded, user + "/Home/.npmrc") ||
        !view::visible(guarded, user + "/Home/.ssh") ||
        !view::writable(guarded, user + "/Home/.ssh/config") ||
        view::visible(guarded, user + "/Home/.ssh/id_ed25519") || !view::divided(guarded, user) ||
        !view::divided(guarded, user + "/Home") || view::divided(guarded, user + "/Home/notes") ||
        view::writable(guarded, user + "/Settings/system.json") ||
        view::visible(guarded, user + "/State/KeyAgent") ||
        view::writable(view::protect(FileView{false, {{user + "/Home/.zshrc", true}}}),
                       user + "/Home/.zshrc") ||
        view::writable(view::protect(FileView{false, {{user + "/Home", true, false, true}}}),
                       user + "/Home/.zshrc") ||
        !view::protect(FileView{}).full || !view::protectedAt(user + "/settings/system.json") ||
        view::protectedAt(user + "/Home/.zshrc")) {
      std::fprintf(stderr, "The namespace's protection was applied wrongly.\n");
      ++failures;
    }
    if (!view::visible(named, user + "/Home/.gitconfig") ||
        view::writable(named, user + "/Home/.gitconfig") ||
        !view::visible(named, user + "/Home/.config/app/settings") ||
        view::writable(named, user + "/Home/.config/app/settings") ||
        view::visible(named, user + "/Home/.config/other") ||
        view::visible(named, user + "/Home/.zshrc") ||
        !view::writable(named, user + "/Home/Documents/letter")) {
      std::fprintf(stderr, "A grant naming one of the home directory's dot entries was judged "
                           "wrongly.\n");
      ++failures;
    }
    if (!view::homeDotEntry(user + "/home/.SSH/config", entry, reader) ||
        (entry != user + "/Home/.SSH") || (reader != "ssh") ||
        !view::homeDotEntry(user + "/Home/.zshrc.backup", entry, reader) || !reader.empty() ||
        view::homeDotEntry(user + "/Home/notes", entry, reader) ||
        view::homeDotEntry(user + "/Home/Projects/.git/config", entry, reader)) {
      std::fprintf(stderr, "The home directory's dot entries were found wrongly.\n");
      ++failures;
    }

    std::string viewError;
    if (view::checkGrants({{"relative", false}}, viewError) ||
        view::checkGrants({{"/a/../b", false}}, viewError) ||
        view::checkGrants({{"/a", false}, {"/A", true}}, viewError) ||
        !view::checkGrants({{"/a", false}, {"/b", true}}, viewError)) {
      std::fprintf(stderr, "File grants were checked wrongly.\n");
      ++failures;
    }

    // A restriction keeps its launcher's view unless it asks for one within it.
    loader::Permissions ceiling = loader::fullAccess();
    ceiling.files = launcher;
    loader::Permissions asked = {{"logger", "vfs"}, true, false};
    loader::Permissions result;
    std::string narrowError;
    if (!loader::narrow(loader::fullAccess(), &asked, &ceiling, result, narrowError) ||
        !view::equivalent(result.files, view::canonical(launcher))) {
      std::fprintf(stderr, "A restriction without a view did not keep its launcher's.\n");
      ++failures;
    }
    asked.files = narrower;
    if (!loader::narrow(loader::fullAccess(), &asked, &ceiling, result, narrowError) ||
        !view::equivalent(result.files, view::canonical(narrower))) {
      std::fprintf(stderr, "A restriction's view within its launcher's was refused: %s.\n",
                   narrowError.c_str());
      ++failures;
    }
    asked.files = FileView{false, {{"/Desktop", true}}};
    if (loader::narrow(loader::fullAccess(), &asked, &ceiling, result, narrowError)) {
      std::fprintf(stderr, "A restriction's view wider than its launcher's was accepted.\n");
      ++failures;
    }
    asked.bounds = true;
    if (!loader::narrow(loader::fullAccess(), &asked, &ceiling, result, narrowError) ||
        !view::within(result.files, launcher) || !view::within(result.files, asked.files)) {
      std::fprintf(stderr, "A bounding view was not narrowed to its launcher's.\n");
      ++failures;
    }
    asked.bounds = false;

    // A private /tmp is made inside the launcher's, and seen, writable, at /tmp.
    asked.files = FileView{};
    asked.files.temporary = "agent";
    if (!loader::narrow(loader::fullAccess(), &asked, nullptr, result, narrowError) ||
        (result.files.temporary != "agent") || !view::writable(result.files, "/tmp/x") ||
        !view::writable(result.files, "/Volumes/x")) {
      std::fprintf(stderr, "A private /tmp was not made under full access.\n");
      ++failures;
    }
    auto inside = result;
    asked.files.temporary = "inner";
    if (!loader::narrow(loader::fullAccess(), &asked, &inside, result, narrowError) ||
        (result.files.temporary != "agent/inner")) {
      std::fprintf(stderr, "A private /tmp was not nested in its launcher's.\n");
      ++failures;
    }
    asked.files.temporary = "a/b";
    if (loader::narrow(loader::fullAccess(), &asked, nullptr, result, narrowError)) {
      std::fprintf(stderr, "A private /tmp named with a slash was accepted.\n");
      ++failures;
    }
    asked.files.temporary.clear();

    // A program without a manifest has its launcher's view.
    if (!loader::narrow(loader::fullAccess(), nullptr, &ceiling, result, narrowError) ||
        !view::equivalent(result.files, view::canonical(launcher))) {
      std::fprintf(stderr, "A program did not inherit its launcher's view.\n");
      ++failures;
    }
  }

  // A bundle names itself, provides nothing, and uses only what bundleUse gives or asks for.
  {
    auto expectBundle = [&](const char *text, bool accepted, const char *expected) {
      loader::Declaration bundle;
      std::string bundleError;
      if (!loader::parseManifest(text, bundle, bundleError)) {
        std::fprintf(stderr, "A bundle manifest did not parse: %s.\n", bundleError.c_str());
        ++failures;
        return;
      }

      if ((loader::checkBundleDeclaration(bundle, "Doom", bundleError) != accepted) ||
          (!accepted && (bundleError.find(expected) == std::string::npos))) {
        std::fprintf(stderr, "A bundle manifest was judged wrongly: %s.\n", bundleError.c_str());
        ++failures;
      }
    };

    expectBundle(R"({"program":"Doom","uses":["windows","audio"]})", true, "");
    expectBundle(R"({"program":"Doom"})", true, "");
    expectBundle(R"({"program":"DOOM"})", true, "");
    expectBundle(R"({"program":"Quake","uses":["windows"]})", false, "program");
    expectBundle(R"({"program":"Doom","services":["doom"]})", false, "services");
    expectBundle(R"({"program":"Doom","uses":["devices"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["devices:keyboard"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["windows","devices:gpu"]})", true, "");
    expectBundle(R"({"program":"Doom","jit":true})", true, "");
    expectBundle(R"({"program":"Doom","uses":["devices:display"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["volumes"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["network.*"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["driver.nvme"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["filesystem.fat"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["bar.wireless"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["loader:end"]})", false, "system");
    expectBundle(R"({"program":"Doom","application":{"launch":[{"name":"Doom"}]}})", true, "");
    expectBundle(R"({"program":"Doom","uses":["open"]})", true, "");
    expectBundle(R"({"program":"Doom","uses":["open:command"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["windows:trusted"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["policy:open"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["keys:ssh/github"]})", true, "");
    expectBundle(R"({"program":"Doom","uses":["keys:password","keys:password/example.com"]})", true,
                 "");
    expectBundle(R"({"program":"Doom","uses":["keys"]})", true, "");
    // Folders a Choose Folder dialog would refuse: those holding applications' data or within it,
    // and /Volumes, though not one volume there.
    expectBundle(R"({"program":"Doom","files":{"/Home/Doom":"write"}})", true, "");
    expectBundle(R"({"program":"Doom","files":{"/User/Games":"write"}})", true, "");
    expectBundle(R"({"program":"Doom","files":{"/Volumes/Games":"write"}})", true, "");
    expectBundle(R"({"program":"Doom","files":{"/Volumes":"read"}})", false, "every volume");
    expectBundle(R"({"program":"Doom","files":{"/volumes/":"read"}})", false, "every volume");
    expectBundle(R"({"program":"Doom","files":{"/User/State/Chromium":"read"}})", false,
                 "applications' data");
    expectBundle(R"({"program":"Doom","files":{"/user/state":"read"}})", false,
                 "applications' data");
    expectBundle(R"({"program":"Doom","files":{"/User":"read"}})", false, "applications' data");
    expectBundle(R"({"program":"Doom","files":{"/":"read"}})", false, "applications' data");

    expectBundle(R"({"program":"Doom","uses":["sockets:dev/Doom"]})", true, "");
    expectBundle(R"({"program":"Doom","uses":["sockets:dev/doom"]})", true, "");
    expectBundle(R"({"program":"Doom","uses":["sockets:dev/Quake"]})", false, "not the bundle's");
    expectBundle(R"({"program":"Doom","uses":["sockets:dev/Doom/more"]})", false,
                 "not the bundle's");
    expectBundle(R"({"program":"Doom","uses":["sockets:dev"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["sockets"]})", false, "system");

    expectBundle(R"({"program":"Doom","uses":["keys:secret","keys:secret/saves"]})", true, "");
    expectBundle(R"({"program":"Doom","uses":["keys:own"]})", true, "");
    expectBundle(R"({"program":"Doom","uses":["keys:manage"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["keys:wireless"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["keys:sshx"]})", false, "system");
    expectBundle(R"({"program":"Doom","files":{"/Home/Doom":"write"}})", true, "");
    expectBundle(R"({"program":"Doom","files":"all"})", false, "system");
    // A service or scope not named for bundles is the system's, whatever it is.
    expectBundle(R"({"program":"Doom","uses":["windows:desktop"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["logger:read"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["power"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["crashreporter"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["audio:record"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["network:tunnel"]})", true, "");
    expectBundle(R"({"program":"Doom","uses":["network:tunnels"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["network:internet","network:local","wireless"]})",
                 true, "");
    expectBundle(R"({"program":"Doom","uses":["network","stats"]})", true, "");
    expectBundle(R"({"program":"Doom","uses":["windows:bar"]})", true, "");
    expectBundle(R"({"program":"Doom","uses":["windows:screenshots"]})", false, "system");
    expectBundle(R"({"program":"Doom","uses":["windows:insert"]})", false, "system");
  }

  // What a person is asked about before an installed application has it, and what it has as
  // declared.
  {
    using loader::BundleUse;
    for (auto [entry, expected] : {
             std::pair{"windows", BundleUse::kGiven},
             std::pair{"windows:bar", BundleUse::kGiven},
             std::pair{"windows:interrupt", BundleUse::kAsked},
             std::pair{"audio", BundleUse::kGiven},
             std::pair{"open", BundleUse::kGiven},
             std::pair{"keys:ssh/github", BundleUse::kGiven},
             std::pair{"keys:password", BundleUse::kGiven},
             std::pair{"keys:secret/saves", BundleUse::kGiven},
             std::pair{"keys:secrets", BundleUse::kRefused},
             std::pair{"keys:own", BundleUse::kGiven},
             std::pair{"keys:own/one", BundleUse::kRefused},
             std::pair{"network:internet", BundleUse::kAsked},
             std::pair{"network:local", BundleUse::kAsked},
             std::pair{"network:tunnel", BundleUse::kAsked},
             std::pair{"devices:gpu", BundleUse::kGiven},
             std::pair{"devices:hid", BundleUse::kAsked},
             std::pair{"camera", BundleUse::kAsked},
             std::pair{"devices:camera", BundleUse::kRefused},
             std::pair{"microphone", BundleUse::kAsked},
             std::pair{"microphone.control", BundleUse::kRefused},
             std::pair{"devices:audio-input", BundleUse::kRefused},
             std::pair{"vms.docker", BundleUse::kAsked},
             std::pair{"vms.guests", BundleUse::kAsked},
             std::pair{"vms", BundleUse::kRefused},
             std::pair{"devices:keyboard", BundleUse::kRefused},
             std::pair{"bluetooth.passkeys", BundleUse::kGiven},
             std::pair{"bluetooth", BundleUse::kRefused},
             std::pair{"wireless", BundleUse::kAsked},
             std::pair{"sockets:dev/Doom", BundleUse::kGiven},
             std::pair{"sockets:dev", BundleUse::kRefused},
             std::pair{"keys:manage", BundleUse::kRefused},
             std::pair{"loader:signal", BundleUse::kRefused},
             std::pair{"keys:wireless", BundleUse::kRefused},
             std::pair{"network:internetx", BundleUse::kRefused},
             std::pair{"network:internet/example.com", BundleUse::kAsked},
             std::pair{"network:internet/*.example.com", BundleUse::kAsked},
             std::pair{"network:internet/com", BundleUse::kRefused},
             std::pair{"network:internet/Example.com", BundleUse::kRefused},
             std::pair{"network:internet/example.com/x", BundleUse::kRefused},
             std::pair{"network:local/example.com", BundleUse::kRefused},
         }) {
      if (loader::bundleUse(entry) != expected) {
        std::fprintf(stderr, "A bundle's use of %s was judged wrongly.\n", entry);
        ++failures;
      }
    }
  }

  // `files`: what a program sees when opened, which is "all" or paths each read or written.
  {
    loader::Declaration parsed;
    std::string parsedError;
    if (!loader::parseManifest(
            R"({"program":"Program","files":{"/Home/Music":"read","/Home/Doom":"write"}})", parsed,
            parsedError) ||
        parsed.allFiles ||
        (parsed.files !=
         std::vector<filesystem::FileGrant>{{"/Home/Music", false}, {"/Home/Doom", true}})) {
      std::fprintf(stderr, "Declared files were read wrongly: %s.\n", parsedError.c_str());
      ++failures;
    }
    if (!loader::parseManifest(R"({"program":"Program","files":"all"})", parsed, parsedError) ||
        !parsed.allFiles || !parsed.files.empty()) {
      std::fprintf(stderr, "\"files\": \"all\" was read wrongly: %s.\n", parsedError.c_str());
      ++failures;
    }
    failures += expectRefused(R"({"program":"Program","files":{"/Home":"execute"}})",
                              "\"read\" or \"write\"");
    failures += expectRefused(R"({"program":"Program","files":{"Home":"read"}})", "absolute");
    failures +=
        expectRefused(R"({"program":"Program","files":{"/Home/../etc":"read"}})", "absolute");
    failures += expectRefused(R"({"program":"Program","files":{"/Home":"read","/home":"write"}})",
                              "repeated");
    failures += expectRefused(R"({"program":"Program","files":["/Home"]})", "\"all\" or");

    // An opened program sees the system, its data directory, its bundle, what it declares, and a
    // /tmp of its own; one declaring all of it, or with no declaration, sees everything.
    namespace view = filesystem::view;
    parsed.allFiles = false;
    parsed.files = {{"/Home/Doom", true}, {"/etc", true}};
    auto opened = loader::openedView(&parsed, "Doom", "/User/Apps/Doom", true);
    auto expectView = [&](bool okay, const char *what) {
      if (!okay) {
        std::fprintf(stderr, "An opened program's view %s.\n", what);
        ++failures;
      }
    };
    expectView(!opened.full, "was the whole namespace");
    expectView(view::covered(opened, "/Desktop/Apps/Doom") &&
                   !view::writable(opened, "/Desktop/Apps/Doom"),
               "did not hold the system volume to read");
    expectView(view::writable(opened, "/User/State/Doom/Config.json") &&
                   !view::visible(opened, "/User/State/Shell"),
               "did not hold its own data directory alone");
    expectView(view::covered(opened, "/User/Apps/Doom/Manifest.json") &&
                   !view::writable(opened, "/User/Apps/Doom/Manifest.json") &&
                   !view::visible(opened, "/User/Apps/Quake"),
               "did not hold its bundle alone, to read");
    expectView(view::writable(opened, "/Home/Doom/doom.wad") &&
                   !view::visible(opened, "/Home/Mail"),
               "did not hold what it declared alone");
    expectView(view::writable(opened, "/etc/hosts") && !view::writable(opened, "/User/Settings"),
               "did not let a declaration replace a grant it starts with");
    expectView(view::writable(opened, "/dev/null") && view::writable(opened, "/tmp/file") &&
                   (opened.temporary == "app-Doom"),
               "did not hold /dev and a /tmp of its own");
    expectView(loader::openedView(nullptr, "Doom", "", true).full,
               "without a declaration was not whole");
    parsed.allFiles = true;
    expectView(loader::openedView(&parsed, "Doom", "", true).full,
               "declaring all of the namespace was not whole");

    // Only an application of its own is opened with a view of its own; any other program sees what
    // it would from a terminal. A bundle is one only where an installed one is: directly in
    // /User/Apps, named without . or ..; the Loader checks its manifest and name besides.
    parsed.allFiles = false;
    expectView(loader::openedView(&parsed, "Doom", "/User/Apps/Doom", false).full,
               "of a program that is not an application was not whole");
    expectView(loader::installedBundle("/User/Apps/Doom") &&
                   loader::installedBundle("/user/apps/Doom"),
               "was not an installed bundle's where one is, in either case");
    expectView(loader::installedProgram("/User/Apps/Doom/Doom") &&
                   !loader::installedProgram("/User/Apps/Doom/Other") &&
                   !loader::installedProgram("/User/Apps/Doom") &&
                   !loader::installedProgram("/User/Apps/Linux/Isolated/claude") &&
                   !loader::installedProgram("/User/Apps/Doom/") &&
                   !loader::installedProgram("Doom"),
               "was an installed bundle's program's by another name, or was not by its own");
    expectView(!loader::installedBundle("/Home/Build/Doom") &&
                   !loader::installedBundle("/User/Apps/Games/Doom") &&
                   !loader::installedBundle("/User/Apps/../Home/Doom"),
               "was an installed bundle's outside /User/Apps, below a bundle there or through ..");

    // The whole namespace keeps out only the system's guarded paths a program's scopes of vfs do
    // not reach: the key store, missing, and the Policy service's answers, read only.
    {
      auto plain = view::guarded({});
      auto keys = view::guarded({"keys"});
      auto both = view::guarded({"keys", "policy", "attach"});
      auto every = view::guarded({"keys", "policy", "boot"});
      expectView(!plain.full && view::writable(plain, "/User/Home/notes") &&
                     view::writable(plain, "/User/State/Doom/Settings.json") &&
                     view::writable(plain, "/User/Apps/Doom/Doom") &&
                     view::writable(plain, "/tmp/file") && view::visible(plain, "/Desktop/Apps"),
                 "of the whole namespace kept out more than the system's guarded paths");
      expectView(!view::visible(plain, "/User/State/KeyAgent/Keys.json") &&
                     !view::visible(plain, "/User/State/keyagent") &&
                     view::visible(plain, "/User/State/Policy/Approvals.json") &&
                     !view::writable(plain, "/User/State/Policy/Approvals.json"),
                 "of the whole namespace showed the key store or let the answers be written");
      expectView(
          view::visible(keys, "/User/State/KeyAgent/Keys.json") &&
              view::writable(keys, "/User/State/KeyAgent/Keys.json") &&
              !view::writable(keys, "/User/State/Policy/Approvals.json"),
          "of the whole namespace with vfs:keys kept the store out or let answers be written");
      // The boot partitions' mounts come and go, so the namespace guards them as they do: without
      // vfs:boot the view is never whole.
      expectView(!both.full && view::writable(both, "/Volumes/BOOT/EFI/BOOT/Kernel") &&
                     view::writable(both, "/User/State/Policy/Approvals.json"),
                 "of the whole namespace reaching every guarded path but vfs:boot was not the "
                 "whole namespace in a view");
      expectView(every.full, "of the whole namespace reaching every guarded path was not whole");

      // The key store is taken out of a mounted snapshot of the user volume, from the whole
      // namespace and from a grant of the snapshot or of the store in it.
      const std::string snapshot = "/Volumes/Data (before)";
      auto stores = view::hiddenAt(snapshot);
      auto without = view::hide(filesystem::FileView{}, stores);
      expectView(!without.full && !view::visible(without, snapshot + "/State/KeyAgent/Keys.json") &&
                     !view::visible(without, "/volumes/data (before)/state/keyagent") &&
                     view::visible(without, snapshot + "/State/Doom/Settings.json") &&
                     view::writable(without, "/User/Home/notes"),
                 "of the whole namespace showed the key store in a snapshot or lost what is beside "
                 "it");
      auto given = view::hide(
          filesystem::FileView{false, {{snapshot, false}, {stores.front(), false}}}, stores);
      expectView(!view::visible(given, stores.front()) &&
                     view::visible(given, snapshot + "/Home/notes"),
                 "of a snapshot showed the key store in it or lost what is beside it");
      expectView(view::withheldIn(snapshot, "/") && view::withheldIn(snapshot, snapshot) &&
                     view::withheldIn(snapshot, "/volumes/data (BEFORE)/state") &&
                     view::withheldIn(snapshot, snapshot + "/State/Doom/Saves") &&
                     view::withheldIn(snapshot, snapshot + "/Home") &&
                     !view::withheldIn(snapshot, snapshot + "/Home/Documents") &&
                     !view::withheldIn(snapshot, "/Volumes/Data") &&
                     !view::withheldIn(snapshot, "/User/Home"),
                 "of folders to give in a snapshot was judged wrongly");
      expectView(view::hide(filesystem::FileView{}, {}).full, "with nothing to hide was not whole");

      // Without vfs:boot, nothing on a boot partition's mount is written, however a grant names it,
      // while what is beside it is as before.
      const std::vector<std::string> boot = {"/Volumes/BOOT"};
      auto guarded = view::guardMounts(plain, boot);
      expectView(!view::writable(guarded, "/Volumes/BOOT/EFI/BOOT/Kernel") &&
                     view::visible(guarded, "/Volumes/BOOT/EFI/BOOT/Kernel") &&
                     !view::writable(guarded, "/volumes/boot") &&
                     view::writable(guarded, "/Volumes/BOOTS/file") &&
                     view::writable(guarded, "/User/Home/notes") &&
                     !view::visible(guarded, "/User/State/KeyAgent/Keys.json"),
                 "of the whole namespace guarding a boot partition let it be written or changed "
                 "what is beside it");
      filesystem::FileView granted{false, {{"/Desktop", false}, {"/Volumes/BOOT/EFI", true}}};
      auto confined = view::guardMounts(granted, boot);
      expectView(!view::writable(confined, "/Volumes/BOOT/EFI/DesktopOS/CommandLine.txt") &&
                     view::visible(confined, "/Volumes/BOOT/EFI/DesktopOS/CommandLine.txt") &&
                     !view::visible(confined, "/Volumes/BOOT/startup.nsh"),
                 "of a confined view guarding a boot partition let a grant there be written or "
                 "showed more than it granted");
      // A file a person chose, and allowed on the trusted path, is written, and nothing beside it.
      filesystem::FileView chosen{
          false,
          {{"/Desktop", false},
           {"/Volumes/BOOT/EFI", true},
           {"/Volumes/BOOT/EFI/DesktopOS/CommandLine.txt", true, false, true}}};
      auto allowed = view::guardMounts(chosen, boot);
      expectView(view::writable(allowed, "/Volumes/BOOT/EFI/DesktopOS/CommandLine.txt") &&
                     !view::writable(allowed, "/Volumes/BOOT/EFI/DesktopOS/Kernel") &&
                     !view::writable(allowed, "/Volumes/BOOT/EFI/DesktopOS/CommandLine.txt.new"),
                 "of a confined view guarding a boot partition refused the file a person chose "
                 "or let more be written");
      expectView(view::guardMounts(granted, {}) == view::canonical(granted) &&
                     !view::guardMounts(filesystem::FileView(), boot).full,
                 "guarding no boot partition changed a view, or a whole one stayed whole");
    }

    // Widening adds grants, each replacing whatever was at its path, and leaves a whole view be.
    auto widened = view::widen(opened, {{"/Home/Mail/letter", false}, {"/Home/Doom", false}});
    expectView(view::covered(widened, "/Home/Mail/letter") &&
                   !view::visible(widened, "/Home/Mail/other") &&
                   !view::writable(widened, "/Home/Doom/doom.wad"),
               "was not widened as asked");
    expectView(view::widen(filesystem::FileView(), {{"/Home", false}}).full,
               "seeing everything was narrowed by widening");

    // Files passed on are given as the program passing them sees them: wholly within its view or
    // not at all, writable only where it may write, with what it reads or does not see below them
    // kept so.
    filesystem::FileView giver{
        false,
        {{"/Home", true}, {"/Home/Mail", false}, {"/Home/Secret", false, true}, {"/Music", false}},
        "giver"};
    std::vector<filesystem::FileGrant> passed{{"/Home", true}, {"/Music/song", true}};
    expectView(view::seenBy(giver, passed), "of a program passing files it sees refused them");
    auto given = view::widen(filesystem::FileView{false, {}, {}}, passed);
    expectView(view::writable(given, "/Home/notes") && !view::writable(given, "/Home/Mail/a") &&
                   view::covered(given, "/Home/Mail/a") && !view::visible(given, "/Home/Secret") &&
                   view::covered(given, "/Music/song") && !view::writable(given, "/Music/song") &&
                   !view::visible(given, "/Music/other"),
               "passed on was not as the program passing it sees it");
    std::vector<filesystem::FileGrant> unseen{{"/Home/a", false}, {"/Pictures", false}};
    expectView(!view::seenBy(giver, unseen) && (unseen.size() == 2) &&
                   (unseen[1].path == "/Pictures"),
               "passed on by a program that does not see it was given, or changed");
    std::vector<filesystem::FileGrant> partly{{"/", false}};
    expectView(!view::seenBy(giver, partly),
               "passed on whole by a program that sees part was given");
    std::vector<filesystem::FileGrant> anything{{"/Pictures", true}};
    expectView(view::seenBy(filesystem::FileView(), anything) && anything.front().write,
               "passed on by a program seeing everything was not given as asked");
  }

  // An approval narrows an application's declaration to what a person approved of it: of the uses
  // a person is asked about, those it names, and folders, read only where only reading was
  // approved. What is not asked about, jit among it, is left.
  {
    loader::Declaration declared;
    declared.program = "Doom";
    declared.uses = {"windows", "network:internet", "wireless", "network:local"};
    declared.jit = true;
    declared.files = {{"/Home/Doom", true}, {"/Music", false}, {"/Pictures", true}};
    loader::Approval approval{{"wireless", "audio", "network:local"},
                              {{"/Home/Doom", false}, {"/Pictures", true}, {"/Videos", true}}};
    auto narrowed = loader::approved(declared, approval);
    auto expected = declared;
    expected.uses = {"windows", "wireless", "network:local"};
    expected.files = {{"/Home/Doom", false}, {"/Pictures", true}};
    if (narrowed != expected) {
      std::fprintf(stderr, "An approval did not narrow a declaration to what it approves.\n");
      ++failures;
    }
    auto empty = loader::approved(declared, {});
    if ((empty.uses != std::vector<std::string>{"windows"}) || !empty.jit || empty.files.size()) {
      std::fprintf(stderr, "An empty approval left more than what is not asked about.\n");
      ++failures;
    }
  }

  // The media section, like the application section: parseManifest reads nothing inside it, and
  // parseMedia is strict.
  {
    loader::Declaration ignored;
    std::string error;
    if (!loader::parseManifest(R"({"program":"Codecs","media":{"reads":7}})", ignored, error)) {
      std::fprintf(stderr, "parseManifest read inside the media section: %s.\n", error.c_str());
      ++failures;
    }
    loader::Media media;
    if (!loader::parseMedia(
            R"({"program":"Codecs","media":{"reads":["video/x-msvideo"],"decodes":["ac3","dts"]}})",
            media, error) ||
        media.reads != std::vector<std::string>{"video/x-msvideo"} ||
        media.decodes != std::vector<std::string>{"ac3", "dts"}) {
      std::fprintf(stderr, "A media section was read wrongly: %s.\n", error.c_str());
      ++failures;
    }
    if (!loader::parseMedia(R"({"program":"Codecs"})", media, error) || !media.empty()) {
      std::fprintf(stderr, "A manifest without a media section was refused.\n");
      ++failures;
    }
    for (auto [text, expected] : std::initializer_list<std::pair<std::string_view, const char *>>{
             {R"({"media":[]})", "is an object"},
             {R"({"media":{"plays":[]}})", "unknown media key"},
             {R"({"media":{"reads":"video/x-msvideo"}})", "list of names"},
             {R"({"media":{"decodes":["ac3","ac3"]}})", "twice"},
             {R"({"media":{"decodes":[""]}})", "not text"},
         }) {
      loader::Media refused;
      if (loader::parseMedia(text, refused, error) || error.find(expected) == std::string::npos) {
        std::fprintf(stderr, "A media section was judged wrongly (%s), expecting \"%s\".\n",
                     error.c_str(), expected);
        ++failures;
      }
    }
  }

  // The tunnel section, the same way.
  {
    loader::Declaration ignored;
    std::string error;
    if (!loader::parseManifest(R"({"program":"Vpn","tunnel":7})", ignored, error)) {
      std::fprintf(stderr, "parseManifest read inside the tunnel section: %s.\n", error.c_str());
      ++failures;
    }
    loader::Tunnel tunnel;
    if (!loader::parseTunnel(R"({"program":"Vpn","tunnel":{"arguments":["run",""]}})", tunnel,
                             error) ||
        !tunnel.provided || (tunnel.arguments != std::vector<std::string>{"run", ""})) {
      std::fprintf(stderr, "A tunnel section was read wrongly: %s.\n", error.c_str());
      ++failures;
    }
    if (!loader::parseTunnel(R"({"program":"Vpn","tunnel":{}})", tunnel, error) ||
        !tunnel.provided || !tunnel.arguments.empty() ||
        !loader::parseTunnel(R"({"program":"Vpn"})", tunnel, error) || tunnel.provided) {
      std::fprintf(stderr, "An empty or absent tunnel section was read wrongly: %s.\n",
                   error.c_str());
      ++failures;
    }
    for (auto [text, expected] : std::initializer_list<std::pair<std::string_view, const char *>>{
             {R"({"tunnel":true})", "is an object"},
             {R"({"tunnel":{"name":"Vpn"}})", "unknown tunnel key"},
             {R"({"tunnel":{"arguments":"run"}})", "array of strings"},
             {R"({"tunnel":{"arguments":["a\nb"]}})", "control character"},
         }) {
      if (loader::parseTunnel(text, tunnel, error) || error.find(expected) == std::string::npos ||
          tunnel.provided) {
        std::fprintf(stderr, "A tunnel section was judged wrongly (%s), expecting \"%s\".\n",
                     error.c_str(), expected);
        ++failures;
      }
    }
  }

  // The linux section, the same way, and what a bundle with one may declare beside it.
  {
    loader::Declaration ignored;
    std::string error;
    if (!loader::parseManifest(R"({"program":"Tool","linux":7})", ignored, error)) {
      std::fprintf(stderr, "parseManifest read inside the linux section: %s.\n", error.c_str());
      ++failures;
    }
    loader::LinuxTool tool;
    if (!loader::parseLinuxTool(
            R"({"program":"Tool","linux":{"image":"node:22","command":["npx","tool",""]}})", tool,
            error) ||
        !tool.provided || (tool.image != "node:22") ||
        (tool.command != std::vector<std::string>{"npx", "tool", ""})) {
      std::fprintf(stderr, "A linux section was read wrongly: %s.\n", error.c_str());
      ++failures;
    }
    if (!tool.desktop.empty() ||
        !loader::parseLinuxTool(R"({"linux":{"image":"a","command":["b"],"desktop":"Inspect"}})",
                                tool, error) ||
        (tool.desktop != "Inspect")) {
      std::fprintf(stderr, "A linux section's profile was read wrongly: %s.\n", error.c_str());
      ++failures;
    }
    if (!loader::parseLinuxTool(R"({"program":"Tool"})", tool, error) || tool.provided) {
      std::fprintf(stderr, "An absent linux section was read wrongly: %s.\n", error.c_str());
      ++failures;
    }
    for (auto [text, expected] : std::initializer_list<std::pair<std::string_view, const char *>>{
             {R"({"linux":true})", "is an object"},
             {R"({"linux":{"image":"a","command":["b"],"name":"c"}})", "unknown linux key"},
             {R"({"linux":{"image":"a"}})", "needs an"},
             {R"({"linux":{"command":["b"]}})", "needs an"},
             {R"({"linux":{"image":"a","command":[]}})", "needs an"},
             {R"({"linux":{"image":"a","command":[""]}})", "needs an"},
             {R"({"linux":{"image":"a","command":"b"}})", "array of strings"},
             {R"({"linux":{"image":"a\nb","command":["b"]}})", "control character"},
             {R"({"linux":{"image":"http://a/b","command":["b"]}})", "without encryption"},
             {R"({"linux":{"image":"a","command":["b"],"desktop":"Diagnose"}})", "is \"Inspect\""},
             {R"({"linux":{"image":"a","command":["b"],"desktop":true}})", "is \"Inspect\""},
         }) {
      if (loader::parseLinuxTool(text, tool, error) || error.find(expected) == std::string::npos ||
          tool.provided) {
        std::fprintf(stderr, "A linux section was judged wrongly (%s), expecting \"%s\".\n",
                     error.c_str(), expected);
        ++failures;
      }
    }

    for (
        auto [text, expected] : std::initializer_list<std::pair<std::string_view, const char *>>{
            {R"({"program":"Tool","uses":["windows","windows:interrupt","windows:bar","audio","open",
                  "power.hold","devices:gpu",
                  "network","network:local","network:internet","network:internet/example.com"],
                  "files":{"/Home/Tool":"write"},"application":{"launch":[{"name":"Tool"}]}})",
             ""},
            {R"({"program":"Tool","uses":["keys:ssh"]})", "keys:ssh"},
            {R"({"program":"Tool","uses":["network:tunnel"]})", "network:tunnel"},
            {R"({"program":"Tool","uses":["vms:inspect"]})", "vms:inspect"},
            {R"({"program":"Tool","jit":true})", "jit"},
            {R"({"program":"Tool","application":{"opens":{"types":["text/plain"]}}})", "opens"},
            {R"({"program":"Tool","application":{"instances":"single"}})", "single instance"},
            {R"({"program":"Tool","media":{"decodes":["ac3"]}})", "media"},
            {R"({"program":"Tool","tunnel":{}})", "tunnel"},
        }) {
      loader::Declaration declaration;
      loader::Application application;
      loader::Media media;
      loader::Tunnel tunnel;
      error.clear();
      auto parsed = loader::parseManifest(text, declaration, error) &&
                    loader::parseApplication(text, application, error) &&
                    loader::parseMedia(text, media, error) &&
                    loader::parseTunnel(text, tunnel, error);
      auto allowed =
          parsed && loader::checkLinuxTool(declaration, application, media, tunnel, error);
      if (!parsed || (allowed != (*expected == '\0')) ||
          (!allowed && error.find(expected) == std::string::npos)) {
        std::fprintf(stderr, "A Linux tool's manifest was judged wrongly (%s), expecting \"%s\".\n",
                     error.c_str(), expected);
        ++failures;
      }
    }
  }

  // The application section: parseManifest knows the key and reads nothing inside it, so a mistake
  // there leaves the declaration valid; parseApplication is strict.
  {
    loader::Declaration ignored;
    std::string ignoredError;
    if (!loader::parseManifest(R"({"program":"Program","application":{"launch":7}})", ignored,
                               ignoredError)) {
      std::fprintf(stderr, "parseManifest read inside the application section: %s.\n",
                   ignoredError.c_str());
      ++failures;
    }

    loader::Application application;
    std::string applicationError;
    if (!loader::parseApplication(R"({"program":"Program","uses":["windows"]})", application,
                                  applicationError) ||
        !application.launch.empty()) {
      std::fprintf(stderr, "A manifest without an application section was refused.\n");
      ++failures;
    }

    if (!loader::parseApplication(
            R"({"program":"Settings","application":{"launch":[
                 {"name":"Settings","keywords":["preferences"],"icon":"settings"},
                 {"name":"Display Settings","arguments":["display",""]}]}})",
            application, applicationError) ||
        (application.launch.size() != 2) || (application.launch[0].name != "Settings") ||
        (application.launch[0].keywords != std::vector<std::string>{"preferences"}) ||
        (application.launch[0].icon != "settings") ||
        (application.launch[1].arguments != std::vector<std::string>{"display", ""}) ||
        !application.launch[1].icon.empty()) {
      std::fprintf(stderr, "An application section was read wrongly: %s.\n",
                   applicationError.c_str());
      ++failures;
    }

    auto expectApplicationRefused = [&](std::string_view text, const char *expected) {
      loader::Application refused;
      std::string error;
      if (loader::parseApplication(text, refused, error) ||
          (error.find(expected) == std::string::npos) || !refused.launch.empty() ||
          !refused.name.empty()) {
        std::fprintf(stderr, "An application section was judged wrongly (%s), expecting \"%s\".\n",
                     error.c_str(), expected);
        ++failures;
      }
    };

    expectApplicationRefused(R"({"application":[]})", "is an object");
    expectApplicationRefused(R"({"application":{}})", "declares nothing");
    expectApplicationRefused(R"({"application":{"launch":[],"associations":[]}})", "unknown");
    expectApplicationRefused(R"({"application":{"launch":[]}})", "non-empty");
    expectApplicationRefused(R"({"application":{"launch":[{}]}})", "required");
    expectApplicationRefused(R"({"application":{"launch":[{"name":""}]}})", "empty");
    expectApplicationRefused(R"({"application":{"launch":[{"name":"A","keyword":["b"]}]}})",
                             "unknown launch entry key");
    expectApplicationRefused(R"({"application":{"launch":[{"name":"A"},{"name":"A"}]}})",
                             "repeated");
    expectApplicationRefused(R"({"application":{"launch":[{"name":"A\nB"}]}})", "control");
    expectApplicationRefused(R"({"application":{"launch":[{"name":"A","arguments":["\u0000"]}]}})",
                             "control");
    expectApplicationRefused(R"({"application":{"launch":[{"name":"A","keywords":[""]}]}})",
                             "empty");
    expectApplicationRefused(R"({"application":{"launch":[{"name":"A","icon":"Settings"}]}})",
                             "lower-case");
    expectApplicationRefused(R"({"application":{"launch":[{"name":"A","arguments":"x"}]}})",
                             "array");

    std::string longName(loader::LaunchEntry::kMaximumName + 1, 'x');
    expectApplicationRefused(R"({"application":{"launch":[{"name":")" + longName + R"("}]}})",
                             "longer");

    std::string many;
    for (size_t index = 0; index <= loader::LaunchEntry::kMaximumEntries; ++index) {
      many += (index ? "," : "") + std::string(R"({"name":")") + std::to_string(index) + R"("})";
    }
    expectApplicationRefused(R"({"application":{"launch":[)" + many + "]}}", "more than");

    // Reasons, for the review sheet, keyed by what they explain.
    if (!loader::parseApplication(
            R"({"application":{"reasons":{"network:internet":"Downloads levels","jit":"Runs mods"}}})",
            application, applicationError) ||
        !application.launch.empty() ||
        (application.reasons !=
         std::vector<std::pair<std::string, std::string>>{{"network:internet", "Downloads levels"},
                                                          {"jit", "Runs mods"}})) {
      std::fprintf(stderr, "Reasons were read wrongly: %s.\n", applicationError.c_str());
      ++failures;
    }
    // A name for people, which may be all the section declares, and which the program is shown by
    // before its first launch entry's name or its own.
    if (!loader::parseApplication(R"({"application":{"name":"Tailscale"}})", application,
                                  applicationError) ||
        (application.name != "Tailscale") || !application.launch.empty() ||
        (loader::shownName(application, "tailscale") != "Tailscale")) {
      std::fprintf(stderr, "A name was read wrongly: %s.\n", applicationError.c_str());
      ++failures;
    }
    {
      loader::Application unnamed;
      unnamed.launch.push_back({.name = "Notes"});
      if ((loader::shownName(unnamed, "notes") != "Notes") ||
          (loader::shownName({}, "notes") != "notes")) {
        std::fprintf(stderr, "A program without a name was shown by the wrong one.\n");
        ++failures;
      }
    }
    expectApplicationRefused(R"({"application":{"name":""}})", "empty");
    expectApplicationRefused(R"({"application":{"name":"A\nB"}})", "control");
    expectApplicationRefused(R"({"application":{"name":7}})", "string");
    expectApplicationRefused(R"({"application":{"name":")" + longName + R"("}})", "longer");
    expectApplicationRefused(R"({"application":{"name":"A","launch":[]}})", "non-empty");

    expectApplicationRefused(R"({"application":{"reasons":{}}})", "at most");
    expectApplicationRefused(R"({"application":{"reasons":{"jit":""}}})", "empty");
    expectApplicationRefused(R"({"application":{"reasons":{"":"Why"}}})", "key is empty");
    expectApplicationRefused(R"({"application":{"reasons":{"jit":"A\nB"}}})", "control");

    // How many instances may run, multiple unless a manifest says single.
    if (!loader::parseApplication(
            R"({"application":{"instances":"single","launch":[{"name":"A"}]}})", application,
            applicationError) ||
        !application.single ||
        !loader::parseApplication(R"({"application":{"instances":"multiple"}})", application,
                                  applicationError) ||
        application.single ||
        !loader::parseApplication(R"({"application":{"launch":[{"name":"A"}]}})", application,
                                  applicationError) ||
        application.single) {
      std::fprintf(stderr, "Instances were read wrongly: %s.\n", applicationError.c_str());
      ++failures;
    }
    expectApplicationRefused(R"({"application":{"instances":"one"}})", "\"single\" or");
    expectApplicationRefused(R"({"application":{"instances":true}})", "\"single\" or");

    // A single instance claims itself through the Open service, so it declares `open`.
    {
      loader::Declaration declared;
      std::string why;
      loader::Application single;
      single.single = true;
      declared.uses = {"windows"};
      auto refused = !loader::checkInstances(declared, single, why) &&
                     (why.find("`open`") != std::string::npos);
      declared.uses = {"windows", "open:command"};
      if (!refused || !loader::checkInstances(declared, single, why)) {
        std::fprintf(stderr, "A single instance's need for `open` was judged wrongly.\n");
        ++failures;
      }
    }

    // What the program opens, by type and by URL scheme, checked as names only.
    if (!loader::parseApplication(
            R"({"application":{"opens":{"types":["text/html","image/*"],"schemes":["https"]}}})",
            application, applicationError) ||
        (application.opens.types != std::vector<std::string>{"text/html", "image/*"}) ||
        (application.opens.schemes != std::vector<std::string>{"https"})) {
      std::fprintf(stderr, "What a program opens was read wrongly: %s.\n",
                   applicationError.c_str());
      ++failures;
    }
    expectApplicationRefused(R"({"application":{"opens":{}}})", "naming types");
    expectApplicationRefused(R"({"application":{"opens":{"files":["text/plain"]}}})",
                             "unknown opens key");
    expectApplicationRefused(R"({"application":{"opens":{"types":[]}}})", "non-empty");
    expectApplicationRefused(R"({"application":{"opens":{"types":["Text/Plain"]}}})",
                             "not written");
    expectApplicationRefused(R"({"application":{"opens":{"types":["text"]}}})", "not written");
    expectApplicationRefused(R"({"application":{"opens":{"schemes":["https:"]}}})", "not written");
    expectApplicationRefused(R"({"application":{"opens":{"types":["text/plain","text/plain"]}}})",
                             "repeated");

    // The extensions of related files, lower-case letters and digits without the dot.
    if (!loader::parseApplication(
            R"({"application":{"opens":{"types":["video/*"],"related":["srt","ass","vtt"]}}})",
            application, applicationError) ||
        (application.opens.related != std::vector<std::string>{"srt", "ass", "vtt"})) {
      std::fprintf(stderr, "The related files a program opens were read wrongly: %s.\n",
                   applicationError.c_str());
      ++failures;
    }
    expectApplicationRefused(R"({"application":{"opens":{"related":[".srt"]}}})", "not written");
    expectApplicationRefused(R"({"application":{"opens":{"related":["SRT"]}}})", "not written");
    expectApplicationRefused(R"({"application":{"opens":{"related":["srt","srt"]}}})", "repeated");
    expectApplicationRefused(R"({"application":{"opens":{"related":["abcdefghijklmnopq"]}}})",
                             "not written");
  }

  // What no program in a remote session reaches. See library/loader.md#remote-sessions.
  for (const char *service : {"camera", "microphone", "microphone.control"}) {
    if (!loader::withheldRemotely(service)) {
      std::fprintf(stderr, "%s was not withheld from remote sessions.\n", service);
      ++failures;
    }
  }
  if (loader::withheldRemotely("windows") || loader::withheldRemotely("audio")) {
    std::fprintf(stderr, "A remote session was refused more than cameras and microphones.\n");
    ++failures;
  }

  std::vector<loader::Declaration> declarations;
  std::string error;
  if (!loader::addDeclaration(declaration("First", "first"), declarations, error)) {
    std::fprintf(stderr, "The first declaration was refused: %s.\n", error.c_str());
    ++failures;
  }

  if (loader::addDeclaration(declaration("First", "second"), declarations, error) ||
      (error.find("program") == std::string::npos)) {
    std::fprintf(stderr, "A duplicate program was not refused.\n");
    ++failures;
  }

  if (loader::addDeclaration(declaration("FIRST", "second"), declarations, error) ||
      (error.find("program") == std::string::npos)) {
    std::fprintf(stderr, "A program differing only in case was not refused.\n");
    ++failures;
  }

  if (loader::addDeclaration(declaration("Second", "first"), declarations, error) ||
      (error.find("service") == std::string::npos)) {
    std::fprintf(stderr, "A duplicate service was not refused.\n");
    ++failures;
  }

  if ((declarations.size() != 1) ||
      !loader::addDeclaration(declaration("Second", "second"), declarations, error)) {
    std::fprintf(stderr, "A non-conflicting declaration was refused.\n");
    ++failures;
  }

  return failures;
}
} // namespace
} // namespace desktop::loader

int main() { return desktop::loader::run(); }
