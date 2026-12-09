/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's VPN page
 *   Desktop Applications
 **********************************************************/
#include "vpn.h"
#include <algorithm>
#include <applications/catalog.h>
#include <base/registry.h>
#include <network.capnp.h>
#include <network.rpc.h>
#include <open.rpc.h>
#include <settings/pages.h>
#include <settings/registry.h>
#include <settings/store.h>
#include <ui/host.h>
#include <utility>

namespace desktop::settings {
namespace {

constexpr const char *kDomain = "system.network";
constexpr const char *kKey = "tunnels";

std::string stateOf(::Network::Provider::Reader provider) {
  switch (provider.getState()) {
  case ::Network::ProviderState::STARTING:
    return "Starting";
  case ::Network::ProviderState::RUNNING:
    return provider.getConnected()       ? "Connected"
           : provider.getSignIn().size() ? "Sign in to connect"
                                         : "Not connected";
  case ::Network::ProviderState::ENDED:
    return "Stopped by itself. Turn it off and on to start it again.";
  case ::Network::ProviderState::DECLINED:
    return "Not allowed. What it may do is on the Privacy page.";
  case ::Network::ProviderState::MISSING:
    return "Not installed";
  case ::Network::ProviderState::FAILED:
    return "Failed repeatedly. Turn it off and on to try again.";
  }
  return {};
}

// The paths `tunnels` names.
std::vector<std::string> named(const Store &store) {
  std::vector<std::string> paths;
  if (const auto *value = store.get(kKey); value && value->isArray()) {
    for (const auto &each : value->asArray()) {
      if (each.isString()) {
        paths.push_back(each.asString());
      }
    }
  }
  return paths;
}
} // namespace

Form::Page VpnPage::page() {
  return {.name = std::string(pages::kVpn.name),
          .heading = std::string(pages::kVpn.heading),
          .view = [this] { return view(); },
          .shown = [this] { load(); },
          .status = [this] { return status_; }};
}

void VpnPage::load() {
  applications::Catalog catalog;
  catalog.read();
  Diagnostic error;
  auto store = domain::open({}, kDomain, error);
  auto on = store ? named(*store) : std::vector<std::string>();
  auto before = std::move(providers_);
  providers_.clear();
  for (const auto &provider : catalog.tunnels()) {
    auto &shown = providers_.emplace_back(
        Shown{.name = provider.name,
              .path = provider.path,
              .on = std::make_shared<bool>(std::ranges::contains(on, provider.path))});
    if (auto found = std::ranges::find(before, shown.path, &Shown::path); found != before.end()) {
      shown.state = found->state;
      shown.signIn = found->signIn;
    }
  }
  status_ = store ? "" : "The network settings could not be read: " + error.format();
  if (!following_ && !stopped_) {
    following_ = true;
    executor_.spawn(follow());
  }
  if (host_) {
    host_->invalidate();
  }
}

void VpnPage::save(const std::string &path, bool on) {
  Diagnostic error;
  auto store = domain::open({}, kDomain, error);
  auto saved = false;
  if (store) {
    auto paths = named(*store);
    std::erase(paths, path);
    if (on) {
      paths.push_back(path);
    }
    Value::Array written;
    for (auto &each : paths) {
      written.emplace_back(std::move(each));
    }
    saved = store->set(kKey, Value(std::move(written)), error) && store->save(error);
  }
  status_ = saved ? "Saved." : "The network settings could not be saved: " + error.format();
  if (host_) {
    host_->invalidate();
  }
}

base::Async<bool> VpnPage::signIn(std::string url) {
  auto opened = co_await base::openService(executor_, "open");
  auto status = opened.status();
  if (opened.ok()) {
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    transport.start();
    auto request = broker.urlRequest();
    request.setUrl(url.c_str());
    status = (co_await request.send()).status();
    transport.stop();
  }
  status_ = (status == SystemCallError::kSuccess) ? ""
            : (status == SystemCallError::kNotFound)
                ? "No installed application opens web pages."
                : "The sign-in page could not be opened: error " +
                      std::to_string(static_cast<long>(status)) + ".";
  co_return true;
}

base::Task VpnPage::follow() {
  auto opened = co_await base::openService(executor_, "network");
  if (opened.ok() && !stopped_) {
    network_ = std::make_shared<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                   rpc::Network::kInterfaceId);
    // Held past stop(), since a call it cancels resumes after it.
    auto transport = network_;
    rpc::Network::Client client(*transport);
    transport->start();
    for (uint64_t since = 0; !stopped_;) {
      auto request = client.providersRequest();
      request.setSince(since);
      auto answer = co_await request.send();
      if (!answer.ok() || stopped_) {
        break;
      }
      since = answer.results().getGeneration();
      for (auto &shown : providers_) {
        shown.state.clear();
        shown.signIn.clear();
        for (auto provider : answer.results().getProviders()) {
          if (shown.path == provider.getPath().cStr()) {
            shown.state = stateOf(provider);
            shown.signIn = provider.getSignIn().cStr();
          }
        }
      }
      if (host_) {
        host_->invalidate();
      }
    }
    transport->close();
    network_.reset();
  }
  // The service ended, so the next time the page is chosen asks again.
  following_ = false;
}

void VpnPage::stop() {
  stopped_ = true;
  if (network_) {
    network_->close();
  }
}

std::vector<ui::Element> VpnPage::view() {
  using namespace ui;
  std::vector<Element> sections;
  if (providers_.empty()) {
    sections.push_back(label("vpn-none", "No VPN client is installed.", LabelStyle::Secondary));
  }
  for (size_t index = 0; index < providers_.size(); ++index) {
    const auto &provider = providers_[index];
    auto key = "vpn-" + std::to_string(index);
    std::vector<Element> parts;
    parts.push_back(label(key + "-name", provider.name, LabelStyle::Heading));
    parts.push_back(label(key + "-path", provider.path, LabelStyle::Secondary));
    auto on = checkbox(key + "-on", "On", Binding<bool>(provider.on),
                       {lifetime_.token(),
                        [this, path = provider.path, state = provider.on] { save(path, *state); }});
    on.tooltip = "Runs it now and each time the computer starts.";
    parts.push_back(std::move(on));
    if (!provider.state.empty()) {
      parts.push_back(label(key + "-state", provider.state));
    }
    if (!provider.signIn.empty()) {
      auto open = button(key + "-sign-in", "Sign In",
                         {lifetime_.token(), [this, url = provider.signIn] {
                            host_->perform([this, url] { return signIn(url); });
                          }});
      open.tooltip = provider.signIn;
      parts.push_back(row(key + "-buttons", {std::move(open)}));
    }
    sections.push_back(column(key, std::move(parts)));
  }
  return sections;
}
} // namespace desktop::settings
