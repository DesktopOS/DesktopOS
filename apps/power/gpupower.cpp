/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reports what of the GPU is powered
 *   Desktop Applications
 **********************************************************/
#include <base/process.h>
#include <gpu/native.h>
#include <stdio.h>

// Prints what the AMD GPU driver says is powered, what keeps it on and how it is clocked, to tell
// what is drawing power while the processor's cores are idle (battery --package). Exits with 2
// where no GPU speaks the driver's protocol, as under QEMU.
int main(int, char *[], char *[]) {
  auto *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
  if (!gpu) {
    fprintf(stderr, "gpupower: no AMD GPU is being served.\n");
    return 2;
  }

  char report[1024];
  auto length = desktop_gpu_power_report(gpu, report, sizeof(report));
  desktop_gpu_close(gpu);
  if (length < 0) {
    fprintf(stderr, "gpupower: the driver has no report to give.\n");
    return 1;
  }

  fputs(report, stdout);
  return 0;
}
