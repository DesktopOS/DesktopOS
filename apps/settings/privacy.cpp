#include "privacy.h"

#include <algorithm>
#include <applications/catalog.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cctype>
#include <policy.rpc.h>
#include <service_registry.rpc.h>
#include <string>
#include <ui/host.h>
#include <utility>

namespace desktop::settings {
namespace {

// How wide a section of the page grows, so that a button stays near the line it acts on and the
// introduction's lines stay short enough to read in a wide window.
constexpr float kWidest = 640;

// An application's name as a person knows it: a system program's own, or an installed bundle's,
// the last part of its program's path.
std::string nameOf(const std::string &program) {
  auto slash = program.rfind('/');
  return slash == std::string::npos ? program : program.substr(slash + 1);
}

std::string describe(SystemCallError status) {
  return "error " + std::to_string(static_cast<long>(status)) + ".";
}
} // namespace

void PrivacyPage::attach(ui::WindowHost &host) {
  host_ = &host;
  dialog_ = std::make_unique<ui::files::SystemFileDialog>(executor_, host);
}

void PrivacyPage::stop() {
  if (dialog_) {
    dialog_->cancel();
  }
}

void PrivacyPage::addFolder(const std::string &program, bool write) {
  if (!dialog_ || busy_) {
    return;
  }
  dialog_->show({.mode = ui::files::FileDialog::Mode::Folder,
                 .title = "Choose a Folder for " + nameOf(program) + (write ? " to Change" : ""),
                 .write = write,
                 .application = program,
                 .chosen = [this, program](ui::files::SystemFileDialog::Chosen chosen) {
                   status_ =
                       nameOf(program) + " sees " + chosen.path + " from the next time it starts.";
                   perform({});
                 }});
}

Form::Page PrivacyPage::page() {
  return {.name = "privacy",
          .heading = "Privacy",
          .view = [this] { return view(); },
          .shown = [this] { perform({}); },
          .status = [this] { return status_; }};
}

std::vector<ui::Element> PrivacyPage::view() {
  using namespace ui;
  std::vector<Element> rows;
  rows.push_back(paragraph(
      "privacy-introduction",
      "What you allowed each application when it was first opened, the documents it may open "
      "again, the folders you chose for it, and the keys you let sandboxes and applications use. "
      "Applications also do what "
      "needs no permission, such as showing windows and playing sound, which is not listed. "
      "Whatever you take away, an application does without from the next time it starts. Ask "
      "Again forgets your answers, so that you are asked again at the next opening or use. A "
      "folder you add, an application sees every time it starts, with what is added to it later."));
  if (loaded_ && applications_.empty() && keys_.empty()) {
    rows.push_back(label("privacy-none", "You have not allowed any application anything yet.",
                         LabelStyle::Secondary));
  }

  auto enabled = !busy_;
  for (size_t index = 0; index < applications_.size(); ++index) {
    const auto &application = applications_[index];
    auto key = "privacy-" + std::to_string(index);
    std::vector<Element> parts;
    parts.push_back(label(key + "-name", nameOf(application.program), LabelStyle::Heading));
    if (application.program.starts_with('/')) {
      parts.push_back(label(key + "-path", application.program, LabelStyle::Secondary));
    }
    for (size_t item = 0; item < application.approved.size(); ++item) {
      const auto &approved = application.approved[item];
      auto id = key + "-approved" + std::to_string(item);
      parts.push_back(row(id, {label(id + "-text", "Allowed: " + approved.text),
                               button(id + "-revoke", "Revoke",
                                      {lifetime_.token(),
                                       [this, program = application.program, approved] {
                                         perform({Change::kRevoke, program, approved, {}});
                                       }},
                                      enabled)}));
    }
    for (size_t item = 0; item < application.declined.size(); ++item) {
      auto id = key + "-declined" + std::to_string(item);
      parts.push_back(
          label(id, "Not allowed: " + application.declined[item].text, LabelStyle::Secondary));
    }
    // Recent documents, the files it was given, as one line until shown one by one.
    if (!application.recent.empty()) {
      auto id = key + "-recent";
      auto shown = expanded_.contains(application.program);
      auto count = application.recent.size();
      parts.push_back(row(id, {label(id + "-count", "Recent documents: " + std::to_string(count)),
                               button(id + "-show", shown ? "Hide" : "Show",
                                      {lifetime_.token(),
                                       [this, program = application.program, shown] {
                                         if (shown) {
                                           expanded_.erase(program);
                                         } else {
                                           expanded_.insert(program);
                                         }
                                         if (host_) {
                                           host_->invalidate();
                                         }
                                       }},
                                      enabled),
                               button(id + "-forget", "Forget All",
                                      {lifetime_.token(),
                                       [this, program = application.program] {
                                         perform({Change::kForgetRecent, program, {}, {}});
                                       }},
                                      enabled)}));
      for (size_t file = 0; shown && (file < count); ++file) {
        const auto &given = application.recent[file];
        auto fileId = id + std::to_string(file);
        parts.push_back(
            row(fileId, {label(fileId + "-path", given.path + (given.write ? " (to change)" : "")),
                         button(fileId + "-forget", "Forget",
                                {lifetime_.token(),
                                 [this, program = application.program, path = given.path] {
                                   perform({Change::kForgetRecent, program, {}, path});
                                 }},
                                enabled)}));
      }
    }
    for (size_t folder = 0; folder < application.folders.size(); ++folder) {
      const auto &chosen = application.folders[folder];
      auto id = key + "-folder" + std::to_string(folder);
      parts.push_back(row(id, {label(id + "-path", (chosen.write ? "Sees and changes the folder "
                                                                 : "Sees the folder ") +
                                                       chosen.path),
                               button(id + "-revoke", "Revoke",
                                      {lifetime_.token(),
                                       [this, program = application.program, path = chosen.path] {
                                         perform({Change::kForgetFolder, program, {}, path});
                                       }},
                                      enabled)}));
    }
    parts.push_back(
        row(key + "-add",
            {spacer(key + "-add-gap"),
             button(key + "-add-read", "Add Folder...",
                    {lifetime_.token(),
                     [this, program = application.program] { addFolder(program, false); }},
                    enabled),
             button(key + "-add-write", "Add Folder to Change...",
                    {lifetime_.token(),
                     [this, program = application.program] { addFolder(program, true); }},
                    enabled)}));
    if (!application.approved.empty() || !application.declined.empty()) {
      parts.push_back(
          row(key + "-answers", {spacer(key + "-answers-gap"),
                                 button(key + "-ask", "Ask Again",
                                        {lifetime_.token(),
                                         [this, program = application.program] {
                                           perform({Change::kForgetAnswers, program, {}, {}});
                                         }},
                                        enabled)}));
    }
    rows.push_back(column(key, std::move(parts)));
  }

  // Answers about keys, by who was given them.
  for (size_t index = 0; index < keys_.size();) {
    const auto &first = keys_[index];
    auto key = "privacy-keys-" + std::to_string(index);
    std::vector<Element> parts;
    auto heading = first.asker;
    if (heading.starts_with("the ")) {
      heading = heading.substr(4);
      heading[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(heading[0])));
    }
    parts.push_back(label(key + "-name", heading, LabelStyle::Heading));
    for (; (index < keys_.size()) && (keys_[index].sandbox == first.sandbox); ++index) {
      const auto &answer = keys_[index];
      auto id = key + "-" + std::to_string(index);
      parts.push_back(row(
          id, {label(id + "-text", (answer.allowed ? "May use " : "Not allowed: ") + answer.text),
               button(id + "-ask", "Ask Again",
                      {lifetime_.token(),
                       [this, sandbox = answer.sandbox, identifier = answer.key] {
                         perform({Change::kForgetKey, sandbox, {}, identifier});
                       }},
                      enabled)}));
    }
    rows.push_back(column(key, std::move(parts)));
  }
  for (auto &section : rows) {
    section.width = ui::fill().atMost(kWidest);
  }
  return rows;
}

void PrivacyPage::perform(Request request) {
  if (!host_ || busy_) {
    return;
  }
  busy_ = true;
  host_->perform([this, request = std::move(request)] { return run(request); });
}

base::Async<bool> PrivacyPage::run(Request request) {
  auto opened = co_await base::openService(executor_, "policy");
  if (!opened.ok()) {
    status_ = "Could not reach the Policy service: " + describe(opened.status());
    busy_ = false;
    co_return true;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Policy::kInterfaceId);
  rpc::Policy::Client policy(transport);
  transport.start();

  auto name = nameOf(request.program);
  auto status = SystemCallError::kSuccess;
  std::string done;
  switch (request.change) {
  case Change::kNone:
    break;
  case Change::kRevoke: {
    auto revoke = policy.revokeRequest();
    revoke.setProgram(request.program.c_str());
    auto item = revoke.initItem();
    item.setKind(static_cast<::Item::Kind>(request.item.kind));
    item.setName(request.item.name.c_str());
    item.setWrite(request.item.write);
    status = (co_await revoke.send()).status();
    done = "Taken away. " + name + " does without it from the next time it starts.";
    break;
  }
  case Change::kForgetRecent: {
    auto forget = policy.forgetRecentRequest();
    forget.setApplication(request.program.c_str());
    forget.setPath(request.token.c_str());
    status = (co_await forget.send()).status();
    done = request.token.empty()
               ? "Forgotten. " + name + " is not given its recent documents again."
               : "Forgotten. " + name + " is not given the file again.";
    break;
  }
  case Change::kForgetAnswers: {
    auto forget = policy.forgetAnswersRequest();
    forget.setProgram(request.program.c_str());
    status = (co_await forget.send()).status();
    done = name + " asks again the next time it is opened.";
    break;
  }
  case Change::kForgetFolder: {
    auto forget = policy.forgetFolderRequest();
    forget.setApplication(request.program.c_str());
    forget.setPath(request.token.c_str());
    status = (co_await forget.send()).status();
    done = "Taken away. " + name + " does not see the folder from the next time it starts.";
    break;
  }
  case Change::kForgetKey: {
    auto forget = policy.forgetKeyRequest();
    forget.setSandbox(request.program.c_str());
    forget.setKey(request.token.c_str());
    status = (co_await forget.send()).status();
    done = "Forgotten. You are asked again the next time the key is used there.";
    break;
  }
  }

  auto listed = co_await policy.listRequest().send();
  transport.stop();
  busy_ = false;
  if (!listed.ok()) {
    status_ = "Could not read what applications are allowed: " + describe(listed.status());
    co_return true;
  }
  applications_.clear();
  for (auto kept : listed.results().getApplications()) {
    auto &application = applications_.emplace_back();
    application.program = kept.getApplication().cStr();
    auto items = [](auto list, std::vector<Item> &into) {
      for (auto item : list) {
        into.push_back({static_cast<uint16_t>(item.getKind()), item.getName().cStr(),
                        item.getWrite(), item.getText().cStr()});
      }
    };
    items(kept.getApproved(), application.approved);
    items(kept.getDeclined(), application.declined);
    for (auto file : kept.getRecent()) {
      application.recent.push_back({file.getPath().cStr(), file.getWrite()});
    }
    for (auto folder : kept.getFolders()) {
      application.folders.push_back({folder.getPath().cStr(), folder.getWrite()});
    }
  }

  // Each installed bundle nothing is kept for yet, so that a folder can be added for it.
  applications::Catalog catalog;
  catalog.read();
  for (const auto &bundle : catalog.bundles()) {
    auto program = bundle + "/" + nameOf(bundle);
    if (std::ranges::none_of(
            applications_, [&](const Application &listed) { return listed.program == program; })) {
      applications_.push_back({program, {}, {}, {}, {}});
    }
  }
  keys_.clear();
  for (auto answer : listed.results().getKeys()) {
    keys_.push_back({answer.getSandbox().cStr(), answer.getKey().cStr(), answer.getAllowed(),
                     answer.getAsker().cStr(), answer.getText().cStr()});
  }
  loaded_ = true;
  if (request.change != Change::kNone) {
    status_ = (status == SystemCallError::kSuccess)
                  ? done
                  : "That could not be changed: " + describe(status);
  }
  co_return true;
}
} // namespace desktop::settings
