/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's VPN page
 *   Desktop Applications
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <memory>
#include <string>
#include <ui/controls.h>
#include <ui/settings/form.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
} // namespace desktop::ui

// The Settings window's VPN page: each tunnel provider installed in /User/Apps, whether it is on,
// which acts at once, how it is doing, as the network service reports it, and a way to sign in to
// its network where it asks for that. See README.md#vpn.
namespace desktop::settings {

class VpnPage {
public:
  explicit VpnPage(base::Executor &executor) : executor_(executor) {}

  // The page, for FormWindow's options. It acts through `host`, which attach gives it once the
  // window is made.
  Form::Page page();
  void attach(ui::WindowHost &host) { host_ = &host; }

  // Ends its wait on the network service, before the window is drained.
  void stop();

private:
  struct Shown {
    std::string name, path;
    // Whether it is on, which its checkbox is bound to.
    std::shared_ptr<bool> on;
    // How it is doing, and where to sign in to its network, when it asks for that.
    std::string state, signIn;
  };

  // Reads the catalog and system.network again.
  void load();
  std::vector<ui::Element> view();
  // Names the provider in system.network's `tunnels`, or stops naming it, as its checkbox says.
  void save(const std::string &path, bool on);
  // Opens the page where a person signs in to a provider's network.
  base::Async<bool> signIn(std::string url);
  // Shows each change the network service reports, until stopped.
  base::Task follow();

  base::Executor &executor_;
  ui::WindowHost *host_ = nullptr;
  ui::Lifetime lifetime_;
  std::vector<Shown> providers_;
  std::string status_;
  // The connection follow waits on.
  std::shared_ptr<base::rpc::Client> network_;
  bool following_ = false, stopped_ = false;
};
} // namespace desktop::settings
