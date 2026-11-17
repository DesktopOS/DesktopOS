#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <ui/controls.h>
#include <ui/files/listing.h>
#include <ui/settings/form.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
} // namespace desktop::ui

// The Settings window's Privacy page: what each application was approved on its review sheet, its
// recent documents and the folders chosen for it, and whether each sandbox may use the person's
// keys, each of which can be taken away, as the Policy service keeps them, and a folder can be
// chosen for an application in the system's Choose Folder dialog. See README.md#privacy.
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
  struct Application {
    std::string program;
    std::vector<Item> approved, declined;
    std::vector<File> recent;
    std::vector<Folder> folders;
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
  // `token`, which is empty to forget every recent document.
  enum class Change { kNone, kRevoke, kForgetRecent, kForgetAnswers, kForgetKey, kForgetFolder };
  struct Request {
    Change change = Change::kNone;
    std::string program;
    Item item;
    std::string token;
  };

  std::vector<ui::Element> view();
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
  bool loaded_ = false, busy_ = false;
};
} // namespace desktop::settings
