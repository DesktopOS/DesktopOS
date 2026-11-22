/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The segments a read names
 *   Desktop Block Driver Library
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/system/systemcall.h>
#include <cstddef>
#include <cstdint>

// Block.read names a list of segments, each a run of blocks and where in the buffer it goes
// (drivers/block.capnp), so a file system reads the pieces of a fragmented file in one call. A
// driver that issues one command at a time answers it through answerRead; one that runs several at
// once, as Nvme does, issues them together.
namespace desktop::block {

// The most segments one Block.read names: a megabyte of 4 KB blocks, each a run of its own.
constexpr size_t kMostReadSegments = 256;

// What one transfer moved, in blocks, or why it moved none.
struct Moved {
  SystemCallError status = SystemCallError::kSuccess;
  uint32_t blocks = 0;
};

// Answers a Block.read through `one(block, count, offset)`, which reads one segment, or as much of
// it as one command moves, in the connection's numbering. The segments are read in turn, stopping
// at the first that comes back short or fails: the answer is the blocks read before it, or its
// failure if it was the first. kInvalid for no segments, more than kMostReadSegments, or one of no
// blocks, before any is read.
template <typename Context, typename One> base::Async<bool> answerRead(Context &context, One one) {
  auto segments = context.params().getSegments();
  if (!segments.size() || (segments.size() > kMostReadSegments)) {
    context.fail(SystemCallError::kInvalid);
    co_return false;
  }
  for (auto segment : segments) {
    if (!segment.getCount()) {
      context.fail(SystemCallError::kInvalid);
      co_return false;
    }
  }

  uint32_t total = 0;
  for (auto segment : segments) {
    auto moved = co_await one(segment.getBlock(), segment.getCount(), segment.getOffset());
    if (moved.status != SystemCallError::kSuccess) {
      if (!total) {
        context.fail(moved.status);
        co_return false;
      }
      break;
    }

    total += moved.blocks;
    if (moved.blocks < segment.getCount()) {
      break;
    }
  }

  context.results().setTransferred(total);
  context.reply();
  co_return true;
}
} // namespace desktop::block
