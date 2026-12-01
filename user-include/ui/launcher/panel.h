#pragma once
#include <cstddef>
#include <desktop/export.h>
#include <functional>
#include <string>
#include <ui/controls.h>
#include <ui/input.h>
#include <ui/launcher/model.h>
#include <ui/launcher/rows.h>
#include <vector>
#include <window/window.h>

// What a launcher's surface shows and does: a search field over a Launcher's rows, as tall as they
// are, or scrolled to keep the selection in view with a scroll bar beside them when the surface was
// given less room than that; the keys that move through them; and the usage history that orders
// them. The Shell's launcher and an application's menu each show one. See library/ui/launcher.md.
namespace desktop::ui::launcher {

class Export Panel {
public:
  struct Options {
    // The field's hint at the top level. Inside a menu it names the menus open instead.
    std::string hint = "Search";

    // In logical units: the surface's width, and the space the surface lays the panel out within.
    float width = 520;
    float padding = 8;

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

    // Close the surface: an action was chosen, or Escape was pressed.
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

  // Back to the top with the field empty, as the surface opens; or at the top level's menu that
  // `identity` names, if there is one.
  void reset();
  void reset(std::string_view identity);

  // Puts text in the field, as typing it does.
  void type(std::string text);

  // The field and the rows, as the model has them now, for a surface `granted` units tall, or of a
  // height not yet known for zero: as many rows as fit, which is all of them unless the surface is
  // shorter than height(). Call each time the surface's view is built; width() and height() are the
  // size to ask for once it has.
  Element content(float granted = 0);
  float width() const { return options_.width; }

  // What shows every row, with the padding on each side.
  float height() const;

  // The text's growth (Tree::textGrowth, Fonts::growth), which the field and each row add: set it
  // before content() and height() when the font may have changed.
  void textGrowth(float growth) { growth_ = growth; }

  // The input the panel answers before its field sees it, for Popup::intercept or
  // WindowHost::Options::intercept: the keys that move the selection, choose, go into and out of
  // menus, and close, and a pointer's side buttons and a touchpad's swipe across, back of which
  // goes up a level. True if it took the event.
  bool accept(const window::Event &event);

  // Up a level, leaving any search, as the back button beside the field does. Nothing at the top.
  void back();

private:
  void apply(const Outcome &outcome, bool chose);
  bool wheel(float distance);
  // Scrolls to start at row `first`, or as near as there is room for, keeping the selection shown.
  bool scrollTo(size_t first);
  float rowHeight(size_t index) const;
  // The rows' room in the surface last granted, or none.
  float room() const;
  // The latest row a list showing every row from it fills the room with, and the last row shown
  // whole from `first`.
  size_t lastFirst() const;
  size_t lastWhole(size_t first) const;
  void loadHistory();
  void saveHistory();

  Options options_;
  Hooks hooks_;
  Launcher model_;
  State<std::string> query_{""};

  // The first row shown, the height of every row, and the surface's height content() was last
  // given.
  size_t first_ = 0;
  float rows_ = 0;
  float growth_ = 0;
  float granted_ = 0;
  bool historyRead_ = false;
  BackForward going_;
  ChordReader chords_;
  Lifetime lifetime_;
};

} // namespace desktop::ui::launcher
