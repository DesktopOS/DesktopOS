/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory a radio can reach
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/device.h>
#include <cstdint>

namespace desktop::wireless {

// Makes the OpenBSD layer's DMA memory (bsd_host_dma_allocate in bsd/host.h) device memory below
// `addressLimit`, whose device addresses the layer hands the device, for a driver of real hardware.
// Small allocations, such as mbufs and their clusters, are carved from contiguous chunks and reused
// through per-size free lists; larger ones get blocks of their own, returned when freed. Call
// before bsd_init, so every mbuf comes from it.
//
// The memory is allocated through the device given to useDevice, and nothing can be allocated
// before then.
void useDeviceMemory(uint64_t addressLimit);

// The device the memory is allocated through, from its bind; the handle must stay open while the
// process runs. One device serves the whole process, since the layer's mbufs are shared by every
// interface: a second function's memory would be reached through the first's device, which is
// only right while device addresses are physical ones.
void useDevice(base::DeviceRef device);

} // namespace desktop::wireless
