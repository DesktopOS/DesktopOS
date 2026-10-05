#pragma once
#include <base/executor.h>
#include <drawing/skia.h>
#include <functional>
#include <memory>
#include <ui/controls.h>
#include <ui/input.h>
#include <window/window.h>

namespace desktop::ui {
// Hosts a tree's combo list in an owner-anchored Window popup. Compiled with client input schemas,
// as Input is. The owner calls accept for parent input and refresh after declaration changes.
// Paint draws the list with paintDropDown; changed schedules the parent's redraw. idleCallback
// reports that all popup coroutines have finished. Stop, drain, then destroy this and its tree.
class ComboPopup {
public:
  using Paint = std::function<bool(SkCanvas &, const Tree &, const window::Configuration &)>;
  ComboPopup(base::Executor &executor, window::Window &parent, Tree &tree, Paint paint,
             std::function<void()> changed, std::function<void()> idleCallback = {});
  ~ComboPopup();
  bool accept(const window::Event &event);
  bool clipboardPending() const { return parentInput_.clipboardPending(); }
  base::Async<bool> clipboard() { return parentInput_.clipboard(tree_, parent_); }
  void refresh();
  void stop();
  bool idle() const { return !session_; }

private:
  struct Session;
  struct Work;
  void dismiss();
  void finish();
  void notify();
  base::Task open();
  base::Task input();
  base::Task render();
  base::Task repeat();
  base::Executor &executor_;
  window::Window &parent_;
  Tree &tree_;
  Input parentInput_;
  Paint paint_;
  std::function<void()> changed_, idleCallback_;
  std::unique_ptr<Session> session_;
  Id popupTrigger_;
  bool stopped_ = false;
};
} // namespace desktop::ui
