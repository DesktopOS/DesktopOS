#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <functional>
#include <string>
#include <ui/controls.h>
#include <ui/settings/form.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
} // namespace desktop::ui

// The Settings window's Privacy page: what each application was approved on its review sheet, the
// files chosen for it, and whether each sandbox may use the person's keys, each of which can be
// taken away, as the Policy service keeps them. See README.md#privacy.
namespace desktop::settings {

class PrivacyPage {
public:
  explicit PrivacyPage(base::Executor &executor) : executor_(executor) {}

  // The page, for FormWindow's options. It acts through `host`, which attach gives it once the
  // window is made.
  Form::Page page();
  void attach(ui::WindowHost &host) { host_ = &host; }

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
    std::string token;
  };
  struct Application {
    std::string program;
    std::vector<Item> approved, declined;
    std::vector<File> files;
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
  enum class Change { kNone, kRevoke, kForgetFile, kForgetAnswers, kForgetKey };
  struct Request {
    Change change = Change::kNone;
    std::string program;
    Item item;
    std::string token;
  };

  ui::Element view();
  void perform(Request request);
  base::Async<bool> run(Request request);

  base::Executor &executor_;
  ui::WindowHost *host_ = nullptr;
  std::string status_;
  ui::Lifetime lifetime_;
  std::vector<Application> applications_;
  std::vector<KeyAnswer> keys_;
  bool loaded_ = false, busy_ = false;
};
} // namespace desktop::settings
