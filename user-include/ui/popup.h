#pragma once
#include <base/executor.h>
#include <drawing/skia.h>
#include <functional>
#include <memory>
#include <ui/controls.h>
#include <ui/input.h>
#include <window/window.h>

namespace desktop::ui {
// Passive hover text in an owner-anchored popup. Call accept before parent input and refresh
// after declarations/layout change. Stop and wait for idle before destroying the host or owner.
// Size and Paint operate in logical units and on caller-owned drawing resources.
class TooltipPopup {
public:
  using Size = std::function<Rect(std::string_view)>;
  using Paint = std::function<bool(SkCanvas &, std::string_view, const window::Configuration &)>;
  static constexpr uint64_t kDelay = 500000;
  TooltipPopup(base::Executor &executor, window::Window &parent, Tree &tree, Size size, Paint paint,
               std::function<void()> idleCallback = {});
  ~TooltipPopup();
  void accept(const window::Event &event);
  void refresh();
  void dismiss(); // Suppress this target until the pointer reaches a different element.
  void stop();
  bool idle() const { return !session_; }
  const Id &target() const { return target_; }

private:
  struct Session;
  struct Work;
  void close();
  void finish();
  base::Task open();
  base::Task input();
  base::Task render();
  base::Executor &executor_;
  window::Window &parent_;
  Tree &tree_;
  Size size_;
  Paint paint_;
  std::function<void()> idleCallback_;
  std::unique_ptr<Session> session_;
  Id target_, suppressed_;
  float x_ = 0, y_ = 0;
  bool inside_ = false, stopped_ = false;
};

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
