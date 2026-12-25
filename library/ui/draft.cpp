#include <ui/draft.h>

#include <algorithm>
#include <base/log.h>
#include <utility>

namespace desktop::ui {
namespace {
// How much of a draft is written for each further second between writes, and the longest wait, so
// that typing in a long document does not keep the disk busy.
constexpr uint64_t kPerSecond = 2 * 1000 * 1000;
constexpr uint64_t kLongestWait = 30;
} // namespace

// Counts work under way, so its owner waits for it before it goes.
struct Draft::Work {
  Draft &owner;
  explicit Work(Draft &owner) : owner(owner) { ++owner.work_; }
  ~Work() {
    if (--owner.work_ == 0 && owner.stopped_ && owner.idled_) {
      owner.idled_();
    }
  }
};

Draft::Draft(base::Executor &executor, std::string directory, Make make, std::chrono::seconds delay)
    : executor_(executor), directory_(std::move(directory)), id_(settings::drafts::newId()),
      make_(std::move(make)), delay_(delay), files_(executor, "drafts") {}
Draft::~Draft() = default;

// Holds this window's name, which is left until there is something to write so that a window that
// never has anything leaves nothing on disk.
bool Draft::hold() {
  if (!hold_) {
    auto taken = settings::drafts::Hold::take(directory_, id_);
    if (taken.valid()) {
      hold_ = std::make_shared<settings::drafts::Hold>(std::move(taken));
    }
  }
  return hold_ != nullptr;
}

bool Draft::take(std::string_view id, std::optional<settings::drafts::Draft> &found) {
  found.reset();
  if (hold_ && (id == id_)) {
    settings::Diagnostic error;
    found = hold_->read(error);
    return true;
  }
  auto taken = settings::drafts::Hold::take(directory_, id);
  if (!taken.valid()) {
    return false;
  }
  settings::Diagnostic error;
  found = taken.read(error);
  if (!found && !error.message.empty()) {
    base::logWarning("A draft could not be read: %s.", error.format().c_str());
  }
  discard();
  hold_ = std::make_shared<settings::drafts::Hold>(std::move(taken));
  id_ = id;
  return true;
}

void Draft::changed() {
  if (stopped_ || armed_) {
    return;
  }
  try {
    if (!timer_.valid()) {
      timer_ = base::Timer::create();
    }
    auto wait = delay_ + std::chrono::seconds(std::min(length_ / kPerSecond, kLongestWait));
    timer_.setAfter(wait, std::chrono::seconds(1));
  } catch (const std::exception &thrown) {
    base::logWarning("Unsaved work cannot be kept: %s.", thrown.what());
    return;
  }
  armed_ = true;
  executor_.spawn(waiting());
}

base::Task Draft::waiting() {
  Work held(*this);
  auto status = co_await base::Awaitable(executor_, timer_.handle());
  armed_ = false;
  if (!stopped_ && (status == SystemCallError::kSuccess)) {
    (void)co_await keep();
  }
}

base::Async<bool> Draft::keep() {
  Work held(*this);
  auto draft = make_();
  if (!draft) {
    discard();
    co_return true;
  }
  if (!hold()) {
    if (!std::exchange(reported_, true)) {
      base::logWarning("Unsaved work cannot be kept in %s.", directory_.c_str());
    }
    co_return false;
  }
  length_ = draft->text.size();
  settings::Diagnostic error;
  auto [kept, why] = co_await files_.run([hold = hold_, draft = std::move(*draft)] {
    settings::Diagnostic error;
    auto kept = hold->write(draft, error);
    return std::pair(kept, error);
  });
  if (!kept && !std::exchange(reported_, true)) {
    base::logWarning("Unsaved work was not kept: %s.", why.format().c_str());
  }
  if (kept) {
    reported_ = false;
  }
  co_return kept;
}

void Draft::discard() {
  length_ = 0;
  if (hold_) {
    // After any write given before it, on the same thread. Counted from here, since it starts only
    // on a later turn.
    ++work_;
    executor_.spawn(removing(hold_));
  }
}

base::Task Draft::removing(std::shared_ptr<settings::drafts::Hold> hold) {
  Work held(*this);
  --work_;
  (void)co_await files_.run([hold = std::move(hold)] { hold->remove(); });
}

void Draft::stop() {
  if (std::exchange(stopped_, true)) {
    return;
  }
  if (armed_ && timer_.valid()) {
    timer_.setAfter(std::chrono::seconds(0), std::chrono::seconds(0));
  }
}
} // namespace desktop::ui
