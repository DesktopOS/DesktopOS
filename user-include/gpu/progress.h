#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The most timelines a GPU context may have, including timeline zero.
#define DESKTOP_GPU_MAX_TIMELINES 64

// The page a GPU context's driver writes as its submissions complete, mapped read-only by the
// client. See drivers/gpu.capnp.
//
// The driver stores each field with release ordering and then increments `generation`, which is
// also a futex word: a client that found its condition unmet waits for `generation` to change.
typedef struct desktop_gpu_progress {
  // Changes on every store below. Wraps.
  uint32_t generation;

  // Nonzero once a submission failed. Nothing further completes; the context is lost.
  uint32_t lost;

  // The highest completed sequence on each timeline. Submissions on one timeline complete in
  // order, so every earlier sequence on it has completed too.
  uint32_t completed[DESKTOP_GPU_MAX_TIMELINES];
} desktop_gpu_progress;

#ifdef __cplusplus
}
#endif
