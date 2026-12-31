/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The volumes Files lists, and ejecting a disk
 *   Desktop Files
 **********************************************************/
#pragma once
#include "sidebar.h"
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
}

// Which volumes are mounted under /Volumes, as the namespace lists them (Vfs.mounts), for the
// sidebar, their pictures and their menus: which are shares, and which are on a disk that can be
// ejected; and ejecting one (Vfs.eject), with the question asked first where files on it are being
// written and the notice of how it went. See apps/files/README.md#ejecting-a-disk.
namespace desktop::files {

class Volumes {
public:
  using Volume = Sidebar::Volume;

  struct Options {
    // Which volumes there are, the question or the notice changed, or they were first listed.
    std::function<void()> changed;

    // The disk with the volume mounted at `target` was ejected.
    std::function<void(const std::string &target)> ejected;
  };

  Volumes(base::Executor &executor, ui::WindowHost &host, const ui::Lifetime &lifetime,
          Options options)
      : executor_(executor), host_(host), lifetime_(lifetime), options_(std::move(options)) {}
  Volumes(const Volumes &) = delete;
  Volumes &operator=(const Volumes &) = delete;

  // Learns again which there are: refresh() in the background, and list() before it answers.
  void refresh();
  base::Async<bool> list();

  const std::vector<Volume> &all() const { return volumes_; }

  // The volumes whose files' thumbnails are kept on disk, by device number, with what identifies
  // each wherever and whenever it is mounted: the user volume and the shares.
  const std::map<uint64_t, std::string> &lasting() const { return lasting_; }

  // The volume mounted at `path`, or null; and the one `path` is on.
  const Volume *at(std::string_view path) const;
  const Volume *holding(std::string_view path) const;

  // Ejects the disk with the volume mounted at `target`, asking first if anything on it is being
  // written, unless one is being ejected.
  void eject(std::string target);

  // The question, a dialog to declare over the window while asking().
  bool asking() const { return !writing_.empty(); }
  ui::Popup question();

  // What the window says of an ejection, under way or done, until it is closed, or nothing.
  std::optional<ui::Element> notice();

private:
  base::Async<bool> ejecting(std::string target, bool force);
  void changed();

  base::Executor &executor_;
  ui::WindowHost &host_;
  const ui::Lifetime &lifetime_;
  Options options_;
  std::vector<Volume> volumes_;
  std::map<uint64_t, std::string> lasting_;
  bool listed_ = false;

  // The volume whose disk is being ejected, or whose question is asked: the files being written on
  // it, an empty path for one with no name.
  std::string target_;
  std::vector<std::string> writing_;
  bool busy_ = false;
  std::string said_;
};
} // namespace desktop::files
