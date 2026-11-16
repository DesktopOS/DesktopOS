/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a display shows
 *   Desktop Display Drivers
 **********************************************************/
#pragma once
#include <base/rpc/server.h>
#include <cstdint>
#include <display.rpc.h>
#include <utility>
#include <vector>

namespace desktop::display {

// Output.showing for a driver: the generation, what it counts, and the calls waiting for it to
// change, for one output. A driver reports each flush and each change of what the output shows.
// See drivers/display.capnp.
//
// A channel is told apart by its server, which a context's reply target names. A waiting call is
// kept like Output.watch's, and answered on the next change.
class Showing {
public:
  using Context = rpc::Output::Service::ShowingContext;

  // A flush through `connection` showed the framebuffer, or kept it shown.
  void flushed(const base::rpc::Server *connection) {
    if (!framebuffer_ || (flusher_ != connection)) {
      framebuffer_ = true;
      flusher_ = connection;
      owner_ = nullptr;
      changed();
    }
  }

  // The screen shows a GPU image `owner` presented, where one GPU context's images share an owner.
  void imageShown(const void *owner) {
    if (framebuffer_ || (owner_ != owner)) {
      framebuffer_ = false;
      flusher_ = nullptr;
      owner_ = owner;
      changed();
    }
  }

  // The screen shows the framebuffer again without a flush, as when an image goes away.
  void framebufferShown() {
    if (!framebuffer_) {
      framebuffer_ = true;
      flusher_ = nullptr;
      owner_ = nullptr;
      changed();
    }
  }

  // `connection` has ended: its waiting calls are dropped, so a driver can reap its server once
  // idle, and a later connection is never taken for it. Call on each sweep until the server is
  // reaped, since a flush already under way can still name it.
  void forget(const base::rpc::Server *connection) {
    std::erase_if(waiting_, [connection](const Context &context) {
      return context.replyTarget().server == connection;
    });
    if (flusher_ == connection) {
      flusher_ = nullptr;
    }
  }

  void watch(Context context) {
    if (context.params().getSince() != generation_) {
      answer(context);
    } else {
      waiting_.push_back(std::move(context));
    }
  }

private:
  void changed() {
    ++generation_;
    auto waiting = std::move(waiting_);
    waiting_.clear();
    for (auto &context : waiting) {
      answer(context);
    }
  }

  void answer(Context &context) const {
    context.results().setGeneration(generation_);
    context.results().setFramebuffer(framebuffer_);
    context.results().setFlushedHere(framebuffer_ && flusher_ &&
                                     (flusher_ == context.replyTarget().server));
    context.reply();
  }

  // Counted from 1, so a caller asking with 0 is answered at once. The screen starts on the
  // framebuffer as firmware left it.
  uint32_t generation_ = 1;
  bool framebuffer_ = true;
  const base::rpc::Server *flusher_ = nullptr;
  const void *owner_ = nullptr;
  std::vector<Context> waiting_;
};
} // namespace desktop::display
