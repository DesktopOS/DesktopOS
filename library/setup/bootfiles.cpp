/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A build's files on an EFI system partition
 *   Desktop Setup Library
 **********************************************************/
#include "bootfiles.h"

#include "digest.h"

#include <algorithm>
#include <base/system/system.h>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <desktop/boot_archive.h>
#include <desktop/command_line.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace desktop::setup {
namespace {

namespace fs = std::filesystem;

constexpr const char *kSealPath = "/Desktop/System/System.seal";
constexpr const char *kCommandLineFile = "CommandLine.txt";

// The longest command line the loader passes on whole. See library/commandline.md#kernel-interface.
constexpr size_t kCommandLineLimit = kCommandLineCapacity - 1;

// The boot counter an install leaves beside the build, which the loader lowers on every boot and
// confirmBoot() removes once the desktop is up; and the directory beside it that keeps the build it
// replaced, which the loader starts instead when the count runs out. See
// kernel/boot.md#falling-back.
constexpr const char *kTriesFile = "Tries";
constexpr const char *kTries = "3\n";
constexpr const char *kPreviousSuffix = ".previous";

void trimEnd(std::string &text) {
  while (!text.empty() && isspace(static_cast<unsigned char>(text.back()))) {
    text.pop_back();
  }
}

// A one-line file, such as CommandLine.txt, without the white space it ends with. False if it
// cannot be read.
bool readText(const std::string &path, std::string &into) {
  std::vector<uint8_t> contents;
  if (!readWhole(path, contents)) {
    return false;
  }
  into.assign(contents.begin(), contents.end());
  trimEnd(into);
  return true;
}

std::vector<uint8_t> lineOf(const std::string &text) {
  std::vector<uint8_t> contents(text.begin(), text.end());
  contents.push_back('\n');
  return contents;
}

// Writes a file whole, flushes it to its volume and reads it back.
bool writeFile(const std::string &path, const std::vector<uint8_t> &contents, Report &report) {
  auto descriptor = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (descriptor < 0) {
    return report.fail("creating %s failed: %s", path.c_str(), strerror(errno));
  }

  size_t done = 0;
  while (done < contents.size()) {
    auto wrote = write(descriptor, contents.data() + done, contents.size() - done);
    if (wrote <= 0) {
      report.fail("writing %s failed: %s", path.c_str(), strerror(errno));
      close(descriptor);
      return false;
    }
    done += static_cast<size_t>(wrote);
  }

  auto synced = fsync(descriptor) == 0;
  auto closed = close(descriptor) == 0;
  if (!synced || !closed) {
    return report.fail("flushing %s failed: %s", path.c_str(), strerror(errno));
  }

  std::vector<uint8_t> check;
  if (!readWhole(path, check) || (check != contents)) {
    return report.fail("%s did not read back as written", path.c_str());
  }
  return true;
}

// Puts the build written in `fresh` in place of the one in `installed`, keeping that one beside it
// as the previous build for the loader to fall back to. Unless it is still counting its boots: it
// has not reached the desktop, so the previous build it replaced is kept instead. FAT's rename does
// not replace, so the installed directory steps aside first; between the two renames there is
// none, and the firmware moves on to its next boot entry.
bool replaceBuild(const std::string &installed, const std::string &fresh, Report &report) {
  std::error_code error;
  auto previous = installed + kPreviousSuffix;
  if (fs::exists(installed, error)) {
    if (fs::exists(installed + "/" + kTriesFile, error)) {
      report.done("%s has not reached the desktop, so it is dropped%s", installed.c_str(),
                  fs::exists(previous, error) ? (" and " + previous + " kept").c_str() : "");
      fs::remove_all(installed, error);
    } else {
      fs::remove_all(previous, error);
      if (!error) {
        fs::rename(installed, previous, error);
      }
    }
    if (error) {
      return report.fail("moving %s aside failed: %s", installed.c_str(), error.message().c_str());
    }
  }

  fs::rename(fresh, installed, error);
  if (error) {
    return report.fail("renaming %s failed: %s. The previous build is in %s", fresh.c_str(),
                       error.message().c_str(), previous.c_str());
  }
  report.done("%s written, counting %c boots", installed.c_str(), kTries[0]);
  return true;
}

// The text of a GUID as a GPT entry stores it, as the partition layer writes one.
std::string guidText(const uint8_t *guid) {
  static constexpr unsigned kOrder[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
  std::string text;
  for (unsigned at = 0; at < 16; ++at) {
    if (at == 4 || at == 6 || at == 8 || at == 10) {
      text += '-';
    }
    text += hex(guid + kOrder[at], 1);
  }
  return text;
}

bool notWritable(const Loader &loader, Report &report) {
  return report.fail("the partition this boot's loader came from, %s, is not mounted as a writable "
                     "FAT volume",
                     loader.partition.c_str());
}
} // namespace

bool readWhole(const std::string &path, std::vector<uint8_t> &into) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return false;
  }
  into.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return !file.bad();
}

std::string archiveSeal(const std::vector<uint8_t> &contents) {
  BootArchive archive(contents.data(), contents.size());
  BootArchive::File seal;
  if (!archive || !archive.find(kSealPath, seal)) {
    return {};
  }

  std::string text(static_cast<const char *>(seal.data), seal.size);
  trimEnd(text);
  return lower(text);
}

std::string archiveSeal(const std::string &path) {
  std::vector<uint8_t> contents;
  return readWhole(path, contents) ? archiveSeal(contents) : std::string();
}

Installed readInstalled(const std::string &root) {
  Installed installed;
  auto directory = root + "/" + kInstallDirectory;
  std::error_code error;
  installed.seal = archiveSeal(directory + "/" + kBootFiles[kArchive]);
  installed.foreign = !kUsesBootEntries && installed.seal.empty() &&
                      fs::exists(directory + "/" + kLoaderFile, error);
  installed.counting = fs::exists(directory + "/" + kTriesFile, error);
  installed.previousSeal = archiveSeal(directory + kPreviousSuffix + "/" + kBootFiles[kArchive]);
  (void)readText(directory + "/" + kSourceFile, installed.source);
  installed.hasCommandLine = readText(directory + "/" + kCommandLineFile, installed.commandLine);
  return installed;
}

bool holdsBootFiles(const std::string &root, const BootFileDigests &digests) {
  for (size_t index = 0; index < kBootFileCount; ++index) {
    std::vector<uint8_t> contents;
    auto path = root + "/" + kInstallDirectory + "/" + kBootFiles[index];
    if (!readWhole(path, contents) || (sha256(contents) != digests[index])) {
      return false;
    }
  }
  return true;
}

bool recordSource(const std::string &root, const std::string &source, Report &report) {
  auto path = root + "/" + kInstallDirectory + "/" + kSourceFile;
  if (!writeFile(path, lineOf(source), report)) {
    return false;
  }
  report.done("%s records it as where updates come from", path.c_str());
  return true;
}

bool checkCommandLine(const std::string &line, Report &report) {
  if (line.find_first_of("\r\n") != std::string::npos) {
    return report.fail("a command line is one line");
  }
  if (line.size() > kCommandLineLimit) {
    return report.fail("the command line is %zu bytes, and the loader passes on only %zu",
                       line.size(), kCommandLineLimit);
  }
  return true;
}

bool writeBuild(const std::string &root, const char *directory, const BootFileContents &files,
                const BootSettings &settings, Report &report) {
  auto installed = root + "/" + directory;
  auto fresh = installed + ".new";
  std::error_code error;
  fs::remove_all(fresh, error);
  if (!fs::create_directories(fresh, error) && error) {
    return report.fail("creating %s failed: %s", fresh.c_str(), error.message().c_str());
  }
  for (size_t index = 0; index < kBootFileCount; ++index) {
    if (!writeFile(fresh + "/" + kBootFiles[index], files[index], report)) {
      return false;
    }
  }
  std::vector<uint8_t> tries(kTries, kTries + strlen(kTries));
  return writeFile(fresh + "/" + kCommandLineFile, lineOf(settings.commandLine), report) &&
         (settings.source.empty() ||
          writeFile(fresh + "/" + kSourceFile, lineOf(settings.source), report)) &&
         writeFile(fresh + "/" + kTriesFile, tries, report) &&
         replaceBuild(installed, fresh, report);
}

bool findLoader(const Survey &survey, Loader &into, SystemCallError &error) {
  SystemBootSource source{};
  error = base::systemBootSource(&source);
  if (error != SystemCallError::kSuccess) {
    return false;
  }

  into.counted = source.triesLeft != kBootUncounted;
  if (std::all_of(std::begin(source.partition), std::end(source.partition),
                  [](uint8_t byte) { return byte == 0; })) {
    return true;
  }
  into.partition = guidText(source.partition);
  for (const auto &partition : survey.partitions) {
    if (partition.gpt && partition.mount && sameText(partition.uniqueGuid, into.partition)) {
      into.directory = partition.mount->target + source.directory;
      into.writable = isFat(*partition.mount) && !partition.mount->readOnly;
      into.hasCommandLine = readText(into.directory + "/" + kCommandLineFile, into.commandLine);
    }
  }
  return true;
}

Confirmed confirmBoot(const Survey &survey, std::string &directory, Report &report) {
  Loader loader;
  SystemCallError error;
  if (!findLoader(survey, loader, error)) {
    if (error == SystemCallError::kNotFound) {
      return Confirmed::kUncounted;
    }
    report.fail("asking where this boot came from failed with %ld", static_cast<long>(error));
    return Confirmed::kFailed;
  }
  if (!loader.counted) {
    return Confirmed::kUncounted;
  }
  if (!loader.writable) {
    notWritable(loader, report);
    return Confirmed::kFailed;
  }

  // Gone already when this boot was confirmed before, which is said apart, since a path that names
  // the wrong file would otherwise look confirmed.
  directory = loader.directory;
  auto path = directory + "/" + kTriesFile;
  if (unlink(path.c_str()) != 0) {
    if (errno == ENOENT) {
      return Confirmed::kAlready;
    }
    report.fail("removing %s failed: %s", path.c_str(), strerror(errno));
    return Confirmed::kFailed;
  }
  return Confirmed::kConfirmed;
}

bool setCommandLine(const Survey &survey, const std::string &line, Loader &before, Report &report) {
  if (!checkCommandLine(line, report)) {
    return false;
  }
  SystemCallError error;
  if (!findLoader(survey, before, error)) {
    if (error == SystemCallError::kNotFound) {
      return report.fail("this computer's loader does not say where it started from, so there is "
                         "no command line file to change");
    }
    return report.fail("asking where this boot came from failed with %ld",
                       static_cast<long>(error));
  }
  if (before.partition.empty()) {
    return report.fail("this boot came over the network, and its server sets the command line "
                       "(tools/netboot.py serve --command-line)");
  }
  if (!before.writable) {
    return notWritable(before, report);
  }

  auto path = before.directory + "/" + kCommandLineFile;
  auto fresh = path + ".new";
  if (!writeFile(fresh, lineOf(line), report)) {
    (void)unlink(fresh.c_str());
    return false;
  }
  if (before.hasCommandLine && (unlink(path.c_str()) != 0) && (errno != ENOENT)) {
    report.fail("removing %s failed: %s. The command line is unchanged", path.c_str(),
                strerror(errno));
    (void)unlink(fresh.c_str());
    return false;
  }
  std::error_code renamed;
  fs::rename(fresh, path, renamed);
  if (renamed) {
    return report.fail("renaming %s to %s failed: %s. Until it is set again, the loader reads an "
                       "empty command line",
                       fresh.c_str(), path.c_str(), renamed.message().c_str());
  }
  return true;
}
} // namespace desktop::setup
