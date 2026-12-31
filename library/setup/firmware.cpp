/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the firmware starts
 *   Desktop Setup Library
 **********************************************************/
#include "firmware.h"

#include "bootfiles.h"
#include <algorithm>

namespace desktop::setup {

std::string installDirectory() {
  auto path = "\\" + std::string(kInstallDirectory) + "\\";
  std::replace(path.begin(), path.end(), '/', '\\');
  return path;
}

std::string installedLoader() { return installDirectory() + kLoaderFile; }

base::Async<bool> bootEntries(Services &services, std::vector<BootEntry> &into, bool &supported) {
  into.clear();
  auto answer = co_await services.volumes().bootEntriesRequest().send();
  supported = answer.status() != SystemCallError::kNoCall;
  if (!supported) {
    co_return true;
  }
  if (answer.status() == SystemCallError::kAccessDenied) {
    co_return services.report().fail(Problem::kDenied,
                                     "this program may not ask for the firmware's boot entries");
  }
  if (!answer.ok()) {
    co_return services.report().fail("reading the firmware's boot entries failed (%ld)",
                                     static_cast<long>(answer.status()));
  }

  for (auto entry : answer.results().getEntries()) {
    into.push_back({.number = entry.getNumber(),
                    .description = entry.getDescription().cStr(),
                    .active = entry.getActive(),
                    .partition = entry.getPartition().cStr(),
                    .path = entry.getPath().cStr()});
  }
  co_return true;
}

base::Async<bool> addBootEntry(Services &services, const Partition &esp, bool &added) {
  auto &report = services.report();
  auto request = services.volumes().addBootEntryRequest();
  request.setPartition(esp.name.c_str());
  request.setPath(installedLoader().c_str());
  request.setDescription(kEntryName);
  auto answer = co_await request.send();
  if (answer.ok()) {
    added = answer.results().getAdded();
    co_return true;
  }

  switch (answer.status()) {
  case SystemCallError::kNoCall:
    co_return report.fail(Problem::kNoFirmware,
                          "this computer's firmware does not take boot entries from the system");
  case SystemCallError::kAccessDenied:
    co_return report.fail(Problem::kDenied, "the firmware was not given a boot entry: it refused, "
                                            "or this program may not");
  case SystemCallError::kNoMemory:
    co_return report.fail("the firmware has no room for another boot entry");
  case SystemCallError::kInvalid:
    co_return report.fail("%s is not on a GUID partition table, so no boot entry can name it",
                          esp.name.c_str());
  default:
    co_return report.fail("giving the firmware a boot entry failed (%ld)",
                          static_cast<long>(answer.status()));
  }
}
} // namespace desktop::setup
