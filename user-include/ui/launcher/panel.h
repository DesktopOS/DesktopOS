#pragma once
#include <cstddef>
#include <desktop/export.h>
#include <functional>
#include <string>
#include <ui/controls.h>
#include <ui/launcher/model.h>
#include <ui/launcher/rows.h>
#include <vector>
#include <window/window.h>

// What a launcher's surface shows and does: a search field over a Launcher's rows, scrolled to keep
// the selection in view, the keys that move through them, and the usage history that orders them.
// The Shell's launcher and an application's menu each show one. See library/ui/launcher.md.
namespace desktop::ui::launcher {

class Export Panel {
public:
  struct Options {
    // The field's hint at the top level. Inside a menu it names the menus open instead.
    std::string hint = "Search";

    // In logical units, and the most rows shown at once.
    float width = 520;
    size_t rows = 10;

    // The settings::state file usage history is kept in (settings::state::file), or empty to keep
    // none. It is read the first time the panel is reset with /User present, and nothing is
    // written to it before.
    std::string history;

    // Offers what is typed as a command in a Run row; see Launcher::setCommands.
    bool commands = false;
  };

  // What the panel asks of its owner. Each may be empty.
  struct Hooks {
    // Build the view again: the rows, the field or the surface's size changed.
    std::function<void()> invalidate;

    // Close the surface: an action was chosen, or Escape was pressed at the top.
    std::function<void()> close;

    // Run a command from the Run row, its words as Launcher::splitCommand split them.
    std::function<void(std::vector<std::string>)> command;

    // Give a row its picture or icon, which the panel does not know.
    std::function<void(const Row &, Look &)> look;
  };

  Panel(Options options, Hooks hooks);
  Panel(const Panel &) = delete;
  Panel &operator=(const Panel &) = delete;

  Launcher &model() { return model_; }
  const Launcher &model() const { return model_; }

  // Back to the top with the field empty, as the surface opens.
  void reset();

  // Puts text in the field, as typing it does.
  void type(std::string text);

  // The field and the rows, as the model has them now. Call each time the surface's view is built;
  // width() and height() are its size once it has.
  Element content();
  float width() const { return options_.width; }

  // With `padding` on each side, as the surface lays it out.
  float height(float padding) const;

  // The keys the panel answers before its field sees them, for Popup::intercept or
  // WindowHost::Options::intercept: what moves the selection, chooses, goes into and out of menus,
  // and closes. True if it took the event.
  bool key(const window::Event &event);

private:
  void apply(const Outcome &outcome, bool chose);
  bool wheel(float distance);
  void loadHistory();
  void saveHistory();

  Options options_;
  Hooks hooks_;
  Launcher model_;
  State<std::string> query_{""};

  // The first row shown, and how many the last content() showed.
  size_t first_ = 0;
  size_t shown_ = 0;
  bool historyRead_ = false;
  Lifetime lifetime_;
};

} // namespace desktop::ui::launcher
