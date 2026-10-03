/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Service manifest tests
 **********************************************************/
#include "manifest.h"

#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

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
} // namespace

int main() {
  int failures = 0;
  failures += expectManifest(R"({"program":"Program","services":["service"]})",
                             desktop::SystemRights::kNone);
  constexpr char kBounded[] = "{\"program\":\"Program\",\"services\":[\"service\"]}trailing";
  failures += expectManifest(std::string_view(kBounded, sizeof(kBounded) - sizeof("trailing")),
                             desktop::SystemRights::kNone);
  failures += expectManifest(R"({"program":"Program","services":["service"],"system":[]})",
                             desktop::SystemRights::kNone);
  failures += expectManifest(
      R"({"program":"Program","services":["service"],"system":["physical-memory","contiguous-memory","scatter-memory"]})",
      desktop::SystemRights::kCreatePhysicalPageset |
          desktop::SystemRights::kCreateContiguousPageset |
          desktop::SystemRights::kCreateScatterPageset);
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
      R"({"program":"Program","services":["service"],"devices":["dt:virtio,mmio","pci:1af4:1001"],"class":"block"})");

  {
    loader::Declaration driver;
    std::string dmaError;
    if (!loader::parseManifest(
            R"({"program":"Program","services":["service"],"devices":["dt:x"],"class":"c","dma":0})",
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
            R"({"program":"Program","services":["service"],"devices":["dt:x"],"class":"c","dma":4194304})",
            driver, dmaError) ||
        driver.dmaSize != loader::Declaration::kMaximumDmaSize) {
      std::fprintf(stderr, "A 4 MB DMA driver manifest was not preserved: %s.\n", dmaError.c_str());
      ++failures;
    }
  }

  failures += expectRefused(
      R"({"program":"Program","services":["service"],"devices":["dt:x"],"class":"c","dma":4097})",
      "power of two");
  failures += expectRefused(
      R"({"program":"Program","services":["service"],"devices":["dt:x"],"class":"c","dma":8388608})",
      "4 MB");
  failures += expectRefused(R"({"program":"Program","services":["service"],"dma":0})", "driver");

  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"devices":"dt:x"})", "array");
  failures += expectRefused(
      R"({"program":"Program","services":["service"],"devices":[1],"class":"c"})", "strings");
  failures += expectRefused(
      R"({"program":"Program","services":["service"],"devices":["dt:x","dt:x"],"class":"c"})",
      "repeated");

  // An identifier with no namespace matches nothing, which would be a driver that quietly never
  // binds rather than one that was written wrong.
  failures += expectRefused(
      R"({"program":"Program","services":["service"],"devices":["virtio,mmio"],"class":"c"})",
      "namespace");

  // A file system names the formats it reads. That is not what matches it to a volume (every file
  // system is asked to recognise a volume's first block), so unlike `devices` nothing else has to
  // be declared with it.
  failures +=
      expectFileSystem(R"({"program":"Program","services":["service"],"filesystems":["fat"]})");

  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"filesystems":"fat"})", "array");
  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"filesystems":[1]})", "strings");
  failures += expectRefused(
      R"({"program":"Program","services":["service"],"filesystems":["fat","fat"]})", "repeated");

  failures += expectRefused(R"({"program":"Program","services":["service"],"devices":["dt:x"]})",
                            "together");
  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"class":"block"})", "together");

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

  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"start":true})", "demand");
  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"start":"later"})", "demand");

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
