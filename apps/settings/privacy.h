#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <ui/controls.h>
#include <ui/files/listing.h>
#include <ui/settings/form.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
} // namespace desktop::ui

// The Settings window's Privacy page: a table of the applications and sandboxes, each with a
// summary of what it was allowed, and below it the one selected: what it was approved on its review
// sheet, its recent documents, the folders chosen for it, the entries it keeps in the launcher and
// whether it may use the person's keys, each of which can be taken away, as the Policy service
// keeps them, and a folder can be chosen for it in the system's Choose Folder dialog. See
// README.md#privacy.
namespace desktop::settings {

class PrivacyPage {
public:
  explicit PrivacyPage(base::Executor &executor) : executor_(executor) {}

  // The page, for FormWindow's options. It acts through `host`, which attach gives it once the
  // window is made.
  Form::Page page();
  void attach(ui::WindowHost &host);
  // Closes a Choose Folder dialog it shows, before the host stops.
  void stop();

private:
  // One thing approved or declined, as the Policy service spells it.
  struct Item {
    uint16_t kind = 0;
    std::string name;
    bool write = false;
    std::string text;
  };
  struct File {
    std::string path;
    bool write = false;
  };
  struct Folder {
    std::string path;
    bool write = false;
  };
  // An entry the application keeps for itself in the launcher.
  struct Entry {
    std::string id;
    std::string name;
  };
  struct Application {
    std::string program;
    std::vector<Item> approved, declined;
    std::vector<File> recent;
    std::vector<Folder> folders;
    std::vector<Entry> entries;
  };
  // An answer about a key, for the sandbox it was given for.
  struct KeyAnswer {
    std::string sandbox;
    std::string key;
    bool allowed = false;
    std::string asker;
    std::string text;
  };

  // What the page asks of the Policy service: a change, then the list again. A key's answer is
  // forgotten by its sandbox, in `program`, and its key, in `token`.
  // A folder or a recent document is forgotten by its application, in `program`, and its path, in
  // `token`, which is empty to forget every recent document; a kept entry by its application and
  // its id, in `token`.
  enum class Change {
    kNone,
    kRevoke,
    kForgetRecent,
    kForgetAnswers,
    kForgetKey,
    kForgetFolder,
    kForgetEntry
  };
  struct Request {
    Change change = Change::kNone;
    std::string program;
    Item item;
    std::string token;
  };

  // A row of the table: an application, with any answers about keys for its sandbox, or a sandbox
  // that is not an application's, with its answers.
  struct Row {
    std::string name;
    // The application's program, or the sandbox, which the selection follows as rows come and go.
    std::string identity;
    std::optional<size_t> application;
    std::vector<size_t> keys;
  };

  std::vector<ui::Element> view();
  ui::Element table();
  // The selected row's details and what can be done about them.
  ui::Element details(const Row &row);
  // What `row` was allowed, in a line.
  std::string summary(const Row &row) const;
  // Makes the rows from the applications and the answers about keys, keeping the selection.
  void arrange();
  void perform(Request request);
  base::Async<bool> run(Request request);
  // Shows the Choose Folder dialog for `program`, to see the folder chosen, and to change it with
  // `write`.
  void addFolder(const std::string &program, bool write);

  base::Executor &executor_;
  ui::WindowHost *host_ = nullptr;
  std::unique_ptr<ui::files::SystemFileDialog> dialog_;
  std::string status_;
  ui::Lifetime lifetime_;
  std::vector<Application> applications_;
  // The applications whose recent documents are shown one by one.
  std::set<std::string> expanded_;
  std::vector<KeyAnswer> keys_;
  std::vector<Row> rows_;
  ui::State<std::optional<size_t>> selected_{std::nullopt};
  std::string chosen_;
  bool loaded_ = false, busy_ = false;
};
} // namespace desktop::settings
