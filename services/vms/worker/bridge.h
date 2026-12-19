/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The windows of Linux's programs on the host
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "exchange.h"
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <functional>
#include <memory>
#include <vector>

namespace desktop::vms::worker {

// The host's side of the window bridge (services/vms/bridge.md). The bridge in Linux is a Wayland
// compositor whose every window this opens as a window of the host's, showing the pixels the bridge
// sends and telling it what a person does there, and it passes the clipboard and drags between the
// two. What Linux says is checked as any caller's is: a message that makes no sense ends the
// connection, which the bridge makes again.
//
// Everything runs on the executor it is given, and is called from its thread.
class Bridge {
public:
  struct Host {
    // Says how many windows Linux has open, as that changes.
    std::function<void(size_t windows)> showing;

    // Has the window Linux opens next take the focus, where a person is using the program that
    // runs what opened it (VmHost.forward).
    std::function<base::Async<bool>()> forward;

    // Another channel to the GPU buffer Linux knows by a number (rpc::GpuResource), or an invalid
    // one where it has none such.
    std::function<base::Async<base::Channel>(uint32_t number)> buffer;

    // The id of the launch entry a window is for, by the name Linux gives its application, or that
    // name (Applications::entryFor).
    std::function<base::Async<std::string>(std::string name)> entry;

    // What Linux's programs and the host's hand each other.
    Exchange &exchange;
  };

  Bridge(base::Executor &executor, Host host);
  ~Bridge();
  Bridge(const Bridge &) = delete;
  Bridge &operator=(const Bridge &) = delete;

  // Serves a connection the bridge made, whose bytes `channel` carries. One made before it has
  // gone, and its windows with it.
  void connect(base::Channel channel);

  // Whether the host's color scheme is a dark one.
  void setDark(bool dark);

  // The layouts, as DRM format modifiers, of the GPU buffers Linux's programs may have shown as
  // they are, besides linear ones. Until this is called, and without a GPU, they are drawn on the
  // processor. For the connections made from then on.
  void setLayouts(std::vector<uint64_t> layouts);

private:
  class Link;

  base::Executor &executor_;
  std::shared_ptr<Host> host_;
  std::shared_ptr<Link> link_;
  bool dark_ = false;
  std::vector<uint64_t> layouts_;
};
} // namespace desktop::vms::worker
