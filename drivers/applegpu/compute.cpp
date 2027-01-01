/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Dispatches an Apple GPU runs
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the GPU driver of Asahi Linux, drivers/gpu/drm/asahi, under its MIT license.
 * Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#include "gpu.h"
#include "submitting.h"

#include <cstddef>
#include <utility>

namespace desktop::apple_gpu {
namespace {
// What the GPU saves of a dispatch it puts aside for another, and four places after it.
constexpr uint64_t kPreempt = 0x3bd00;
constexpr uint64_t kPreemptPlace = 8;
} // namespace

void Queue::compute(const drm_asahi_cmd_compute &compute, Submitting &submitting, bool last) {
  using namespace firmware;
  auto &batch = *submitting.compute;
  auto &heaps = gpu_.heaps();
  auto slot = submitting.submission->space->slot();
  auto statistics = gpu_.statistics(Pipe::kCompute);
  auto point = batch.next();
  auto count = counter_++;

  Times asked(compute.ts, submitting.times);
  auto times = heaps.shared.allocate(sizeof(JobTimestamps));
  auto preempt = space_->gpuHeap().allocate(kPreempt + 4 * kPreemptPlace);
  auto block = heaps.gpuRead.allocate(sizeof(RunCompute));
  auto &job = block.as<RunCompute>();
  auto at = [&](size_t offset) { return block.address() + offset; };

  job.tag = Command::kRunCompute;
  job.counter = count;
  job.vmSlot = slot;
  job.notifier = notifier_.address();

  auto &first = job.jobParameters1;
  first.preempt1 = preempt.address();
  first.controlStreamBase = compute.cdm_ctrl_stream_base;
  first.preempt2 = preempt.address() + kPreempt;
  first.preempt3 = preempt.address() + kPreempt + kPreemptPlace;
  first.preempt4 = preempt.address() + kPreempt + 2 * kPreemptPlace;
  first.preempt5 = preempt.address() + kPreempt + 3 * kPreemptPlace;
  first.shaderBase = shaders_;
  first.unknown38 = 0x8c60;
  first.helperProgram = compute.helper.binary;
  first.helperArgument = compute.helper.data;
  first.helperConfiguration = compute.helper.cfg;
  first.unknown58 = 1;

  job.jobParameters2.preempt1 = preempt.address();
  job.jobParameters2.controlStreamEnd = compute.cdm_ctrl_stream_end;
  job.encoder = encoderParameters(compute.sampler_heap, compute.sampler_count);
  job.meta = jobMeta(batch, last);
  job.timestampPointers = {.startAddress = times.address() + offsetof(JobTimestamps, start),
                           .endAddress = times.address() + offsetof(JobTimestamps, end)};
  job.userTimestampPointers = asked.addresses;
  job.clientSequence = static_cast<uint8_t>(number_);

  Steps steps;
  StartCompute start{};
  start.header = step::kStartCompute;
  start.unknownPointer = at(offsetof(RunCompute, unknownPointee));
  start.jobParameters1 = at(offsetof(RunCompute, jobParameters1));
  start.statistics = statistics;
  start.workQueue = batch.queue().address();
  start.vmSlot = slot;
  start.unknown28 = 1;
  start.eventGeneration = number_;
  start.eventSequence = batch.number();
  start.jobParameters2 = at(offsetof(RunCompute, jobParameters2));
  start.attachments = submitting.computeAttachments;
  start.unknownFlag = at(offsetof(RunCompute, unknownFlag));
  start.counter = count;
  start.notifierBuffer = notifier_.address() + offsetof(Notifier, state.unknownBuffer);
  auto began = steps.add(start);
  waitAndTime<RunCompute>(steps, block.address(), step::kWaitForCompute, batch.queue().address(),
                          at(offsetof(RunCompute, contextStoreRequest)), static_cast<bool>(asked));
  FinalizeCompute end{};
  end.header = step::kFinalizeCompute;
  end.statistics = statistics;
  end.workQueue = batch.queue().address();
  end.vmSlot = slot;
  end.jobParameters2 = at(offsetof(RunCompute, jobParameters2));
  end.firmwareStamp = point.firmwareStamp;
  end.stampValue = point.value;
  end.restartBranchOffset = backTo(began, steps);
  end.hasAttachments = submitting.computeAttachments.count ? 1 : 0;
  end.unknownFlag = at(offsetof(RunCompute, unknownFlag));
  steps.add(end);
  steps.add(step::kRetire);
  auto sequence = steps.build(heaps.own);
  job.microsequence = sequence.address();
  job.microsequenceSize = static_cast<uint32_t>(steps.size());

  Work work{.object = std::move(block), .more = {}, .kept = std::move(asked.kept)};
  work.more.push_back(std::move(sequence));
  work.more.push_back(std::move(times));
  work.more.push_back(std::move(preempt));
  work.submission = submitting.submission;
  batch.add(std::move(work));
}
} // namespace desktop::apple_gpu
