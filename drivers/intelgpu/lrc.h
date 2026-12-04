/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Logical ring contexts and what the rings run
 *   Desktop Drivers
 **********************************************************/
/*
 * Copyright © 2021 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include "gt_setup.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// An engine's logical ring context (LRC), as xe_lrc builds one for graphics 30.03 and media 30.02,
// and the commands xe_ring_ops writes into its ring for a job. Kept pure, so gt_test.cpp can check
// the register state against the default contexts xe's debugfs printed on the XPS 13.
//
// A context's buffer holds, in xe's order: its ring, then the context image (the per-process
// hardware status page, the register state and the engine state, `gt::contextSize` in all), then
// a page for the workaround batch the engine runs after restoring it. The context's address, which
// its descriptor carries, is the status page's.
namespace desktop::intel_gpu::lrc {

inline constexpr size_t kRingSize = 16 * 1024;
inline constexpr size_t kStatusPageSize = 4096; // LRC_PPHWSP_SIZE
inline constexpr size_t kWorkaroundBatchSize = 4096;

struct Layout {
  size_t ring = 0;
  size_t statusPage = 0;
  size_t registers = 0;
  size_t workaroundBatch = 0;
  size_t size = 0;
};
Layout layout(unsigned engineClass);

// The register state's dwords xe names (xe_lrc_layout.h), counted from its start.
inline constexpr unsigned kContextControl = 0x03;
inline constexpr unsigned kRingHead = 0x05;
inline constexpr unsigned kRingTail = 0x07;
inline constexpr unsigned kRingStart = 0x09;
inline constexpr unsigned kRingControl = 0x0b;
inline constexpr unsigned kBatchPerContextPointer = 0x13;
inline constexpr unsigned kTimestamp = 0x23;
inline constexpr unsigned kTimestampUpper = 0x25;
inline constexpr unsigned kAsid = 0x2f;
inline constexpr unsigned kPdp0Upper = 0x31;
inline constexpr unsigned kPdp0Lower = 0x33;
// What the workaround batch stores in the context's timestamp while the context runs
// (XE_LRC_CTX_TIMESTAMP_ACTIVE's low half; its high half is 0).
inline constexpr uint32_t kContextActive = 1;

// Offsets xe gives in the status page's driver-defined part.
inline constexpr uint32_t kFlushScratch = 0x34 * 4; // LRC_PPHWSP_FLUSH_INVAL_SCRATCH_ADDR
inline constexpr uint32_t kJobTimestamp = 512;
inline constexpr uint32_t kEngineId = 1024;

// A separate page holds each context's sequence numbers, the last job finished and the last
// started, and the low half of the context's timestamp (RING_CTX_TIMESTAMP, which counts while the
// context runs, at the GT's reference clock) as its last job finished, written just before its
// sequence number.
inline constexpr uint32_t kSeqno = 0;
inline constexpr uint32_t kStartSeqno = 8;
inline constexpr uint32_t kEndTimestamp = 16;

// empty_lrc_data's register state for an engine of `engineClass` at `base`: the
// MI_LOAD_REGISTER_IMM headers and register offsets of xe's offsets table for the class
// (set_offsets), and the context control that inhibits restoring an engine state there is none of
// yet. `registers` covers the context image less its status page, and is zeroed first.
void emptyRegisters(unsigned engineClass, uint32_t base, std::span<uint32_t> registers);

// The register state of a new context, as xe_lrc_ctx_init sets it over the empty or default image:
// its ring at `ringAddress`, empty, its timestamps cleared, and its workaround batch at
// `workaroundBatch`. Kernel contexts have no page tables.
void initRegisters(std::span<uint32_t> registers, uint32_t ringAddress, uint32_t workaroundBatch);

// xe_lrc_descriptor for a context at `address` (its status page): with `ppgtt` its addresses go
// through the page tables its register state names (LRC_PRIVILEGE, which means PPGTT mode).
uint64_t descriptor(uint32_t address, bool ppgtt = false);

// A context's page tables, as xe_lrc_set_ppgtt and xe_lrc_ctx_init name them in its register
// state: the root's entry and the VM's address space ID.
void setVm(std::span<uint32_t> registers, uint64_t rootEntry, uint32_t asid);

// The workaround batch xe_lrc_setup_wa_bb_with_scratch writes for graphics 30.03 and media 30.02:
// setup_utilization_wa's record of which engine runs the context and that it is active, then the
// batch's end. The addresses are the status page's engine ID and the register state's timestamps.
std::vector<uint32_t> workaroundBatch(uint32_t engineIdAddress, uint32_t timestampAddress,
                                      uint32_t timestampUpperAddress);

// What a job's ring commands need: the batch to start (a GGTT address for kernel contexts), the
// job's sequence number, and the GGTT addresses its context records into.
struct Job {
  uint64_t batch = 0;
  bool ppgtt = false;
  uint32_t seqno = 0;
  uint32_t seqnoAddress = 0;
  uint32_t startSeqnoAddress = 0;
  uint32_t jobTimestampAddress = 0;
  uint32_t endTimestampAddress = 0;
  // Whether the job's page tables changed since the context last ran, so its TLBs are invalidated
  // first; and whether the GT has no render engine, which limits what PIPE_CONTROL may ask.
  bool flushTlb = false;
  bool lacksRender = false;
};

// The ring commands xe's ring ops emit for a job on an engine of `engineClass` on graphics 30.03
// or media 30.02, which have flat CCS and no AuxCCS table: record the start, invalidate (on render
// and compute), start the batch, flush, record the context's timestamp once the batch's work is
// done and then the end, and interrupt.
std::vector<uint32_t> emitJob(unsigned engineClass, const Job &job);

// The MI_ARB_ON_OFF a new context's ring starts with.
uint32_t arbitrationEnable();

// emit_wa_job's batch: the engine's context settings (`engine.contextSettings`), written once
// into a context that is then saved as the class's default: one MI_LOAD_REGISTER_IMM for whole and
// masked registers, then a read-modify-write through the command streamer's GPRs for each other,
// steered where it is multicast. Ends with MI_BATCH_BUFFER_END.
std::vector<uint32_t> contextWorkaroundBatch(const gt::Engine &engine);

// A batch that writes `value` to the GGTT address `address` and ends: what the driver runs on each
// engine to check it executes.
std::vector<uint32_t> storeBatch(uint32_t address, uint32_t value);

// The MI_STORE_DATA_IMM writing `value` to `address` in the context's page tables.
void storeThroughVm(std::vector<uint32_t> &out, uint64_t address, uint32_t value);

// A batch that only ends (emit_nop_job's).
std::vector<uint32_t> nopBatch();

// The most pages one XY_CTRL_SURF_COPY_BLT covers (XE2_CCS_SIZE_MASK's ten bits).
inline constexpr uint64_t kCcsPagesPerCopy = 1024;

// A copy engine's batch zeroing the flat CCS of `pages` pages mapped from `target`, compressed, in
// its VM, as xe_migrate_clear does for XE_MIGRATE_CLEAR_FLAG_CCS_DATA: an XY_CTRL_SURF_COPY_BLT of
// each kCcsPagesPerCopy from metadata read directly at `zeros`, which must read as zeros, with MOCS
// index `mocs`; then an MI_FLUSH_DW that writes the metadata back (MI_FLUSH_DW_CCS) and the batch's
// end.
std::vector<uint32_t> clearCcsBatch(uint64_t target, uint64_t pages, uint64_t zeros, unsigned mocs);

// Instruction encodings the driver checks for.
inline constexpr uint32_t kNoop = 0;
inline constexpr uint32_t kBatchBufferEnd = 0x0a << 23;
} // namespace desktop::intel_gpu::lrc
