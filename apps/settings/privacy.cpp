#include "privacy.h"

#include <base/registry.h>
#include <base/rpc/client.h>
#include <policy.rpc.h>
#include <service_registry.rpc.h>
#include <string>
#include <ui/host.h>
#include <utility>

namespace desktop::settings {
namespace {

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

Form::Page PrivacyPage::page() {
  return {.name = "privacy",
          .heading = "Privacy",
          .view = [this] { return view(); },
          .shown = [this] { perform({}); },
          .status = [this] { return status_; }};
}

ui::Element PrivacyPage::view() {
  using namespace ui;
  std::vector<Element> rows;
  rows.push_back(paragraph(
      "privacy-introduction",
      "What each application may do, as you answered when it was first opened, and the files you "
      "chose for it. What you take away is gone from the next time the application starts."));
  if (loaded_ && applications_.empty()) {
    rows.push_back(
        label("privacy-none", "Nothing has been given to any application.", LabelStyle::Secondary));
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
      parts.push_back(row(id, {label(id + "-text", approved.text), spacer(id + "-gap"),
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
    for (size_t file = 0; file < application.files.size(); ++file) {
      const auto &given = application.files[file];
      auto id = key + "-file" + std::to_string(file);
      parts.push_back(
          row(id, {label(id + "-path", (given.write ? "Change " : "Read ") + given.path),
                   spacer(id + "-gap"),
                   button(id + "-forget", "Forget",
                          {lifetime_.token(),
                           [this, program = application.program, token = given.token] {
                             perform({Change::kForgetFile, program, {}, token});
                           }},
                          enabled)}));
    }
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
  return column("privacy", std::move(rows), {.gap = 12});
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
    done = "Revoked; " + name + " does without it from its next start.";
    break;
  }
  case Change::kForgetFile: {
    auto forget = policy.forgetFileRequest();
    forget.setApplication(request.program.c_str());
    forget.setToken(request.token.c_str());
    status = (co_await forget.send()).status();
    done = "Forgotten; " + name + " is not given the file again.";
    break;
  }
  case Change::kForgetAnswers: {
    auto forget = policy.forgetAnswersRequest();
    forget.setProgram(request.program.c_str());
    status = (co_await forget.send()).status();
    done = name + " asks again the next time it is opened.";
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
    for (auto file : kept.getFiles()) {
      application.files.push_back({file.getPath().cStr(), file.getWrite(), file.getToken().cStr()});
    }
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
