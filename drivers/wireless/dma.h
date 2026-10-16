/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory a radio can reach
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>

namespace desktop::wireless {

// Makes the OpenBSD layer's DMA memory (bsd_host_dma_allocate in bsd/host.h) physically contiguous
// memory below `addressLimit`, whose bus addresses the layer hands the device, for a driver of real
// hardware. Small allocations, such as mbufs and their clusters, are carved from contiguous chunks
// and reused through per-size free lists; larger ones get blocks of their own, returned when freed.
// Needs the contiguous-memory right. Call before bsd_init, so every mbuf comes from it.
//
// Physical addresses are bus addresses while the system has no IOMMU; see drivers/README.md.
void useDeviceMemory(uint64_t addressLimit);

} // namespace desktop::wireless
