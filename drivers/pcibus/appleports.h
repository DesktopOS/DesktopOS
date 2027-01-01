/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The PCIe ports of an Apple silicon Mac
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "hostports.h"

#include <base/executor.h>
#include <memory>
#include <string>

namespace desktop::pcibus {
// The ports of an Apple silicon Mac's host. Firmware leaves the host without power and its ports
// without a link, and each port has to be told which stream of its IOMMU a function's accesses are
// and where message interrupts are written. See drivers/README.md#a-macs-pcie-host.
//
// `node` is the host's in the devicetree, and `name` the host's, for the log.
std::unique_ptr<HostPorts> applePorts(base::Executor &executor, std::string name,
                                      base::Channel node);
} // namespace desktop::pcibus
