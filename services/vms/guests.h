/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What guests keep
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <applications/identity.h>
#include <filesystem/name.h>
#include <stddef.h>
#include <string>
#include <string_view>
#include <vector>

// The files of isolated guests, of Linux tools' guests and of the environments their disks are
// copied from. See services/vms.md#isolated-guests.
namespace desktop::vms::manager {

// What VmManager keeps beside the shared guest's state (kLinuxState): the folder of each isolated
// guest, named for it, of each Linux tool's, named as its bundle is, and of each environment's
// base, named by environmentKey.
inline constexpr char kServiceState[] = "/User/State/VmManager";
inline constexpr char kIsolatedFolder[] = "/User/State/VmManager/Isolated";
inline constexpr char kToolsFolder[] = "/User/State/VmManager/Tools";
inline constexpr char kBasesFolder[] = "/User/State/VmManager/Bases";

// In an isolated guest's folder, the name of the environment it was made with, written once its
// disk is there: a folder without it holds no guest. In a base's, the disk its environment is
// installed on, under this name once that is done, and as a guest's disk until then.
inline constexpr char kEnvironmentName[] = "Environment";
inline constexpr char kBaseName[] = "Base.img";

// The folder an environment's base is kept in: its name with each character but lower-case letters,
// digits, hyphens, underscores and dots within it written as % and two digits, since names there
// match whatever their case. Empty for a name that cannot be an environment's.
inline std::string environmentKey(std::string_view environment) {
  constexpr size_t kMostName = 200;
  constexpr size_t kMostKey = 250;
  std::string key;
  if (environment.empty() || (environment.size() > kMostName)) {
    return key;
  }
  for (unsigned char c : environment) {
    if ((c <= ' ') || (c >= 0x7f)) {
      return {};
    }
    auto plain = ((c >= 'a') && (c <= 'z')) || ((c >= '0') && (c <= '9')) || (c == '-') ||
                 (c == '_') || ((c == '.') && !key.empty());
    if (plain) {
      key += static_cast<char>(c);
    } else {
      constexpr char kHex[] = "0123456789abcdef";
      key += {'%', kHex[c >> 4], kHex[c & 0xf]};
    }
  }
  return (key.size() > kMostKey) ? std::string() : key;
}

// The program of the installed bundle `bundle`, and the bundle whose program `program` is, in any
// case, empty for any other path.
inline std::string toolProgram(const std::string &bundle) {
  return std::string(applications::kInstalledBundles) + '/' + bundle + '/' + bundle;
}
inline std::string toolBundle(std::string_view program) {
  auto bundle = std::string(program.substr(program.rfind('/') + 1));
  auto named = !bundle.empty() && (bundle != ".") && (bundle != "..") &&
               filesystem::sameName(program, toolProgram(bundle));
  return named ? bundle : std::string();
}

// Makes each of `folders` that is not there, in order. False, with errno set, if one cannot be.
bool makeFolders(const std::vector<std::string> &folders);

// The first line of the file at `path`, or empty if it cannot be read.
std::string readLine(const std::string &path);

// Replaces the file at `path` with `line`. False, with errno set, if it could not be.
bool writeLine(const std::string &path, const std::string &line);

// Makes `to` a copy of the file at `from`, sharing its blocks until either changes. False, with
// errno set, if it could not, when there is no `to`.
bool cloneFile(const std::string &from, const std::string &to);
} // namespace desktop::vms::manager
