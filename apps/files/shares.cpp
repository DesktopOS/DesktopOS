/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Connecting to shares from Files
 *   Desktop Files
 **********************************************************/
#include "shares.h"

#include <algorithm>
#include <base/channel.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cctype>
#include <smbfs.capnp.h>
#include <smbfs.rpc.h>
#include <stdio.h>
#include <ui/files/browser.h>
#include <ui/host.h>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

namespace desktop::files {
namespace {

constexpr float kDialogWidth = 400;

// Shares a server lists past which they are offered in a drop-down list rather than a radio button
// each, so the dialog stays a size a window holds.
constexpr size_t kMostRadioButtons = 8;

// Whether a request's caller is still there to hear the answer: its lifetime not canceled.
bool alive(const std::weak_ptr<bool> &token) {
  auto held = token.lock();
  return held && *held;
}

// An address as a person may write one: a name or address alone, smb://, or Windows'
// \\server\share, trimmed, with a backslash taken as a slash.
std::string addressUrl(std::string address) {
  auto blank = [](char character) { return (character == ' ') || (character == '\t'); };
  while (!address.empty() && blank(address.front())) {
    address.erase(address.begin());
  }
  while (!address.empty() && blank(address.back())) {
    address.pop_back();
  }
  std::replace(address.begin(), address.end(), '\\', '/');
  if (address.starts_with("smb://")) {
    return address;
  }
  while (address.starts_with('/')) {
    address.erase(address.begin());
  }
  return "smb://" + address;
}
} // namespace

struct Shares::Client {
  base::rpc::Client transport;
  rpc::Shares::Client shares;

  Client(base::Executor &executor, base::Channel channel)
      : transport(executor, std::move(channel), rpc::Shares::kInterfaceId), shares(transport) {
    transport.start();
  }
  ~Client() { transport.stop(); }
};

Shares::Dialog::~Dialog() {
  if (seeking) {
    seeking->close();
  }
}

Shares::Shares(base::Executor &executor, ui::WindowHost &host, const ui::Lifetime &lifetime,
               Options options)
    : executor_(executor), host_(host), lifetime_(lifetime), options_(std::move(options)) {}

Shares::~Shares() = default;

std::string Shares::explain(smb::Status status) {
  switch (status) {
  case smb::kLogonFailure:
    return "The server refused that user name or password.";
  case smb::kNoPassword:
    return "Log on to the server.";
  case smb::kAccessDenied:
    return "The server refused access.";
  case smb::kBadNetworkName:
    return "The server has no share by that name.";
  case smb::kNameNotResolved:
    return "No server by that name could be found.";
  case smb::kConnectionRefused:
  case smb::kHostUnreachable:
  case smb::kNetworkUnreachable:
  case smb::kIoTimeout:
    return "The server could not be reached.";
  case smb::kDialectRefused:
    return "The server does not speak SMB 3.1.1.";
  case smb::kObjectNameCollision:
    return "Another volume has the share's name.";
  default:
    break;
  }
  if (const auto *described = smb::describe(status)) {
    std::string text = described;
    text.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(text.front())));
    return "The server answered: " + text + ".";
  }
  char text[64];
  snprintf(text, sizeof(text), "The server answered 0x%08x.", static_cast<unsigned>(status));
  return text;
}

void Shares::ask() {
  if (!dialog_) {
    dialog_ = std::make_unique<Dialog>();
    executor_.spawn(seek());
    changed();
  }
}

ui::Popup Shares::dialog(float growth) {
  auto cancel = ui::Action{lifetime_.token(), [this] {
                             dialog_.reset();
                             changed();
                           }};
  // Each step is a dialog of its own, sized for what it holds, since a dialog keeps the size it
  // opened with; the next opens as the last closes. The heights allow a line more than the step's
  // text takes at its shortest, for a long server name or message, and grow with the text for each
  // line and row: the login step has nine, the address five more for the servers found, and the
  // choice the shares and four more.
  ui::Element content;
  float height = 0;
  std::string step;
  switch (dialog_->step) {
  case Step::kAddress:
    content = addressView();
    height = 330 + 14 * growth;
    step = "address";
    break;
  case Step::kLogin:
    content = loginView();
    height = 222 + 9 * growth;
    step = "login";
    break;
  case Step::kChoice:
    content = choiceView();
    height = (dialog_->shares.size() > kMostRadioButtons)
                 ? 134 + 5 * growth
                 : 108 + (22 + growth) * static_cast<float>(dialog_->shares.size()) + 4 * growth;
    step = "choice";
    break;
  }
  auto popup = ui::dialog("connect-" + step, "Connect to Server", std::move(content), kDialogWidth,
                          height, cancel);
  popup.focus = true;
  popup.escape = true;
  // A login whose user is known goes straight to its password.
  if ((dialog_->step == Step::kLogin) && !dialog_->user.get().empty()) {
    popup.focusOn = "password";
  }
  return popup;
}

ui::Element Shares::buttons(std::string name, std::function<void()> action) {
  auto cancel = ui::Action{lifetime_.token(), [this] {
                             dialog_.reset();
                             changed();
                           }};
  return ui::row("answer",
                 {ui::spacer("gap"),
                  ui::defaultButton("go", std::move(name), {lifetime_.token(), std::move(action)},
                                    !dialog_->busy),
                  ui::button("cancel", "Cancel", cancel)});
}

ui::Element Shares::addressView() {
  std::vector<ui::Element> rows;
  rows.push_back(ui::paragraph(
      "about",
      "A server's name or address, optionally with a share: nas.local or smb://nas.local/Media."));
  rows.push_back(ui::field("address", "Server", dialog_->address.bind()));
  rows.push_back(ui::label("found", dialog_->servers.empty()
                                        ? "Looking for servers on the local network..."
                                        : "Servers on the local network:"));
  std::vector<std::string> names;
  for (const auto &[name, address] : dialog_->servers) {
    names.push_back(name);
  }
  auto servers = ui::listBox("servers", std::move(names), dialog_->server.bind(),
                             {lifetime_.token(), [this] { chooseServer(); }});
  servers.width = ui::fill();
  servers.height = ui::fixed(80);
  rows.push_back(std::move(servers));
  rows.push_back(ui::field("user", "User name (optional)", dialog_->user.bind()));
  rows.push_back(ui::checkbox("save", "Connect at startup", dialog_->save.bind()));
  rows.push_back(ui::paragraph("message", dialog_->busy ? "Connecting..." : dialog_->message,
                               ui::LabelStyle::Secondary));
  rows.push_back(buttons("Connect", [this] { takeAddress(); }));
  return ui::column("address-step", std::move(rows));
}

ui::Element Shares::loginView() {
  std::vector<ui::Element> rows;
  rows.push_back(ui::paragraph("about", "Log on to " + dialog_->location.loginHost() + "."));
  rows.push_back(ui::field("user", "User name", dialog_->user.bind()));
  rows.push_back(ui::field("password", "Password", dialog_->password.bind(), {.secret = true}));
  rows.push_back(ui::checkbox("remember", "Remember the password", dialog_->remember.bind()));
  rows.push_back(ui::paragraph("message", dialog_->busy ? "Logging on..." : dialog_->message,
                               ui::LabelStyle::Secondary));
  rows.push_back(buttons("Log On", [this] { takeLogin(); }));
  return ui::column("login-step", std::move(rows));
}

ui::Element Shares::choiceView() {
  std::vector<ui::Element> rows;
  rows.push_back(ui::paragraph("about", "Shares on " + dialog_->location.loginHost() + ":"));
  if (dialog_->shares.size() > kMostRadioButtons) {
    std::vector<std::string> names;
    for (const auto &[name, remark] : dialog_->shares) {
      names.push_back(name);
    }
    rows.push_back(ui::comboBox("share", std::move(names), dialog_->share.bind()));
  } else {
    for (size_t index = 0; index < dialog_->shares.size(); ++index) {
      const auto &[name, remark] = dialog_->shares[index];
      rows.push_back(ui::radioButton("share-" + std::to_string(index),
                                     remark.empty() ? name : name + " (" + remark + ")", name,
                                     dialog_->share.bind()));
    }
  }
  rows.push_back(ui::checkbox("save", "Connect at startup", dialog_->save.bind()));
  rows.push_back(ui::paragraph("message", dialog_->busy ? "Connecting..." : dialog_->message,
                               ui::LabelStyle::Secondary));
  rows.push_back(buttons("Connect", [this] { takeShare(); }));
  return ui::column("choice-step", std::move(rows));
}

base::Task Shares::seek() {
  auto token = lifetime_.token();
  auto opened = co_await base::openService(executor_, "smb");
  if (!alive(token) || !dialog_ || dialog_->seeking || !opened.ok()) {
    co_return;
  }
  auto transport = std::make_shared<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                       rpc::Shares::kInterfaceId);
  dialog_->seeking = transport;
  transport->start();
  rpc::Shares::Client shares(*transport);
  for (uint64_t seen = 0;;) {
    auto request = shares.serversRequest();
    request.setSince(seen);
    auto answered = co_await request.send();
    if (!answered.ok() || !alive(token) || !dialog_ || (dialog_->seeking != transport)) {
      co_return;
    }
    seen = answered.results().getGeneration();

    // The one selected stays so wherever it is now.
    auto chosen = dialog_->server.get();
    auto address = chosen ? dialog_->servers[*chosen].second : std::string();
    dialog_->servers.clear();
    chosen.reset();
    for (auto server : answered.results().getServers()) {
      if (!address.empty() && (address == server.getAddress().cStr())) {
        chosen = dialog_->servers.size();
      }
      dialog_->servers.emplace_back(server.getName().cStr(), server.getAddress().cStr());
    }
    dialog_->server.set(chosen);
    changed();
  }
}

void Shares::chooseServer() {
  if (auto chosen = dialog_->server.get(); chosen && (*chosen < dialog_->servers.size())) {
    dialog_->address.set(dialog_->servers[*chosen].second);
    changed();
  }
}

void Shares::takeAddress() {
  smb::Location location;
  if (!smb::parse(addressUrl(dialog_->address.get()), location)) {
    failed("That is not a server's name or address.");
    return;
  }
  // A user typed names the login, as DOMAIN\USER for one of a domain; none takes the one the key
  // agent keeps for the server.
  if (auto user = dialog_->user.get(); !user.empty()) {
    auto backslash = user.find('\\');
    location.domain = (backslash == std::string::npos) ? std::string() : user.substr(0, backslash);
    location.user = (backslash == std::string::npos) ? user : user.substr(backslash + 1);
  } else if (!location.user.empty()) {
    dialog_->user.set(location.loginUser());
  }
  location.path.clear();
  dialog_->location = std::move(location);
  dialog_->message.clear();
  dialog_->busy = true;
  host_.perform([this] { return proceed(); });
}

void Shares::takeLogin() {
  auto user = dialog_->user.get();
  if (user.empty() || dialog_->password.get().empty()) {
    failed("Enter a user name and password.");
    return;
  }
  auto backslash = user.find('\\');
  dialog_->location.domain =
      (backslash == std::string::npos) ? std::string() : user.substr(0, backslash);
  dialog_->location.user = (backslash == std::string::npos) ? user : user.substr(backslash + 1);
  dialog_->message.clear();
  dialog_->busy = true;
  host_.perform([this] { return logOn(); });
}

void Shares::takeShare() {
  if (dialog_->share.get().empty()) {
    failed("Choose a share.");
    return;
  }
  dialog_->location.share = dialog_->share.get();
  dialog_->message.clear();
  dialog_->busy = true;
  host_.perform([this] { return proceed(); });
}

base::Async<Shares::Client *> Shares::client() {
  if (client_ && !client_->transport.finished()) {
    co_return client_.get();
  }
  client_.reset();
  auto opened = co_await base::openService(executor_, "smb");
  if (!opened.ok()) {
    base::logError("SmbFs could not be opened (%ld).", static_cast<long>(opened.status()));
    co_return nullptr;
  }
  client_ = std::make_unique<Client>(executor_, opened.handles.service.take());
  co_return client_.get();
}

base::Async<bool> Shares::proceed() {
  auto token = lifetime_.token();
  auto location = dialog_->location;
  auto *reached = co_await client();
  if (!alive(token) || !dialog_) {
    co_return false;
  }
  if (!reached) {
    failed("Shares cannot be connected now.");
    co_return false;
  }

  smb::Status status = smb::kSuccess;
  std::string target;
  std::vector<std::pair<std::string, std::string>> listed;
  if (location.share.empty()) {
    auto request = reached->shares.listRequest();
    request.setUrl(location.url().c_str());
    auto answered = co_await request.send();
    if (!alive(token) || !dialog_) {
      co_return false;
    }
    if (!answered.ok()) {
      failed("That is not a server's name or address.");
      co_return false;
    }
    status = answered.results().getStatus();
    for (auto share : answered.results().getShares()) {
      listed.emplace_back(share.getName().cStr(), share.getRemark().cStr());
    }
  } else {
    auto request = reached->shares.connectRequest();
    request.setUrl(location.url().c_str());
    request.setSave(dialog_->save.get());
    auto answered = co_await request.send();
    if (!alive(token) || !dialog_) {
      co_return false;
    }
    if (!answered.ok()) {
      failed("The share could not be connected.");
      co_return false;
    }
    status = answered.results().getStatus();
    target = answered.results().getTarget().cStr();
  }

  dialog_->busy = false;
  if ((status == smb::kNoPassword) || (status == smb::kLogonFailure)) {
    // The login is asked for, saying why only when one the agent keeps was refused.
    dialog_->step = Step::kLogin;
    dialog_->password.set("");
    dialog_->message = (status == smb::kLogonFailure) ? explain(status) : std::string();
    if (dialog_->user.get().empty() && !location.user.empty()) {
      dialog_->user.set(location.loginUser());
    }
    changed();
    co_return true;
  }
  if (status) {
    failed(explain(status));
    co_return true;
  }
  if (location.share.empty()) {
    std::sort(listed.begin(), listed.end());
    if (listed.empty()) {
      failed("The server has no file shares.");
      co_return true;
    }
    dialog_->shares = std::move(listed);
    dialog_->share.set(dialog_->shares.front().first);
    dialog_->step = Step::kChoice;
    dialog_->message.clear();
    changed();
    co_return true;
  }
  dialog_.reset();
  (void)co_await listMounts();
  if (alive(token)) {
    if (options_.connected) {
      options_.connected(target);
    }
    changed();
  }
  co_return true;
}

base::Async<bool> Shares::logOn() {
  auto token = lifetime_.token();
  auto location = dialog_->location;
  auto password = dialog_->password.get();
  auto remember = dialog_->remember.get();
  auto *reached = co_await client();
  if (!alive(token) || !dialog_) {
    co_return false;
  }
  if (!reached) {
    failed("Shares cannot be connected now.");
    co_return false;
  }
  // The login names the server alone; the share, if any, is connected next.
  auto server = location;
  server.share.clear();
  auto request = reached->shares.logOnRequest();
  request.setUrl(server.url().c_str());
  request.setPassword(password.c_str());
  request.setRemember(remember);
  auto answered = co_await request.send();
  if (!alive(token) || !dialog_) {
    co_return false;
  }
  if (!answered.ok()) {
    failed("Enter a user name and password.");
    co_return false;
  }
  if (auto status = answered.results().getStatus()) {
    failed(explain(status));
    co_return true;
  }
  dialog_->password.set("");
  dialog_->step = Step::kAddress;
  co_return co_await proceed();
}

void Shares::refresh() {
  host_.perform([this] { return listMounts(); });
}

base::Async<bool> Shares::listMounts() {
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
  std::vector<std::string> volumes, mounted;
  for (auto mount : answered.results().getMounts()) {
    std::string target = mount.getTarget().cStr();
    if (std::string_view(mount.getSource().cStr()).starts_with("smb://")) {
      mounted.push_back(target);
    }
    if (ui::files::parent(target) == "/Volumes") {
      volumes.push_back(std::move(target));
    }
  }
  if (volumes != volumes_ || mounted != mounted_) {
    volumes_ = std::move(volumes);
    mounted_ = std::move(mounted);
    changed();
  }
  co_return true;
}

std::optional<std::string> Shares::shareOf(std::string_view path) const {
  for (const auto &target : mounted_) {
    if (ui::files::within(path, target)) {
      return target;
    }
  }
  return std::nullopt;
}

bool Shares::isShare(std::string_view path) const {
  return std::any_of(mounted_.begin(), mounted_.end(), [&](const std::string &target) {
    return ui::files::within(path, target) && ui::files::within(target, path);
  });
}

void Shares::disconnect(std::string target) {
  host_.perform([this, target = std::move(target)] { return disconnecting(target); });
}

base::Async<bool> Shares::disconnecting(std::string target) {
  auto token = lifetime_.token();
  auto *reached = co_await client();
  if (!alive(token)) {
    co_return false;
  }
  std::string failure;
  if (!reached) {
    failure = "Shares cannot be disconnected now.";
  } else {
    auto request = reached->shares.disconnectRequest();
    request.setTarget(target.c_str());
    auto answered = co_await request.send();
    if (!alive(token)) {
      co_return false;
    }
    if (!answered.ok()) {
      failure = (answered.status() == SystemCallError::kNotFound)
                    ? "No share is connected at " + target + "."
                    : "The share could not be disconnected.";
    }
  }
  (void)co_await listMounts();
  if (alive(token) && options_.disconnected) {
    options_.disconnected(target, failure);
  }
  co_return failure.empty();
}

void Shares::failed(std::string message) {
  if (dialog_) {
    dialog_->busy = false;
    dialog_->message = std::move(message);
  }
  changed();
}

void Shares::changed() {
  if (options_.changed) {
    options_.changed();
  }
}
} // namespace desktop::files
