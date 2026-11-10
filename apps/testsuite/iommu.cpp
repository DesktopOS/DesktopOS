/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   IOMMU tests
 *   Desktop Test Suite
 **********************************************************/
#include <base/commandline.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <iommutest.rpc.h>

// What QEMU's iommu-testdev found when drivers/iommutest made it write through the IOMMU in front
// of it: that a write to memory allocated for the device lands, and that one anywhere else is
// refused and counted against the device. Runs when tools/run.py added the device with --iommu,
// which it says with iommutest=required; see kernel/iommu-proposal.md.
namespace desktop {
int testIommu();

int testIommu() {
  if (base::commandLineOption("iommutest") != "required") {
    return 0;
  }

  auto opened = base::openService("iommutest");
  if (!opened.ok()) {
    base::logError("IOMMU: the iommu-testdev driver could not be opened.");
    return 1;
  }

  base::rpc::Client transport(opened.handles.service.take(), rpc::IommuTest::kInterfaceId);
  rpc::IommuTest::Client tester(transport);
  auto checked = tester.checkRequest().send().wait();
  if (!checked.ok()) {
    base::logError("IOMMU: the iommu-testdev driver did not run its checks.");
    return 1;
  }

  auto failures = 0;
  if (!checked.results().getTranslated()) {
    base::logError("IOMMU: the iommu-testdev is not translated.");
    ++failures;
  }

  for (auto failure : checked.results().getFailures()) {
    base::logError("IOMMU: %s.", failure.cStr());
    ++failures;
  }

  return failures;
}
} // namespace desktop
