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
// SmbFs connect it; and disconnecting one. Which volumes are shares, Volumes knows. SmbFs is asked
// only while the dialog is shown or a share is being disconnected. See
// apps/files/README.md#shares.
namespace desktop::files {
class Volumes;

class Shares {
public:
  struct Options {
    // The dialog changed.
    std::function<void()> changed;

    // A share was connected and is mounted at `target`.
    std::function<void(const std::string &target)> connected;

    // The share mounted at `target` was disconnected, or could not be: `failure` says why.
    std::function<void(const std::string &target, const std::string &failure)> disconnected;
  };

  // `volumes` is listed again as a share comes or goes.
  Shares(base::Executor &executor, ui::WindowHost &host, const ui::Lifetime &lifetime,
         Volumes &volumes, Options options);
  ~Shares();
  Shares(const Shares &) = delete;
  Shares &operator=(const Shares &) = delete;

  // Shows Connect to Server's dialog, unless it is shown.
  void ask();
  bool asking() const { return dialog_ != nullptr; }

  // The dialog as it now is, while asking().
  // `growth` is the text's (Fonts::growth), which each of its rows adds to its height.
  ui::Popup dialog(float growth);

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
  base::Async<bool> disconnecting(std::string target);

  // Reaches SmbFs's Shares, opening it once and again if it ended.
  struct Client;
  base::Async<Client *> client();

  void failed(std::string message);
  void changed();

  base::Executor &executor_;
  ui::WindowHost &host_;
  const ui::Lifetime &lifetime_;
  Volumes &volumes_;
  Options options_;
  std::unique_ptr<Dialog> dialog_;
  std::unique_ptr<Client> client_;
};
} // namespace desktop::files
