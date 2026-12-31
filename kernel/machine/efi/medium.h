/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where the loader's files come from
 *   Desktop Boot Loader
 **********************************************************/
#pragma once
#include "loader.h"

namespace desktop::efi {

// Room for the loader's directory on its volume, which is two or three short names in practice.
constexpr uint64_t kMaxDirectoryLength = 256;

// Where the loader's files come from: the volume it was loaded from, or, when the firmware fetched
// it over the network, the TFTP server that sent it. Either way a file is read whole into boot
// services memory, which the caller frees once it has placed the contents.
struct Medium {
  // The image the firmware started, which describes this loader.
  LoadedImageProtocol *loaded = nullptr;

  // The directory on the EFI system partition that the loader was loaded from, and its path there.
  // Null and empty when booted over the network.
  FileProtocol *folder = nullptr;
  char16_t path[kMaxDirectoryLength]{};

  // The network boot's TFTP client, the server that sent this loader, and the directory the loader
  // was in on that server, with a trailing slash unless it is the root.
  PxeBaseCodeProtocol *pxe = nullptr;
  IpAddress server{};
  uint8_t directory[128]{};
  uint64_t directoryLength = 0;
};

// Where this loader came from, which holds everything else it needs: the EFI system partition it
// was loaded from, or the network boot server that sent it. A machine may have several of either;
// the one that started this loader is the intended one.
Medium openBootMedium(Handle image);

// Reads a file beside the loader whole, or returns null if the medium has none by that name.
void *readFile(Medium &medium, const char16_t *name, uint64_t &size);

// Writes the loader's log beside it, or sends it to the network boot's server.
void writeBootLog(Medium &medium);

// The unique GUID of the GPT partition the loader came from, out of the hard drive node of its
// device's path. False if the path has none, as on a network boot or an MBR disk.
bool partitionGuid(Handle device, uint8_t (&into)[16]);

// Whether this loader was started by the one installed after it, whose boots ran out.
bool startedToFallBack(const LoadedImageProtocol &loaded);

enum class Count { kUncounted, kCounted, kSpent };

// Counts this boot against the build's boot counter, if its directory has one: a digit left,
// written back one lower in place, so that a stop part way leaves either the old count or the new
// one. kSpent means none were left, or the counter is not a digit; this build has had its tries.
Count countBoot(FileProtocol *folder, uint32_t &left);

// Starts the build sysinstall kept when it installed this one, through that build's own loader,
// which reads the files beside it. Told it is a fallback by its load options. Returns only if
// there is no such build or it would not start, which leaves this build to boot after all.
void startPrevious(Handle image, Medium &medium);
} // namespace desktop::efi
