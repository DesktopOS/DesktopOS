/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The volumes Files lists, and ejecting a disk
 *   Desktop Files
 **********************************************************/
#include "volumes.h"

#include <algorithm>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <ui/files/browser.h>
#include <ui/host.h>
#include <utility>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

namespace desktop::files {
namespace {
// Whether a request's caller is still there to hear the answer: its lifetime not canceled.
bool alive(const std::weak_ptr<bool> &token) {
  auto held = token.lock();
  return held && *held;
}
} // namespace

void Volumes::refresh() {
  host_.perform([this] { return list(); });
}

base::Async<bool> Volumes::list() {
  auto token = lifetime_.token();
  auto opened = co_await base::openService(executor_, "vfs");
  if (!alive(token) || !opened.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Vfs::kInterfaceId);
  rpc::Vfs::Client vfs(transport);
  transport.start();
  auto answered = co_await vfs.mountsRequest().send();
  transport.stop();
  if (!alive(token) || !answered.ok()) {
    co_return false;
  }
  std::vector<Volume> volumes;
  std::map<uint64_t, std::string> lasting;
  for (auto mount : answered.results().getMounts()) {
    std::string target = mount.getTarget().cStr(), source = mount.getSource().cStr();
    const bool share = source.starts_with("smb://");
    if (share) {
      lasting[mount.getDevice()] = source;
    } else if (mount.getUser() && !mount.getLocked()) {
      lasting[mount.getDevice()] = mount.getIdentifier().cStr();
    }
    if (ui::files::parent(target) == "/Volumes") {
      volumes.push_back(
          {.path = std::move(target), .share = share, .ejectable = mount.getEjectable()});
    }
  }
  if (volumes != volumes_ || lasting != lasting_ || !listed_) {
    listed_ = true;
    volumes_ = std::move(volumes);
    lasting_ = std::move(lasting);
    changed();
  }
  co_return true;
}

const Volumes::Volume *Volumes::at(std::string_view path) const {
  const auto *volume = holding(path);
  return volume && ui::files::within(volume->path, path) ? volume : nullptr;
}

const Volumes::Volume *Volumes::holding(std::string_view path) const {
  auto found = std::ranges::find_if(
      volumes_, [&](const Volume &volume) { return ui::files::within(path, volume.path); });
  return found == volumes_.end() ? nullptr : &*found;
}

void Volumes::eject(std::string target) {
  if (busy_ || asking()) {
    return;
  }
  host_.perform([this, target = std::move(target)] { return ejecting(target, false); });
}

base::Async<bool> Volumes::ejecting(std::string target, bool force) {
  auto token = lifetime_.token();
  auto name = ui::files::leaf(target);
  target_ = target;
  busy_ = true;
  said_ = "Ejecting " + name + "\u2026";
  changed();

  auto status = SystemCallError::kUnexpected;
  std::vector<std::string> writing;
  auto opened = co_await base::openService(executor_, "vfs");
  if (opened.ok()) {
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Vfs::kInterfaceId);
    rpc::Vfs::Client vfs(transport);
    transport.start();
    auto request = vfs.ejectRequest();
    request.setTarget(target.c_str());
    request.setForce(force);
    auto answered = co_await request.send();
    transport.stop();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
    if (answered.ok()) {
      for (auto path : answered.results().getWriting()) {
        writing.emplace_back(path.cStr());
      }
    }
  }
  if (!alive(token)) {
    co_return false;
  }
  busy_ = false;
  if (!writing.empty()) {
    said_.clear();
    writing_ = std::move(writing);
    changed();
    co_return true;
  }

  if (status != SystemCallError::kSuccess) {
    base::logError("%s could not be ejected (%ld).", target.c_str(), static_cast<long>(status));
  }
  switch (status) {
  case SystemCallError::kSuccess:
    said_ = name + " can be removed.";
    break;
  case SystemCallError::kUnexpected:
    said_ = "Could not eject " + name + ": not everything could be written to it.";
    break;
  case SystemCallError::kBusy:
    said_ = "Could not eject " + name + ": the system is running from its disk.";
    break;
  case SystemCallError::kNotFound:
    said_ = name + " is not connected.";
    break;
  default:
    said_ = "Could not eject " + name + ".";
    break;
  }
  (void)co_await list();
  if (alive(token)) {
    if (status == SystemCallError::kSuccess && options_.ejected) {
      options_.ejected(target);
    }
    changed();
  }
  co_return status == SystemCallError::kSuccess;
}

ui::Popup Volumes::question() {
  auto cancel = ui::Action{lifetime_.token(), [this] {
                             writing_.clear();
                             changed();
                           }};
  auto eject = ui::Action{lifetime_.token(), [this] {
                            writing_.clear();
                            host_.perform([this] { return ejecting(target_, true); });
                          }};
  const auto &first = writing_.front();
  auto what = writing_.size() > 1 ? std::to_string(writing_.size()) + " files are"
              : first.empty()     ? std::string("A file is")
                                  : ui::files::leaf(first) + " is";
  return ui::question(
      "eject", "Eject",
      {ui::paragraph("question", what + " still being written to " + ui::files::leaf(target_) +
                                     ". Ejecting now leaves " +
                                     (writing_.size() > 1 ? "them" : "it") + " incomplete.")},
      {ui::defaultButton("keep", "Cancel", cancel), ui::button("eject", "Eject", eject)}, cancel);
}

std::optional<ui::Element> Volumes::notice() {
  if (said_.empty()) {
    return std::nullopt;
  }
  auto said = ui::paragraph("said", said_);
  said.width = ui::fill();
  std::vector<ui::Element> parts{std::move(said)};
  if (!busy_) {
    parts.push_back(ui::button("close", "Close", {lifetime_.token(), [this] {
                                                    said_.clear();
                                                    changed();
                                                  }}));
  }
  return ui::notice("ejecting", {ui::row("ejection", std::move(parts), {.alignTop = true})});
}

void Volumes::changed() {
  if (options_.changed) {
    options_.changed();
  }
}
} // namespace desktop::files
