/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Links and files between Linux's programs and the host's
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "files.h"
#include "places.h"
#include <applications/types.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <functional>
#include <memory>
#include <open.rpc.h>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace desktop::vms::worker {

// What Linux's programs and the host's hand each other: links and files the host's programs open,
// files a person chooses for Linux's programs in the host's dialogs, and lists of files copied or
// dragged. It knows where each side has the files both have, and shares with Linux the files a
// person gives it that no shared folder holds. See services/vms/bridge.md#links-and-files.
//
// Everything runs on the executor it is given, and is called from its thread.
class Exchange {
public:
  using Folders = std::vector<virtio::SharedFolder>;

  // `share` shares folders and files with Linux in place of those shared before.
  Exchange(base::Executor &executor, std::function<void(Folders folders)> share)
      : executor_(executor), share_(std::move(share)) {}

  // The folders a person shared with Linux, which are shared with it beside what was given since.
  void setFolders(Folders folders);

  // Opens an address, or the file or folder at a path in Linux or a file: address, with the host's
  // program for it, and says whether there is one.
  base::Async<bool> open(std::string link);

  // Opens nothing from now on but web addresses at `hosts`, for a guest that reaches no more of the
  // internet: what opens an address or a file may send it elsewhere (links.h).
  void confine(std::vector<std::string> hosts) { hosts_ = std::move(hosts); }

  // A file dialog of the host's for a program in Linux.
  struct Question {
    ::DialogMode mode = ::DialogMode::OPEN;
    std::string title;
    // The name to save as, and the folder to begin in, as Linux has it.
    std::string name;
    std::string folder;
    // The kinds of file offered: each one's name, and its suffixes, with their dots, and types.
    std::vector<std::pair<std::string, std::vector<std::string>>> kinds;
  };

  // One while it is shown, which end() closes.
  class Choosing {
  public:
    void end() {
      ended_ = true;
      if (transport_) {
        transport_->stop();
      }
    }

  private:
    friend class Exchange;
    std::unique_ptr<base::rpc::Client> transport_;
    bool ended_ = false;
  };

  // Asks `question` in `dialog`, a dialog of a window's (Window::makeDialog), and answers with the
  // path chosen, as Linux has it, where Linux can use it by then; or nothing.
  base::Async<std::string> choose(std::shared_ptr<Choosing> choosing, base::Channel dialog,
                                  Question question);

  // Shares files and folders the host gave this program, such as those dropped on one of Linux's
  // windows, where Linux does not have them.
  void give(const std::vector<std::string> &paths);

  // Where the files both sides have are on each.
  Places places{[this](std::string_view path, bool write) { return shared(path, write); }};

private:
  bool shared(std::string_view path, bool write) const;
  void add(std::string path, bool write, bool file);
  base::Async<std::unique_ptr<base::rpc::Client>> connect();
  std::vector<std::string> suffixes(const std::vector<std::string> &patterns);

  base::Executor &executor_;
  std::function<void(Folders folders)> share_;
  Folders folders_;
  // What a person gave Linux since it started.
  Folders given_;
  // The hosts whose addresses may be opened, or unset for anything.
  std::optional<std::vector<std::string>> hosts_;
  // The host's file types, read when first needed.
  std::optional<applications::Types> types_;
};
} // namespace desktop::vms::worker
