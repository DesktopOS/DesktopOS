/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Connecting to shares from Files
 *   Desktop Files
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <functional>
#include <memory>
#include <optional>
#include <smb/status.h>
#include <smb/url.h>
#include <string>
#include <ui/controls.h>
#include <vector>

namespace desktop::base::rpc {
class Client;
}
namespace desktop::ui {
class WindowHost;
}

// Files' part in shares other machines serve (services/smb.md): Connect to Server's dialog, which
// asks for a server, a login when the key agent keeps none the server takes, and a share, and has
// SmbFs connect it; which volumes there are and which folders are shares' mount points, as the
// namespace lists them, for the sidebar, their picture and Disconnect; and disconnecting one. SmbFs
// is asked only while the dialog is shown or a share is being disconnected. See
// apps/files/README.md#shares.
namespace desktop::files {

class Shares {
public:
  struct Options {
    // What is shown changed: the dialog, or which volumes there are or folders are shares.
    std::function<void()> changed;

    // A share was connected and is mounted at `target`.
    std::function<void(const std::string &target)> connected;

    // The share mounted at `target` was disconnected, or could not be: `failure` says why.
    std::function<void(const std::string &target, const std::string &failure)> disconnected;
  };

  Shares(base::Executor &executor, ui::WindowHost &host, const ui::Lifetime &lifetime,
         Options options);
  ~Shares();
  Shares(const Shares &) = delete;
  Shares &operator=(const Shares &) = delete;

  // Shows Connect to Server's dialog, unless it is shown.
  void ask();
  bool asking() const { return dialog_ != nullptr; }

  // The dialog as it now is, while asking().
  // `growth` is the text's (Fonts::growth), which each of its rows adds to its height.
  ui::Popup dialog(float growth);

  // Learns again which volumes there are and which folders are shares' mount points, from the
  // namespace's mounts.
  void refresh();

  // The volumes mounted under /Volumes, local ones and shares, by mount point.
  const std::vector<std::string> &volumes() const { return volumes_; }

  // The mount point of the share `path` is on, if it is on one.
  std::optional<std::string> shareOf(std::string_view path) const;

  // Whether `path` is a share's mount point.
  bool isShare(std::string_view path) const;

  // Unmounts and disconnects the share mounted at `target`.
  void disconnect(std::string target);

  // What a person is told of an outcome SmbFs answered with an NTSTATUS.
  static std::string explain(smb::Status status);

private:
  // Where the dialog has got to: the server's address, a login, or a choice among its shares.
  enum class Step : uint8_t { kAddress, kLogin, kChoice };

  struct Dialog {
    Step step = Step::kAddress;
    ui::State<std::string> address{""};

    // The servers found on the local network, by the name each goes by, with its address, and
    // which is selected. Looked for through `seeking`, while the dialog is shown.
    std::vector<std::pair<std::string, std::string>> servers;
    ui::State<std::optional<size_t>> server{std::nullopt};
    std::shared_ptr<base::rpc::Client> seeking;

    ui::State<std::string> user{""};
    ui::State<std::string> password{""};
    ui::State<bool> remember{true};
    ui::State<bool> save{false};
    ui::State<std::string> share{""};
    std::vector<std::pair<std::string, std::string>> shares;

    // The server and share asked for, with the user typed, once the address is taken.
    smb::Location location;

    // Why the last step failed, and whether a request is in flight, which disables the buttons.
    std::string message;
    bool busy = false;

    ~Dialog();
  };

  ui::Element addressView();
  ui::Element loginView();
  ui::Element choiceView();

  // The buttons a step ends with: `name` doing `action`, and Cancel.
  ui::Element buttons(std::string name, std::function<void()> action);

  // Keeps the dialog's list of servers current until it closes.
  base::Task seek();
  void chooseServer();

  void takeAddress();
  void takeLogin();
  void takeShare();

  // Lists the server's shares, or connects the share, as far as the location names one; a login
  // the agent does not keep, or the server refuses, asks for one.
  base::Async<bool> proceed();
  base::Async<bool> logOn();
  base::Async<bool> listMounts();
  base::Async<bool> disconnecting(std::string target);

  // Reaches SmbFs's Shares, opening it once and again if it ended.
  struct Client;
  base::Async<Client *> client();

  void failed(std::string message);
  void changed();

  base::Executor &executor_;
  ui::WindowHost &host_;
  const ui::Lifetime &lifetime_;
  Options options_;
  std::unique_ptr<Dialog> dialog_;
  std::unique_ptr<Client> client_;

  // Mount points under /Volumes, and those whose sources are smb:// URLs, as the namespace last
  // listed them.
  std::vector<std::string> volumes_, mounted_;
};
} // namespace desktop::files
