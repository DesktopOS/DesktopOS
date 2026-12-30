/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's Remote Login page
 *   Desktop Applications
 **********************************************************/
#include "remotelogin.h"
#include <algorithm>
#include <arpa/inet.h>
#include <base/registry.h>
#include <fstream>
#include <locale/locale.h>
#include <network.rpc.h>
#include <settings/pages.h>
#include <settings/sandbox.h>
#include <ui/host.h>
#include <utility>

namespace desktop::settings {
namespace {

// How wide a section grows, so that a button stays near the line it acts on.
constexpr float kWidest = 640;

// The most of a file read for a key, which is one line.
constexpr size_t kLongestLine = 8192;

const std::string kFull(sandbox::kFullAccess);

// The setting that keeps the computer awake while it is plugged in.
constexpr const char *kPower = "system.power";
constexpr const char *kAwake = "awakeForRemoteLogin";

std::string describe(SystemCallError status) {
  switch (status) {
  case SystemCallError::kCanceled:
    return "Nothing was changed.";
  case SystemCallError::kRemote:
    return "Answer this at the computer.";
  case SystemCallError::kNoCall:
    return "There is no screen to ask on.";
  case SystemCallError::kBusy:
    return "A computer is being added already.";
  case SystemCallError::kTimedOut:
    return "No computer connected.";
  default:
    return "Could not change that: error " + std::to_string(static_cast<long>(status)) + ".";
  }
}
} // namespace

Form::Page RemoteLoginPage::page() {
  return {.name = std::string(pages::kRemoteLogin.name),
          .heading = std::string(pages::kRemoteLogin.heading),
          .view = [this] { return view(); },
          .shown =
              [this] {
                status_.clear();
                readProfiles();
                readAwake();
                if (!following_ && !stopped_) {
                  following_ = true;
                  executor_.spawn(follow());
                }
                if (!followingAddresses_ && !stopped_) {
                  followingAddresses_ = true;
                  executor_.spawn(followAddresses());
                }
              },
          .status = [this] { return status_; }};
}

void RemoteLoginPage::attach(ui::WindowHost &host) {
  host_ = &host;
  dialog_ = std::make_unique<ui::files::SystemFileDialog>(executor_, host);
}

void RemoteLoginPage::stop() {
  stopped_ = true;
  if (dialog_) {
    dialog_->cancel();
  }
  cancelAdding();
  for (const auto &connection : {policy_, network_}) {
    if (connection) {
      connection->close();
    }
  }
}

void RemoteLoginPage::readProfiles() {
  profiles_ = {kFull};
  Diagnostic error;
  if (auto store = domain::open(Roots{}, sandbox::kDomain, error)) {
    if (const auto *defined = store->get("profiles"); defined && defined->isObject()) {
      for (const auto &[name, value] : defined->asObject()) {
        if (!filesystem::sameName(name, kFull)) {
          profiles_.push_back(name);
        }
      }
    }
  }
  if (profile_.get().empty()) {
    profile_.set(kFull);
  }
}

void RemoteLoginPage::readAwake() {
  Diagnostic error;
  auto store = domain::open(Roots{}, kPower, error);
  const auto *value = store ? store->get(kAwake) : nullptr;
  awake_.set(!value || !value->isBoolean() || value->asBoolean());
}

void RemoteLoginPage::saveAwake() {
  Diagnostic error;
  auto store = domain::open(Roots{}, kPower, error);
  auto saved = store && store->set(kAwake, Value(awake_.get()), error) && store->save(error);
  status_ = saved ? "" : "Could not save the power settings: " + error.format();
  readAwake();
  host_->invalidate();
}

void RemoteLoginPage::fill(std::string line) {
  // The comment a .pub file ends with says whose key it is, which starts as its name.
  auto end = line.find_last_not_of(" \t\r\n");
  line.resize((end == std::string::npos) ? 0 : end + 1);
  if (name_.get().empty()) {
    auto type = line.find(' ');
    auto key = (type == std::string::npos) ? type : line.find(' ', type + 1);
    if (key != std::string::npos) {
      name_.set(line.substr(key + 1));
    }
  }
  line_.set(std::move(line));
}

void RemoteLoginPage::choose() {
  if (!dialog_ || busy_) {
    return;
  }
  dialog_->show({.title = "Choose a Public Key",
                 .filters = {{.name = "Public keys", .extensions = {"pub"}}},
                 .chosen =
                     [this](ui::files::SystemFileDialog::Chosen chosen) {
                       std::ifstream in(chosen.path, std::ios::binary);
                       std::string text(kLongestLine, '\0');
                       in.read(text.data(), static_cast<std::streamsize>(text.size()));
                       text.resize(static_cast<size_t>(in.gcount()));
                       status_ = text.empty() ? "Could not read " + chosen.path + "." : "";
                       name_.set({});
                       fill(std::move(text));
                       host_->invalidate();
                     },
                 .failed =
                     [this](SystemCallError status) {
                       status_ = "Could not open the file: error " +
                                 std::to_string(static_cast<long>(status)) + ".";
                       host_->invalidate();
                     }});
}

void RemoteLoginPage::perform(Ask ask, std::function<void()> made) {
  if (!host_ || busy_ || stopped_) {
    return;
  }
  busy_ = true;
  host_->perform([this, ask = std::move(ask), made = std::move(made)] { return run(ask, made); });
}

base::Async<bool> RemoteLoginPage::run(Ask ask, std::function<void()> made) {
  auto opened = co_await base::openService(executor_, "policy");
  auto status = opened.status();
  std::string problem;
  if (opened.ok()) {
    asking_ = std::make_shared<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                  rpc::Policy::kInterfaceId);
    // Held past cancelAdding(), since a call it cancels resumes after it.
    auto transport = asking_;
    rpc::Policy::Client policy(*transport);
    transport->start();
    status = co_await ask(policy, problem);
    transport->close();
    asking_.reset();
  }
  busy_ = false;
  waiting_ = false;
  if (status != SystemCallError::kSuccess) {
    status_ = describe(status);
  } else {
    status_ = problem;
    if (problem.empty() && made) {
      made();
    }
  }
  // A change that was made comes through follow; one that was not is undone in its control.
  settle();
  co_return true;
}

void RemoteLoginPage::keep(std::string line, std::string name, std::string profile, bool run,
                           std::function<void()> made) {
  perform(
      [line = std::move(line), name = std::move(name), profile = std::move(profile),
       run](rpc::Policy::Client &policy, std::string &problem) -> base::Async<SystemCallError> {
        auto request = policy.keepRemoteKeyRequest();
        request.setLine(line.c_str());
        request.setName(name.c_str());
        request.setProfile(profile.c_str());
        request.setRun(run);
        auto answer = co_await request.send();
        if (answer.ok()) {
          problem = answer.results().getProblem().cStr();
        }
        co_return answer.status();
      },
      std::move(made));
}

void RemoteLoginPage::addComputer() {
  if (!host_ || busy_ || stopped_) {
    return;
  }
  waiting_ = true;
  status_.clear();
  perform(
      [this, name = name_.get(), profile = profile_.get(), run = run_.get()](
          rpc::Policy::Client &policy, std::string &problem) -> base::Async<SystemCallError> {
        if (!waiting_) {
          co_return SystemCallError::kCanceled;
        }
        auto request = policy.addRemoteComputerRequest();
        request.setName(name.c_str());
        request.setProfile(profile.c_str());
        request.setRun(run);
        auto answer = co_await request.send();
        if (answer.ok()) {
          problem = answer.results().getProblem().cStr();
        }
        // cancelAdding closed the connection.
        co_return waiting_ ? answer.status() : SystemCallError::kCanceled;
      },
      [this] {
        name_.set({});
        run_.set(false);
      });
}

void RemoteLoginPage::cancelAdding() {
  if (std::exchange(waiting_, false) && asking_) {
    asking_->close();
  }
}

base::Task RemoteLoginPage::follow() {
  auto opened = co_await base::openService(executor_, "policy");
  if (opened.ok() && !stopped_) {
    policy_ = std::make_shared<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                  rpc::Policy::kInterfaceId);
    // Held past stop(), since a call it cancels resumes after it.
    auto transport = policy_;
    rpc::Policy::Client client(*transport);
    transport->start();
    for (uint32_t seen = 0; !stopped_;) {
      auto request = client.remoteLoginRequest();
      request.setSeen(seen);
      auto answer = co_await request.send();
      if (!answer.ok() || stopped_) {
        break;
      }
      seen = answer.results().getGeneration();
      show(answer.results().getLogin());
      if (host_) {
        host_->invalidate();
      }
    }
    transport->close();
    policy_.reset();
  } else if (!stopped_) {
    status_ = "Could not reach the Policy service: error " +
              std::to_string(static_cast<long>(opened.status())) + ".";
    host_->invalidate();
  }
  // The service ended, so the next time the page is chosen asks again.
  following_ = false;
}

base::Task RemoteLoginPage::followAddresses() {
  auto opened = co_await base::openService(executor_, "network");
  if (opened.ok() && !stopped_) {
    network_ = std::make_shared<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                   rpc::Network::kInterfaceId);
    auto transport = network_;
    rpc::Network::Client client(*transport);
    transport->start();
    for (uint64_t seen = 0; !stopped_;) {
      auto request = client.configurationRequest();
      request.setSince(seen);
      auto answer = co_await request.send();
      if (!answer.ok() || stopped_) {
        break;
      }
      seen = answer.results().getGeneration();
      addresses_.clear();
      localName_ = answer.results().getLocalName().cStr();
      for (auto interface : answer.results().getInterfaces()) {
        for (auto each : interface.getAddresses()) {
          // A link-local address is no use without naming an interface of the other computer's.
          if ((each.getOrigin() == ::Network::Origin::LOOPBACK) ||
              (each.getOrigin() == ::Network::Origin::LINK_LOCAL)) {
            continue;
          }
          auto address = each.getAddress();
          auto six = address.isIpv6();
          auto bytes = six ? address.getIpv6() : address.getIpv4();
          char text[INET6_ADDRSTRLEN];
          if ((bytes.size() == (six ? 16 : 4)) &&
              inet_ntop(six ? AF_INET6 : AF_INET, bytes.begin(), text, sizeof(text))) {
            addresses_.emplace_back(text);
          }
        }
      }
      host_->invalidate();
    }
    transport->close();
    network_.reset();
  }
  followingAddresses_ = false;
}

void RemoteLoginPage::show(::RemoteLogin::Reader login) {
  enabled_ = login.getEnabled();
  tunnels_ = login.getTunnels();
  fingerprint_ = login.getFingerprint().cStr();
  sessions_.clear();
  for (auto each : login.getSessions()) {
    sessions_.push_back(
        {each.getSession(), each.getName().cStr(), each.getAddress().cStr(), each.getBegan()});
  }
  kept_.clear();
  auto before = std::move(keys_);
  keys_.clear();
  for (auto each : login.getKeys()) {
    kept_.push_back({each.getProfile().cStr(), each.getRun()});
    std::string text = each.getKey().cStr();
    // One shown before keeps its controls, which may be open.
    auto found =
        std::ranges::find_if(before, [&](const auto &key) { return key && (key->key == text); });
    keys_.push_back(found != before.end()
                        ? std::move(*found)
                        : std::unique_ptr<Key>(new Key{.key = text,
                                                       .name = {},
                                                       .fingerprint = {},
                                                       .address = {},
                                                       .profile = ui::State<std::string>({}),
                                                       .run = ui::State<bool>(false)}));
    auto &key = *keys_.back();
    key.name = each.getName().cStr();
    key.fingerprint = each.getFingerprint().cStr();
    key.address = each.getAddress().cStr();
    key.used = each.getUsed();
  }
  loaded_ = true;
  if (!busy_) {
    settle();
  }
}

void RemoteLoginPage::settle() {
  on_.set(enabled_);
  limited_.set(tunnels_);
  for (size_t index = 0; index < keys_.size(); ++index) {
    keys_[index]->profile.set(kept_[index].profile);
    keys_[index]->run.set(kept_[index].run);
  }
}

std::vector<ui::Element> RemoteLoginPage::view() {
  using namespace ui;
  std::vector<Element> sections;
  if (!loaded_) {
    return sections;
  }
  sections.push_back(access());
  if (!sessions_.empty()) {
    sections.push_back(connected());
  }

  std::vector<Element> keys;
  keys.push_back(label("remote-keys", "Keys", LabelStyle::Heading));
  if (keys_.empty()) {
    keys.push_back(label("remote-keys-none", "No key can log in.", LabelStyle::Secondary));
  }
  sections.push_back(column("remote-keys-heading", std::move(keys)));
  for (size_t index = 0; index < keys_.size(); ++index) {
    sections.push_back(listed(*keys_[index], index));
  }
  sections.push_back(adding());
  for (auto &section : sections) {
    section.width = ui::fill().atMost(kWidest);
  }
  return sections;
}

ui::Element RemoteLoginPage::access() {
  using namespace ui;
  auto on =
      checkbox("remote-on", "Let other computers log in with SSH", on_.bind(),
               {lifetime_.token(), [this] {
                  perform([enabled = on_.get()](rpc::Policy::Client &policy,
                                                std::string &) -> base::Async<SystemCallError> {
                    auto request = policy.enableRemoteLoginRequest();
                    request.setEnabled(enabled);
                    co_return (co_await request.send()).status();
                  });
                }});
  auto limited = checkbox(
      "remote-tunnels", "From VPNs only", limited_.bind(),
      {lifetime_.token(), [this] {
         perform([tunnels = limited_.get()](rpc::Policy::Client &policy,
                                            std::string &) -> base::Async<SystemCallError> {
           auto request = policy.limitRemoteLoginRequest();
           request.setTunnels(tunnels);
           co_return (co_await request.send()).status();
         });
       }});
  limited.tooltip = "Refuses connections from the local network.";
  std::vector<Element> parts;
  parts.push_back(std::move(on));
  parts.push_back(std::move(limited));
  auto awake = checkbox("remote-awake", "Stay awake when plugged in", awake_.bind(),
                        {lifetime_.token(), [this] { saveAwake(); }});
  awake.tooltip = "The screen still turns off.";
  parts.push_back(std::move(awake));

  // What the other computer needs to reach this one and to know it by.
  if (enabled_) {
    // The name is found only on the local network.
    auto addresses = (tunnels_ || addresses_.empty()) ? std::string() : localName_;
    for (const auto &address : addresses_) {
      addresses += (addresses.empty() ? "" : ", ") + address;
    }
    auto shown = [](const char *key, std::string text) {
      auto made = label(key, std::move(text));
      made.width = ui::fill();
      return made;
    };
    std::vector<Element> rows;
    rows.push_back(
        labelled("remote-address", label("remote-address-label", "Address"),
                 {shown("remote-address-text", addresses.empty() ? "Not connected" : addresses)}));
    if (!fingerprint_.empty()) {
      auto key = shown("remote-fingerprint-text", fingerprint_);
      key.tooltip = "ssh shows this the first time it connects.";
      rows.push_back(labelled("remote-fingerprint",
                              label("remote-fingerprint-label", "Fingerprint"), {std::move(key)}));
    }
    parts.push_back(grid("remote-reached", std::move(rows)));
  }
  return column("remote-access", std::move(parts));
}

ui::Element RemoteLoginPage::connected() {
  using namespace ui;
  std::vector<Element> parts;
  parts.push_back(label("remote-sessions", "Logged in", LabelStyle::Heading));
  for (const auto &session : sessions_) {
    auto id = "remote-session" + std::to_string(session.session);
    auto who = label(id + "-who", session.name + " from " + session.address + " since " +
                                      locale::Locale().dateTime(session.began));
    who.width = ui::fill();
    auto end = button(id + "-end", "End",
                      {lifetime_.token(),
                       [this, ended = session.session] {
                         perform([ended](rpc::Policy::Client &policy,
                                         std::string &) -> base::Async<SystemCallError> {
                           auto request = policy.endRemoteSessionRequest();
                           request.setSession(ended);
                           auto status = (co_await request.send()).status();
                           // It ended by itself first.
                           co_return (status == SystemCallError::kNotFound)
                               ? SystemCallError::kSuccess
                               : status;
                         });
                       }},
                      !busy_);
    parts.push_back(row(id, {std::move(who), std::move(end)}));
  }
  return column("remote-sessions-list", std::move(parts));
}

ui::Element RemoteLoginPage::listed(const Key &key, size_t index) {
  using namespace ui;
  auto id = "remote-key" + std::to_string(index);
  std::vector<Element> parts;
  parts.push_back(label(id + "-name", key.name, LabelStyle::Heading));
  parts.push_back(label(id + "-fingerprint",
                        key.key.substr(0, key.key.find(' ')) + " " + key.fingerprint,
                        LabelStyle::Secondary));
  parts.push_back(label(id + "-used",
                        key.used ? "Last logged in " + locale::Locale().dateTime(key.used) +
                                       (key.address.empty() ? "" : " from " + key.address)
                                 : "Has not logged in",
                        LabelStyle::Secondary));

  // A profile that is no longer there is shown as the one it has, though nothing can log in with
  // it.
  auto choices = profiles_;
  if (!std::ranges::contains(choices, key.profile.get())) {
    choices.push_back(key.profile.get());
  }
  auto *shown = keys_[index].get();
  Action changed{lifetime_.token(), [this, shown] {
                   keep(shown->key, shown->name, shown->profile.get(), shown->run.get(), {});
                 }};
  auto profile = comboBox(id + "-profile", std::move(choices), key.profile.bind(), changed);
  profile.tooltip = "Applies the next time it logs in.";
  auto remove = button(id + "-remove", "Remove",
                       {lifetime_.token(),
                        [this, removed = key.key] {
                          perform([removed](rpc::Policy::Client &policy,
                                            std::string &) -> base::Async<SystemCallError> {
                            auto request = policy.removeRemoteKeyRequest();
                            request.setKey(removed.c_str());
                            co_return (co_await request.send()).status();
                          });
                        }},
                       !busy_);
  remove.tooltip = "Ends its sessions.";
  parts.push_back(row(id + "-access", {label(id + "-profile-label", "Profile"), std::move(profile),
                                       std::move(remove)}));
  auto run = checkbox(id + "-run", "Can start system programs", key.run.bind(), changed);
  run.tooltip = "With ssh -t and run, such as ssh -t computer run sysinstall.";
  parts.push_back(std::move(run));
  return column(id, std::move(parts));
}

ui::Element RemoteLoginPage::adding() {
  using namespace ui;
  if (waiting_) {
    auto cancel = button("remote-wait-cancel", "Cancel", {lifetime_.token(), [this] {
                                                            cancelAdding();
                                                            host_->invalidate();
                                                          }});
    return column("remote-adding",
                  {label("remote-add-heading", "Add a key", LabelStyle::Heading),
                   paragraph("remote-wait", "On the other computer, run ssh with the address above "
                                            "within two minutes."),
                   row("remote-add-buttons", {std::move(cancel)})});
  }
  std::vector<Element> rows;
  auto line = field("remote-add-line", "Public key", line_.bind(),
                    {.compact = true,
                     .maxLength = kLongestLine,
                     .finished = {lifetime_.token(), [this] { fill(line_.get()); }}});
  line.width = ui::fill();
  line.tooltip = "The line in the other computer's .pub file, such as ~/.ssh/id_ed25519.pub.";
  auto browse =
      button("remote-add-choose", "Choose...", {lifetime_.token(), [this] { choose(); }}, !busy_);
  rows.push_back(labelled("remote-add-key", label("remote-add-line-label", "Public key"),
                          {std::move(line), std::move(browse)}));
  auto name = field("remote-add-name", "Name", name_.bind(), {.compact = true, .maxLength = 64});
  name.width = ui::fill();
  rows.push_back(
      labelled("remote-add-named", label("remote-add-name-label", "Name"), {std::move(name)}));
  rows.push_back(labelled("remote-add-under", label("remote-add-profile-label", "Profile"),
                          {comboBox("remote-add-profile", profiles_, profile_.bind())}));

  auto run = checkbox("remote-add-run", "Can start system programs", run_.bind());
  run.tooltip = "With ssh -t and run, such as ssh -t computer run sysinstall.";
  auto add = button("remote-add", "Add Key",
                    {lifetime_.token(),
                     [this] {
                       keep(line_.get(), name_.get(), profile_.get(), run_.get(), [this] {
                         line_.set({});
                         name_.set({});
                         run_.set(false);
                       });
                     }},
                    !busy_ && !line_.get().empty() && !name_.get().empty());
  auto wait = button("remote-add-computer", "Add a Computer",
                     {lifetime_.token(), [this] { addComputer(); }},
                     !busy_ && enabled_ && line_.get().empty());
  wait.tooltip = "Adds the key another computer offers when it runs ssh.";
  return column("remote-adding", {label("remote-add-heading", "Add a key", LabelStyle::Heading),
                                  grid("remote-add-fields", std::move(rows)), std::move(run),
                                  row("remote-add-buttons", {std::move(add), std::move(wait)})});
}
} // namespace desktop::settings
