/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A build's files on an EFI system partition
 *   Desktop Setup Library
 **********************************************************/
#pragma once
#include "disks.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

// The directory on an EFI system partition the loader starts a build from: the loader, the kernel
// and the boot archive, the command line, the source a fetched build came from, and the boot
// counter of one that has not reached the desktop. See kernel/boot.md#installing-to-a-disk.
//
// Every EFI system partition is read only to a program without vfs:boot, so only one given it can
// change anything here. See services/files.md#boot-partitions.
namespace desktop::setup {

// Where the loader's files are, relative to an EFI system partition's root: the firmware's
// fallback path, which the build's own disks and a network boot's boot partition use, and the
// directory an install uses. On a PC that is one of the system's own, beside another system's,
// which a boot entry has the firmware start. An ARM machine's firmware is given no boot entries, so
// there it is the fallback path.
inline constexpr const char *kRemovableDirectory = "EFI/BOOT";
#ifdef __aarch64__
inline constexpr bool kUsesBootEntries = false;
inline constexpr const char *kInstallDirectory = kRemovableDirectory;
inline constexpr const char *kLoaderFile = "BOOTAA64.EFI";
#else
inline constexpr bool kUsesBootEntries = true;
inline constexpr const char *kInstallDirectory = "EFI/DesktopOS";
inline constexpr const char *kLoaderFile = "BOOTX64.EFI";
#endif

// The files copied from a build, in the order contents are given in everywhere here. The rest are
// written by an install.
inline constexpr const char *kBootFiles[] = {kLoaderFile, "Kernel", "Boot.img"};
inline constexpr size_t kBootFileCount = std::size(kBootFiles);
inline constexpr size_t kArchive = 2;

// Where the installed build was fetched from, which an update fetches from again. Only a program
// given vfs:boot writes it, so no program a person runs can point the next update elsewhere.
inline constexpr const char *kSourceFile = "Source.txt";

using BootFileContents = std::vector<std::vector<uint8_t>>;

// Their SHA-256 digests, as lowercase hexadecimal digits.
using BootFileDigests = std::array<std::string, kBootFileCount>;

// Reads a whole file. False, with errno set, if it cannot be.
bool readWhole(const std::string &path, std::vector<uint8_t> &into);

// The seal a boot archive names for its system volume, or empty if it is not one.
std::string archiveSeal(const std::vector<uint8_t> &contents);
std::string archiveSeal(const std::string &path);

// The start of a seal, which is enough for a person to tell builds apart by.
inline std::string shortSeal(const std::string &seal) { return seal.substr(0, 12); }

// What is installed on an EFI system partition.
struct Installed {
  // The installed build's seal, or empty if nothing is installed.
  std::string seal;

  // Whether the fallback path, where that is what an install writes, has another system's loader.
  bool foreign = false;

  // Whether it is still counting its boots, so it has not reached the desktop, and the seal of the
  // previous build kept beside it to fall back to.
  bool counting = false;
  std::string previousSeal;

  // Where it was fetched from, or empty if it was not, and its command line, if it has one.
  std::string source;
  bool hasCommandLine = false;
  std::string commandLine;
};

// What is installed on the EFI system partition mounted at `root`.
Installed readInstalled(const std::string &root);

// Whether the build installed at `root` has exactly these files.
bool holdsBootFiles(const std::string &root, const BootFileDigests &digests);

// Records `source` as where the build installed at `root` came from, as an install from it would
// have. FAT cannot replace a file in one step, so the file is written in place; a stop part way
// leaves an update nothing to fetch from until the next install names a source.
bool recordSource(const std::string &root, const std::string &source, Report &report);

// Whether `line` is one the loader passes on whole.
bool checkCommandLine(const std::string &line, Report &report);

// What an install writes beside a build's three files. `source` is empty for a build that was not
// fetched.
struct BootSettings {
  std::string commandLine;
  std::string source;
};

// Installs a build in `directory` of the EFI system partition mounted at `root`, counting its
// boots. It is written whole into a new directory beside it, then put in place, with the one
// installed there kept as the previous build.
bool writeBuild(const std::string &root, const char *directory, const BootFileContents &files,
                const BootSettings &settings, Report &report);

// The loader that started this boot.
struct Loader {
  // The unique GUID of the partition it came from, or empty for a network boot.
  std::string partition;

  // Its directory under that partition's mount, or empty if the partition is not mounted.
  std::string directory;

  // Whether that partition is mounted as a FAT volume this program may write.
  bool writable = false;

  // Whether it counted this boot.
  bool counted = false;

  // Whether the directory has a command line, and the command line, which that build's next boot
  // reads.
  bool hasCommandLine = false;
  std::string commandLine;
};

// Finds the loader that started this boot. False, with nothing reported, if the machine's loader
// does not say, as one other than the EFI loader does not; `error` is what asking gave.
bool findLoader(const Survey &survey, Loader &into, SystemCallError &error);

enum class Confirmed {
  kFailed,

  // This boot was not counted, so there was nothing to confirm.
  kUncounted,

  // The counter was gone, so it was confirmed already.
  kAlready,
  kConfirmed,
};

// The running build reached the desktop, so its loader need not count its boots any more: removes
// the counter beside the loader that started this boot. That is the build that ran, whatever the
// slots hold, even when only its kernel differs from the one before. `directory` receives where it
// is. See kernel/boot.md#falling-back.
Confirmed confirmBoot(const Survey &survey, std::string &directory, Report &report);

// Writes the command line beside the loader that started this boot, which it and every later boot
// of that build reads: a new file, flushed and read back, then put in the old one's place. FAT's
// rename does not replace, so the old one goes first; a stop between the two leaves no file, which
// the loader reads as an empty line, until the command line is set again. `before` receives the
// loader as it was. See library/commandline.md#on-an-installed-system.
bool setCommandLine(const Survey &survey, const std::string &line, Loader &before, Report &report);
} // namespace desktop::setup
