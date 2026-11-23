#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <coroutine>
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <ui/appearance.h>
#include <ui/commands.h>
#include <ui/fonts.h>
#include <ui/launcher/panel.h>
#include <ui/paint.h>
#include <vector>
#include <window/window.h>

namespace desktop::ui {
class WindowHost;
}

// An application's menu: a launcher over the window's commands (ui::Commands), a row for each in
// the order they are declared, shown in the menu the compositor places below its window's caption
// icon (Window::openMenu), and opened and closed by the window's `menu` requests, which its caption
// icon and Super+M send. Any window can have one, whether it draws itself or a WindowHost draws it.
// See library/ui/launcher.md#application-menus.
//
// The owner passes its window's input through accept before handling it. To close, call stop, wait
// for idle() (the idle callback, or Executor::drain), then destroy it, before stopping the owner's
// window. Everything belongs to the executor's thread.
namespace desktop::ui::launcher {

class Export ApplicationMenu {
public:
  struct Options {
    // The program whose state keeps the menu's history, as /User/State/<program>/Menu.json, and
    // which names the menu in logged failures. Empty keeps no history.
    std::string program;

    // In logical units. The menu is as tall as its rows, or as the compositor lets it be.
    float width = 300;

    // Hears the menu become idle after stop.
    std::function<void()> idle;
  };

  // `owner` is the window the menu belongs to, `commands` its commands, and `appearance` what it is
  // drawn in; all are the caller's and must outlive the menu. The menu follows the commands as they
  // change. A change to the appearance is drawn once restyle is called.
  ApplicationMenu(base::Executor &executor, window::Window &owner, Commands &commands,
                  const Appearance &appearance, Options options);
  ~ApplicationMenu();
  ApplicationMenu(const ApplicationMenu &) = delete;
  ApplicationMenu &operator=(const ApplicationMenu &) = delete;

  // One of the owner's events, before the owner handles it. True for a `menu` request, which opens
  // the menu, or closes it if it is open, and which the owner then ignores.
  bool accept(const window::Event &event);

  // Opens it at the top of the tree with the field empty, or closes it. Opening needs the owner to
  // be focused, as a popup does.
  void open();
  void close();
  bool shown() const { return session_ != nullptr; }

  // Draws in the appearance as it is now.
  void restyle();

  // Closes it for good. Idempotent.
  void stop();

  // No window or work remains.
  bool idle() const { return !session_ && retiring_.empty() && work_ == 0; }

  // The host showing the menu once it has opened, or null.
  WindowHost *host();

private:
  struct Session;
  struct Release;
  base::Task opening(Session &session);
  base::Task resizing(Session &session);
  base::Task releasing(Session &session);
  void sized(Session &session);
  void forget(Session &session);
  void checkIdle();
  void rebuild();

  base::Executor &executor_;
  window::Window &owner_;
  Commands &commands_;
  const Appearance &appearance_;
  Options options_;
  Panel panel_;

  // What the menu draws with, opened the first time it opens, so a window whose menu is never
  // shown loads no fonts or pictures for it.
  Fonts fonts_;
  bool fontsOpen_ = false;
  std::optional<Pictures> pictures_;
  Colors colors_;

  // The menu showing or opening, and those closed whose windows are still being released.
  std::unique_ptr<Session> session_;
  std::vector<std::unique_ptr<Session>> retiring_;
  unsigned work_ = 0;
  bool stopped_ = false, idled_ = false;
  // Ends the menu's watch of the commands with it.
  Lifetime lifetime_;
};

} // namespace desktop::ui::launcher
