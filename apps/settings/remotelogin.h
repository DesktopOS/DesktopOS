/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's Remote Login page
 *   Desktop Applications
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <policy.capnp.h>
#include <policy.rpc.h>
#include <string>
#include <ui/controls.h>
#include <ui/files/listing.h>
#include <ui/settings/form.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
} // namespace desktop::ui

// The Settings window's Remote Login page: whether other computers may log in to this one with SSH,
// from where, and the keys that may, each with the profile what it runs is under, as the Policy
// service keeps them. What gives more than there was, the person agrees to on the trusted path. See
// README.md#remote-login.
namespace desktop::settings {

class RemoteLoginPage {
public:
  explicit RemoteLoginPage(base::Executor &executor) : executor_(executor) {}

  // The page, for FormWindow's options. It acts through `host`, which attach gives it once the
  // window is made.
  Form::Page page();
  void attach(ui::WindowHost &host);

  // Closes a dialog it shows and ends its waits on the Policy service, before the window is
  // drained.
  void stop();

private:
  // A key that may log in, and what its controls are bound to.
  struct Key {
    std::string key, name, fingerprint, address;
    int64_t used = 0;
    ui::State<std::string> profile;
    ui::State<bool> run;
  };

  // Who is logged in.
  struct Session {
    uint64_t session = 0;
    std::string name, address;
    int64_t began = 0;
  };

  std::vector<ui::Element> view();
  ui::Element access();
  ui::Element connected();
  ui::Element listed(const Key &key, size_t index);
  ui::Element adding();

  // Reads the names of the sandbox profiles there are, and whether the computer stays awake for
  // others to log in, which is the one setting here that is an ordinary one, and changes it.
  void readProfiles();
  void readAwake();
  void saveAwake();
  // Fills the new key's fields from a line of a .pub file.
  void fill(std::string line);
  void choose();

  // Asks the Policy service for a change, and then shows what is so, whether or not it was made.
  // `ask` sends it and answers its status, setting the text to show if it was refused with one.
  using Ask = std::function<base::Async<SystemCallError>(rpc::Policy::Client &, std::string &)>;
  void perform(Ask ask, std::function<void()> made = {});
  base::Async<bool> run(Ask ask, std::function<void()> made);
  void keep(std::string line, std::string name, std::string profile, bool run,
            std::function<void()> made);

  // Waits for another computer to run ssh, and adds the key it offers.
  void addComputer();
  void cancelAdding();

  // Shows each change to what the Policy service keeps, and to this computer's addresses, until
  // stopped.
  base::Task follow();
  base::Task followAddresses();
  void show(::RemoteLogin::Reader login);
  // Sets what the controls are bound to from what is kept.
  void settle();

  base::Executor &executor_;
  ui::WindowHost *host_ = nullptr;
  std::unique_ptr<ui::files::SystemFileDialog> dialog_;
  ui::Lifetime lifetime_;
  std::string status_;

  // What is kept, and the controls that show it.
  bool loaded_ = false, enabled_ = false, tunnels_ = false;
  struct Kept {
    std::string profile;
    bool run = false;
  };
  std::vector<Kept> kept_;
  std::string fingerprint_;
  std::vector<Session> sessions_;
  std::vector<std::string> addresses_;

  // What the local network finds this computer by, or empty.
  std::string localName_;
  ui::State<bool> on_{false}, limited_{false}, awake_{true};
  std::vector<std::unique_ptr<Key>> keys_;
  std::vector<std::string> profiles_;

  // The key being added.
  ui::State<std::string> line_{{}}, name_{{}}, profile_{{}};
  ui::State<bool> run_{false};

  // The connections follow and followAddresses wait on, and the one of a change being made.
  std::shared_ptr<base::rpc::Client> policy_, network_, asking_;

  // Whether the change being made is to add the computer that runs ssh.
  bool waiting_ = false;
  bool busy_ = false, following_ = false, followingAddresses_ = false, stopped_ = false;
};
} // namespace desktop::settings
