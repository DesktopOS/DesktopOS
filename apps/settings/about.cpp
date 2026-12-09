/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's About page
 *   Desktop Applications
 **********************************************************/
#include "about.h"
#include <base/registry.h>
#include <base/rpc/client.h>
#include <settings/pages.h>
#include <string_view>
#include <sys/utsname.h>
#include <ui/host.h>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

namespace desktop::settings {
namespace {

// Where the system volume is mounted, and how much of its seal names a build, as sysinstall prints
// one.
constexpr std::string_view kSystem = "/Desktop";
constexpr size_t kSealShown = 12;
} // namespace

AboutPage::AboutPage(base::Executor &executor) : executor_(executor) {
  struct utsname system = {};
  uname(&system);
  version_ = system.release;
  architecture_ = system.machine;
}

Form::Page AboutPage::page() {
  return {.name = std::string(pages::kAbout.name),
          .heading = std::string(pages::kAbout.heading),
          .view = [this] { return view(); },
          .shown = [this] { load(); },
          .status = [] { return std::string(); }};
}

void AboutPage::load() {
  if (!host_ || asked_) {
    return;
  }
  asked_ = true;
  host_->perform([this] { return read(); });
}

base::Async<bool> AboutPage::read() {
  auto opened = co_await base::openService(executor_, "vfs");
  if (!opened.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Vfs::kInterfaceId);
  rpc::Vfs::Client vfs(transport);
  transport.start();
  auto mounts = co_await vfs.mountsRequest().send();
  if (mounts.ok()) {
    for (auto mount : mounts.results().getMounts()) {
      if (std::string_view(mount.getTarget().cStr()) == kSystem) {
        seal_ = mount.getSeal().cStr();
      }
    }
  }
  transport.stop();
  co_return !seal_.empty();
}

std::vector<ui::Element> AboutPage::view() {
  using namespace ui;
  std::vector<Element> parts;
  parts.push_back(label("about-name", "DesktopOS", LabelStyle::Heading));
  parts.push_back(label("about-version", "Version " + version_));
  if (!seal_.empty()) {
    auto seal = label("about-seal", "Seal " + seal_.substr(0, kSealShown));
    seal.tooltip = "The start of the system volume's seal, a digest of its contents, which names "
                   "this build exactly.";
    parts.push_back(std::move(seal));
  }
  parts.push_back(label("about-architecture", "Architecture " + architecture_));
  std::vector<Element> sections;
  sections.push_back(column("about", std::move(parts)));
  return sections;
}
} // namespace desktop::settings
