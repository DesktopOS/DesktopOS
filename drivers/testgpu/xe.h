/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The test GPU as Intel's
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../gpuservice/backend.h"

namespace desktop::testgpu {
// A backend that describes the XPS 13's Intel GPU and serves the xe native context
// (drivers/gpu.md#the-intel-native-context) with no hardware: buffers are system memory, mappings
// are kept but nothing reaches through them, and a batch is done as soon as it is submitted, its
// commands not carried out. A batch that is not mapped loses the context.
gpuservice::Backend &xeBackend();
} // namespace desktop::testgpu
