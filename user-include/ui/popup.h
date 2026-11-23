#pragma once
#include <base/executor.h>
#include <drawing/skia.h>
#include <functional>
#include <memory>
#include <ui/controls.h>
#include <ui/input.h>
#include <window/window.h>

namespace desktop::ui {
// Passive hover text in an owner-anchored popup: an element's tooltip below it after kDelay, or a
// tip in place over the text it shows whole at once (Tip, Tree::tipAt). Call accept before parent
// input and refresh after declarations/layout change. Stop and wait for idle before destroying the
// host or owner. Size and Paint operate in logical units and on caller-owned drawing resources.
class Export TooltipPopup {
public:
  using Size = std::function<Rect(const Tip &)>;
  using Paint = std::function<bool(SkCanvas &, const Tip &, const window::Configuration &)>;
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

} // namespace desktop::ui
