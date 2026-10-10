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
class Export TooltipPopup {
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

// Hosts combo lists and text-field context menus in owner-anchored Window popups. Compiled with
// client input schemas, as Input is. The owner calls accept for parent input and refresh after
// declarations/layout change. Paint uses paint for a Menu tree and paintDropDown for a combo.
// Measure sizes menu labels in logical units (eight per byte by default); changed schedules
// the parent's redraw. Stop and wait for idle (or drain) before destroying this, its parent
// Window or its tree.
class Export ControlPopup {
public:
  using Paint = std::function<bool(SkCanvas &, const Tree &, const window::Configuration &)>;
  using Measure = std::function<float(std::string_view)>;
  ControlPopup(base::Executor &executor, window::Window &parent, Tree &tree, Paint paint,
               std::function<void()> changed, std::function<void()> idleCallback = {},
               Measure measure = {});
  ~ControlPopup();
  bool accept(const window::Event &event);
  // Record an externally hosted popup's trigger, retaining it after closure. Opening a hosted
  // combo or text menu replaces this record; text menus have no control to suppress on dismissal.
  void popupTrigger(const Id &id) { popupTrigger_ = id; }
  bool clipboardPending() const { return parentInput_.clipboardPending(); }
  base::Async<bool> clipboard() { return parentInput_.clipboard(tree_, parent_); }
  void refresh();
  void stop();
  bool idle() const { return !session_; }
  base::Async<bool> drain(); // Stops the host and waits for all popup work. One waiter at a time.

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
  void choose(window::Input kind);
  base::Task edit();
  base::Executor &executor_;
  window::Window &parent_;
  Tree &tree_;
  Input parentInput_;
  Paint paint_;
  std::function<void()> changed_, idleCallback_;
  std::unique_ptr<Session> session_;
  Id popupTrigger_;
  Measure measure_;
  std::optional<TextTarget> context_;
  window::PopupArea contextAnchor_;
  std::coroutine_handle<> drainWaiter_;
  bool stopped_ = false;
};
} // namespace desktop::ui
