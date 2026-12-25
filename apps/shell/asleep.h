/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The windows that are asleep
 *   Desktop Shell
 **********************************************************/
#pragma once
#include <base/channel.h>
#include <base/executor.h>
#include <base/process.h>
#include <base/timer.h>
#include <cstdint>
#include <drawing/icons.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <ui/host.h>
#include <vector>
#include <window.rpc.h>

namespace desktop::shell {

// The windows whose programs are not running, as the compositor lists them: draws what each shown
// one says, and asks the Open service to open the program of each as it is first shown, or where it
// waits for a person, as they press Open, and shows what is known of a crash as they press Details.
// The program's window then takes the sleeping one's place, and the compositor stops listing it.
// See services/restore.md.
class Asleep {
public:
  // What the Shell knows of an application, by the name a sleeping window gives it, and of a crash:
  // whether it has details to show, showing them, and dismissing it, which answers once the program
  // that crashed has ended. And the Shell's own ends: `idle` hears that no work remains after stop.
  struct Hooks {
    std::function<bool(const std::string &)> installed;
    std::function<std::string(const std::string &)> titleOf;
    std::function<std::shared_ptr<const drawing::Icon>(const std::string &)> iconOf;
    std::function<bool(uint64_t)> hasDetails;
    std::function<void(uint64_t)> showDetails;
    std::function<base::Async<bool>(uint64_t)> dismiss;
    std::function<void()> idle;
  };

  // `fonts`, `pictures` and `colors` are the Shell's and must outlive this.
  Asleep(base::Executor &executor, ui::Fonts &fonts, const ui::Pictures &pictures,
         const ui::Colors &colors, Hooks hooks);
  ~Asleep();
  Asleep(const Asleep &) = delete;
  Asleep &operator=(const Asleep &) = delete;

  // Takes the windows Compositor.asleep listed, asking `compositor`, which must outlive this, for
  // the channels to draw them with.
  void take(capnp::List<SleepingWindow>::Reader listed, rpc::Compositor::Client &compositor);

  // Draws each again, after a change to the fonts, the colors or what is installed.
  void invalidate();

  // Stops drawing and waiting. Work under way ends soon after, when `idle` hears.
  void stop();
  bool idle() const { return !work_; }

private:
  // How opening a window's program goes: not asked for, asked for, or it came to nothing. A lost
  // window is one nothing can open again, as that of a command in Linux whose guest ended without
  // being saved.
  enum class Phase { Resting, Opening, Failed, Lost };

  struct Window {
    uint32_t identifier = 0;
    std::string application;
    std::string title;
    std::string id;
    bool recorded = false;
    bool waits = false;
    bool shown = false;
    // The crash its program ended with, or zero.
    uint64_t crash = 0;

    Phase phase = Phase::Resting;
    // Counts the times its program was asked for, so what became of an earlier one is told apart.
    unsigned attempt = 0;
    // The program started for it, whose end is waited for, and how long it is given. Closing them
    // ends the waits.
    base::Process process;
    base::Timer timer;

    std::unique_ptr<ui::WindowHost> host;
    bool drawing = false;
    // No longer listed.
    bool gone = false;
    // What its controls' actions last as long as.
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  };
  using Held = std::shared_ptr<Window>;

  struct Work {
    Asleep &owner;
    explicit Work(Asleep &owner) : owner(owner) { ++owner.work_; }
    ~Work() {
      if (--owner.work_ == 0 && owner.stopped_ && owner.hooks_.idle) {
        owner.hooks_.idle();
      }
    }
  };

  base::Task draw(Held window);
  base::Task close(Held window);
  // `asked` says that a person pressed Open.
  void open(const Held &window, bool asked = false);
  base::Task opening(Held window, unsigned attempt, bool asked);
  base::Task awaitEnd(Held window, unsigned attempt);
  base::Task awaitTimer(Held window, unsigned attempt, bool delivered);
  void failed(Window &window, bool lost = false);
  void release(const Held &window);
  ui::Element view(const std::weak_ptr<Window> &held);

  base::Executor &executor_;
  ui::Fonts &fonts_;
  const ui::Pictures &pictures_;
  const ui::Colors &colors_;
  Hooks hooks_;
  rpc::Compositor::Client *compositor_ = nullptr;
  std::vector<Held> windows_;
  unsigned work_ = 0;
  bool stopped_ = false;
};
} // namespace desktop::shell
