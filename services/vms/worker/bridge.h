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
#include "tray.h"
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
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

    // Says that Linux has asked for each window it had open before the bridge connected.
    std::function<void()> asked;

    // What Linux's programs and the host's hand each other.
    Exchange &exchange;

    // Linux's programs' tray icons on the host's bar.
    Tray &tray;
  };

  Bridge(base::Executor &executor, Host host);
  ~Bridge();
  Bridge(const Bridge &) = delete;
  Bridge &operator=(const Bridge &) = delete;

  // Serves a connection the bridge made, whose bytes `channel` carries. One made before it has
  // gone, and its windows with it.
  void connect(base::Channel channel);

  // How the host's programs look, which Linux's are told: services/vms/bridge.md#appearance.
  struct Appearance {
    bool dark = false;
    // The fonts of window text and of terminal text, and their sizes in logical units.
    std::string ui = "Noto Sans";
    uint32_t uiSize = 13;
    std::string monospace = "JetBrainsMono Nerd Font Mono";
    uint32_t monospaceSize = 13;
    bool operator==(const Appearance &) const = default;
  };

  void setAppearance(Appearance appearance);

  // The layouts, as DRM format modifiers, of the GPU buffers Linux's programs may have shown as
  // they are, besides linear ones. Until this is called, and without a GPU, they are drawn on the
  // processor. For the connections made from then on.
  void setLayouts(std::vector<uint64_t> layouts);

  // Whether windows come back after the computer restarts, when it stopping asks no program of
  // Linux's to close its own: the guest is saved with them open. See
  // services/vms/bridge.md#windows-that-come-back.
  void setRestoring(bool restoring) { returning_->restoring = restoring; }

  // Whether Linux has asked for each window it had open as the bridge connected, and whether one of
  // them, or one opened since, has the restore id `id`.
  bool asked() const;
  bool has(std::string_view id) const;

  // Has the next window for the launch entry `entry` take the place of the one that is asleep with
  // the restore id `id`.
  void expect(std::string entry, std::string id) {
    returning_->expected[std::move(entry)] = std::move(id);
  }

private:
  class Link;

  // What is known of the windows that come back, which outlives a connection.
  struct Returning {
    bool restoring = true;
    // The restore id the next window of each launch entry takes the place of.
    std::map<std::string, std::string> expected;
  };

  base::Executor &executor_;
  std::shared_ptr<Host> host_;
  std::shared_ptr<Returning> returning_ = std::make_shared<Returning>();
  std::shared_ptr<Link> link_;
  Appearance appearance_;
  std::vector<uint64_t> layouts_;
};
} // namespace desktop::vms::worker
