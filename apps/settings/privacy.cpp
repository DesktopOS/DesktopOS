#include "privacy.h"
#include <settings/pages.h>

#include <algorithm>
#include <applications/catalog.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cctype>
#include <functional>
#include <optional>
#include <policy.rpc.h>
#include <service_registry.rpc.h>
#include <string>
#include <ui/host.h>
#include <utility>

namespace desktop::settings {
namespace {

// How wide a section of the page grows, so that a button stays near the line it acts on, how tall a
// row of the table is before the text grows, how many it shows before it scrolls, and how much its
// frame adds. Its header and rows grow with the text.
constexpr float kWidest = 640;
constexpr float kRow = 18;
constexpr size_t kRows = 8;
constexpr float kFrame = 4;

// How the Loader names an opened application's sandbox: this, then its program's name.
constexpr std::string_view kApplicationSandbox = "app-";

// An application's name as a person knows it: a system program's own, or an installed bundle's,
// the last part of its program's path.
std::string nameOf(const std::string &program) {
  auto slash = program.rfind('/');
  return slash == std::string::npos ? program : program.substr(slash + 1);
}

std::string describe(SystemCallError status) {
  return "error " + std::to_string(static_cast<long>(status)) + ".";
}

// What an approved use lets an application do, in a word or two for the table; the review sheet's
// words for anything else.
template <typename Item> std::string shortName(const Item &item) {
  static constexpr std::pair<std::string_view, const char *> kShort[] = {
      {"network:internet", "Internet"},
      {"network:local", "Local network"},
      {"wireless", "Wi-Fi"},
      {"camera", "Camera"},
      {"microphone", "Microphone"},
      {"windows:interrupt", "Interrupting"},
      {"devices:hid", "Input devices"},
      {"devices:hid:controllers", "Game controllers"},
      {"vms.docker", "Docker"},
      {"vms:inspect", "Settings and activity"},
      {"vms.guests", "Virtual machines"}};
  for (const auto &[name, shown] : kShort) {
    if (item.name == name) {
      return shown;
    }
  }
  return item.text;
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
                 .chosen =
                     [this, program](ui::files::SystemFileDialog::Chosen chosen) {
                       status_ = "Added " + chosen.path + " for " + nameOf(program) +
                                 ". Applies the next time it starts.";
                       perform({});
                     },
                 .failed =
                     [this, program](SystemCallError status) {
                       // The Open service's answer for a program that is not there.
                       status_ = "Could not add a folder: " +
                                 (status == SystemCallError::kInvalid
                                      ? nameOf(program) + " is not installed."
                                      : describe(status));
                       host_->invalidate();
                     }});
}

Form::Page PrivacyPage::page() {
  return {.name = std::string(pages::kPrivacy.name),
          .heading = std::string(pages::kPrivacy.heading),
          .view = [this] { return view(); },
          .shown = [this] { perform({}); },
          .status = [this] { return status_; }};
}

std::vector<ui::Element> PrivacyPage::view() {
  using namespace ui;
  std::vector<Element> sections;
  if (loaded_ && rows_.empty()) {
    sections.push_back(label("privacy-none", "No application has been allowed anything yet.",
                             LabelStyle::Secondary));
  } else if (!rows_.empty()) {
    sections.push_back(table());
    if (auto index = selected_.get(); index && (*index < rows_.size())) {
      sections.push_back(details(rows_[*index]));
    }
  }
  for (auto &section : sections) {
    section.width = ui::fill().atMost(kWidest);
  }
  return sections;
}

ui::Element PrivacyPage::table() {
  using namespace ui;
  ui::Table table;
  table.columns = {{"name", "Application", fill(2)}, {"allowed", "Allowed", fill(3)}};
  table.count = rows_.size();
  table.row = [this](size_t index) {
    if (index >= rows_.size()) {
      return TableRow{};
    }
    const auto &row = rows_[index];
    TableRow made;
    made.cells = {row.name, summary(row)};
    made.identity = row.identity;
    return made;
  };
  table.selected = selected_.bind();
  table.selectionChanged = {lifetime_.token(), [this] {
                              auto index = selected_.get();
                              chosen_ = index && (*index < rows_.size()) ? rows_[*index].identity
                                                                         : std::string();
                            }};
  table.keepSelection = true;
  auto shown = ui::table("privacy-applications", std::move(table));
  shown.label = "Applications";
  auto rows = std::clamp<size_t>(rows_.size(), 3, kRows);
  shown.height =
      textHeight(kRow * static_cast<float>(1 + rows) + kFrame, static_cast<float>(1 + rows));
  return shown;
}

std::string PrivacyPage::summary(const Row &row) const {
  std::vector<std::string> parts;
  auto counted = [&](size_t count, const char *one, const char *many) {
    if (count) {
      parts.push_back(std::to_string(count) + " " + (count == 1 ? one : many));
    }
  };
  if (row.application) {
    const auto &application = applications_[*row.application];
    size_t folders = application.folders.size();
    for (const auto &item : application.approved) {
      if (item.kind == static_cast<uint16_t>(::Item::Kind::FOLDER)) {
        ++folders;
      } else {
        parts.push_back(shortName(item));
      }
    }
    counted(folders, "folder", "folders");
    counted(application.recent.size(), "recent document", "recent documents");
    counted(application.entries.size(), "entry in Apps", "entries in Apps");
  }
  counted(static_cast<size_t>(
              std::ranges::count_if(row.keys, [&](size_t index) { return keys_[index].allowed; })),
          "key", "keys");
  std::string text;
  for (const auto &part : parts) {
    text += (text.empty() ? "" : ", ") + part;
  }
  return text;
}

ui::Element PrivacyPage::details(const Row &shown) {
  using namespace ui;
  auto enabled = !busy_;
  std::vector<Element> parts;
  parts.push_back(label("privacy-name", shown.name, LabelStyle::Heading));
  // What the row is, with the button that acts on it after.
  auto acting = [&](std::string id, std::string text, Element button, LabelStyle style = {}) {
    parts.push_back(row(id, {label(id + "-text", std::move(text), style), std::move(button)}));
  };
  auto pressed = [&](std::string id, std::string text, std::string tooltip,
                     std::function<void()> run) {
    auto made =
        button(std::move(id), std::move(text), {lifetime_.token(), std::move(run)}, enabled);
    made.tooltip = std::move(tooltip);
    return made;
  };

  if (shown.application) {
    const auto &application = applications_[*shown.application];
    const auto &program = application.program;
    if (program.starts_with('/')) {
      parts.push_back(label("privacy-path", program, LabelStyle::Secondary));
    }
    for (size_t item = 0; item < application.approved.size(); ++item) {
      const auto &approved = application.approved[item];
      auto id = "privacy-approved" + std::to_string(item);
      acting(id, approved.text,
             pressed(
                 id + "-revoke", "Revoke", "Applies the next time it starts.",
                 [this, program, approved] { perform({Change::kRevoke, program, approved, {}}); }));
    }
    for (size_t item = 0; item < application.declined.size(); ++item) {
      parts.push_back(label("privacy-declined" + std::to_string(item),
                            "Not allowed: " + application.declined[item].text,
                            LabelStyle::Secondary));
    }
    for (size_t folder = 0; folder < application.folders.size(); ++folder) {
      const auto &chosen = application.folders[folder];
      auto id = "privacy-folder" + std::to_string(folder);
      acting(id, (chosen.write ? "Reads and changes " : "Reads ") + chosen.path,
             pressed(id + "-remove", "Remove", "Applies the next time it starts.",
                     [this, program, path = chosen.path] {
                       perform({Change::kForgetFolder, program, {}, path});
                     }));
    }
    for (size_t entry = 0; entry < application.entries.size(); ++entry) {
      const auto &kept = application.entries[entry];
      auto id = "privacy-entry" + std::to_string(entry);
      acting(id, "Listed in Apps: " + kept.name,
             pressed(id + "-remove", "Remove", "Removes the entry from Apps.",
                     [this, program, identifier = kept.id] {
                       perform({Change::kForgetEntry, program, {}, identifier});
                     }));
    }
    parts.push_back(row(
        "privacy-add",
        {spacer("privacy-add-gap"),
         pressed("privacy-add-read", "Add Folder...", "Lets it read a folder every time it starts.",
                 [this, program] { addFolder(program, false); }),
         pressed("privacy-add-write", "Add Writable Folder...",
                 "Lets it read and change a folder every time it starts.",
                 [this, program] { addFolder(program, true); })}));
    // Recent documents, the files it was given, as one line until shown one by one.
    if (!application.recent.empty()) {
      auto listed = expanded_.contains(program);
      auto count = application.recent.size();
      auto counted = label("privacy-recent-count", "Recent documents: " + std::to_string(count));
      counted.tooltip = "Documents you opened with it. It can open them again.";
      parts.push_back(
          row("privacy-recent",
              {std::move(counted),
               pressed("privacy-recent-show", listed ? "Hide" : "Show", {},
                       [this, program, listed] {
                         if (listed) {
                           expanded_.erase(program);
                         } else {
                           expanded_.insert(program);
                         }
                         if (host_) {
                           host_->invalidate();
                         }
                       }),
               pressed("privacy-recent-forget", "Forget All", "It can no longer open them.",
                       [this, program] { perform({Change::kForgetRecent, program, {}, {}}); })}));
      for (size_t file = 0; listed && (file < count); ++file) {
        const auto &given = application.recent[file];
        auto id = "privacy-recent" + std::to_string(file);
        acting(id, given.path + (given.write ? " (writable)" : ""),
               pressed(id + "-forget", "Forget", "It can no longer open it.",
                       [this, program, path = given.path] {
                         perform({Change::kForgetRecent, program, {}, path});
                       }));
      }
    }
  }

  for (auto index : shown.keys) {
    const auto &answer = keys_[index];
    auto id = "privacy-key" + std::to_string(index);
    acting(id, (answer.allowed ? "Allowed: " : "Not allowed: ") + answer.text,
           pressed(id + "-ask", "Ask Again", "Asks again the next time it uses the key.",
                   [this, sandbox = answer.sandbox, identifier = answer.key] {
                     perform({Change::kForgetKey, sandbox, {}, identifier});
                   }));
  }

  if (shown.application && (!applications_[*shown.application].approved.empty() ||
                            !applications_[*shown.application].declined.empty())) {
    parts.push_back(row("privacy-answers",
                        {spacer("privacy-answers-gap"),
                         pressed("privacy-ask", "Ask Again",
                                 "Forgets your answers. It asks again the next time it opens.",
                                 [this, program = applications_[*shown.application].program] {
                                   perform({Change::kForgetAnswers, program, {}, {}});
                                 })}));
  }
  return column("privacy-details", std::move(parts));
}

void PrivacyPage::arrange() {
  rows_.clear();
  for (size_t index = 0; index < applications_.size(); ++index) {
    rows_.push_back(
        {nameOf(applications_[index].program), applications_[index].program, index, {}});
  }
  // An answer about a key goes with the application its sandbox is for, as the Loader names an
  // opened application's sandbox, or else with a row of its sandbox's own.
  for (size_t index = 0; index < keys_.size(); ++index) {
    const auto &answer = keys_[index];
    auto found = std::ranges::find_if(rows_, [&](const Row &row) {
      return row.application && (std::string(kApplicationSandbox) + row.name == answer.sandbox);
    });
    if (found == rows_.end()) {
      found = std::ranges::find(rows_, answer.sandbox, &Row::identity);
    }
    if (found == rows_.end()) {
      auto name = answer.asker;
      if (name.starts_with("the ")) {
        name = name.substr(4);
        name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
      }
      rows_.push_back({name, answer.sandbox, std::nullopt, {}});
      found = rows_.end() - 1;
    }
    found->keys.push_back(index);
  }
  std::ranges::stable_sort(rows_, [](const Row &left, const Row &right) {
    return std::ranges::lexicographical_compare(left.name, right.name, [](char a, char b) {
      return std::tolower(static_cast<unsigned char>(a)) <
             std::tolower(static_cast<unsigned char>(b));
    });
  });
  auto found = std::ranges::find(rows_, chosen_, &Row::identity);
  if (found == rows_.end()) {
    found = rows_.begin();
  }
  selected_.set(found == rows_.end() ? std::nullopt : std::optional<size_t>(found - rows_.begin()));
  chosen_ = found == rows_.end() ? std::string() : found->identity;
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
    done = "Revoked for " + name + ".";
    break;
  }
  case Change::kForgetRecent: {
    auto forget = policy.forgetRecentRequest();
    forget.setApplication(request.program.c_str());
    forget.setPath(request.token.c_str());
    status = (co_await forget.send()).status();
    done = request.token.empty() ? "Forgot " + name + "'s recent documents."
                                 : "Forgot the document for " + name + ".";
    break;
  }
  case Change::kForgetAnswers: {
    auto forget = policy.forgetAnswersRequest();
    forget.setProgram(request.program.c_str());
    status = (co_await forget.send()).status();
    done = name + " asks again the next time it opens.";
    break;
  }
  case Change::kForgetFolder: {
    auto forget = policy.forgetFolderRequest();
    forget.setApplication(request.program.c_str());
    forget.setPath(request.token.c_str());
    status = (co_await forget.send()).status();
    done = "Removed the folder for " + name + ".";
    break;
  }
  case Change::kForgetEntry: {
    auto forget = policy.forgetEntryRequest();
    forget.setApplication(request.program.c_str());
    forget.setId(request.token.c_str());
    status = (co_await forget.send()).status();
    done = "Removed " + name + "'s entry from Apps.";
    break;
  }
  case Change::kForgetKey: {
    auto forget = policy.forgetKeyRequest();
    forget.setSandbox(request.program.c_str());
    forget.setKey(request.token.c_str());
    status = (co_await forget.send()).status();
    done = "Forgot the answer.";
    break;
  }
  }

  auto listed = co_await policy.listRequest().send();
  transport.stop();
  busy_ = false;
  if (!listed.ok()) {
    status_ = "Could not read the permissions: " + describe(listed.status());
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
    for (auto entry : kept.getEntries()) {
      application.entries.push_back({entry.getId().cStr(), entry.getName().cStr()});
    }
  }

  // Each installed bundle nothing is kept for yet, so that a folder can be added for it.
  applications::Catalog catalog;
  catalog.read();
  for (const auto &bundle : catalog.bundles()) {
    auto program = bundle + "/" + nameOf(bundle);
    if (std::ranges::none_of(
            applications_, [&](const Application &listed) { return listed.program == program; })) {
      applications_.push_back({.program = program});
    }
  }
  keys_.clear();
  for (auto answer : listed.results().getKeys()) {
    keys_.push_back({answer.getSandbox().cStr(), answer.getKey().cStr(), answer.getAllowed(),
                     answer.getAsker().cStr(), answer.getText().cStr()});
  }
  arrange();
  loaded_ = true;
  if (request.change != Change::kNone) {
    status_ =
        (status == SystemCallError::kSuccess) ? done : "Could not change that: " + describe(status);
  }
  co_return true;
}
} // namespace desktop::settings
