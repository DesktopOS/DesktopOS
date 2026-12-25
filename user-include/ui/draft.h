#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/timer.h>
#include <base/worker.h>
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <optional>
#include <settings/drafts.h>
#include <string>
#include <string_view>

namespace desktop::ui {

// Keeps what a window would lose if its program ended, as a person works rather than at the end: a
// few seconds after a change, and at once when the computer is stopping. The window that takes its
// place reads it back (settings::drafts). See library/settings.md, Drafts.
//
// Everything belongs to the executor's thread. Files are read there and written on a worker.
class Export Draft {
public:
  // What there is to keep now, or nothing when there is nothing to lose, which removes the draft.
  // Called on the executor's thread.
  using Make = std::function<std::optional<settings::drafts::Draft>()>;

  // `directory` is settings::drafts::directory of the program. The window's draft has a new name
  // until take gives it another's. `delay` is how long after a change it is written, for one that
  // changes all the time.
  Draft(base::Executor &executor, std::string directory, Make make,
        std::chrono::seconds delay = kDelay);
  ~Draft();
  Draft(const Draft &) = delete;
  Draft &operator=(const Draft &) = delete;

  // The name this window's draft has.
  const std::string &id() const { return id_; }

  // Makes the draft `id` this window's, in place of the one it had, which is removed, and gives
  // what it holds: nothing for a name with no draft, which is this window's all the same. False,
  // changing nothing, while another window has it.
  bool take(std::string_view id, std::optional<settings::drafts::Draft> &found);

  // Something worth keeping changed. It is written `delay` after the first change not yet written,
  // or later for a long one, which takes longer to write.
  void changed();

  // Writes the draft now, and gives whether what there is to keep is kept.
  base::Async<bool> keep();

  // Removes the draft, as for work a person saved or let go, and writes nothing more until the next
  // change.
  void discard();

  // Writes nothing more, leaving the draft as it is. Idempotent.
  void stop();
  bool idle() const { return work_ == 0; }

  // Hears it become idle after stopping.
  void whenIdle(std::function<void()> idle) { idled_ = std::move(idle); }

  static constexpr auto kDelay = std::chrono::seconds(3);

private:
  struct Work;
  base::Task waiting();
  base::Task removing(std::shared_ptr<settings::drafts::Hold> hold);
  bool hold();

  base::Executor &executor_;
  std::string directory_, id_;
  Make make_;
  std::chrono::seconds delay_;
  std::function<void()> idled_;
  std::shared_ptr<settings::drafts::Hold> hold_;
  base::Timer timer_;
  bool armed_ = false, stopped_ = false, reported_ = false;
  uint64_t length_ = 0; // of the draft last written
  unsigned work_ = 0;
  base::Worker files_;
};
} // namespace desktop::ui
