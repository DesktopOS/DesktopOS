#include "playlist.h"
#include <algorithm>
#include <utility>

// The order a Viewer window shows its files in. See apps/viewer/README.md#playlists.
namespace desktop::viewer {

void Playlist::add(std::vector<Entry> entries) {
  for (auto &entry : entries) {
    auto index = entries_.size();
    entries_.push_back(std::move(entry));
    if (!shuffled_ || order_.empty()) {
      order_.push_back(index);
      continue;
    }
    // Somewhere after the entry shown, at the end included.
    std::uniform_int_distribution<size_t> place(at_ + 1, order_.size());
    order_.insert(order_.begin() + static_cast<std::ptrdiff_t>(place(random_)), index);
  }
}

void Playlist::clear() {
  entries_.clear();
  order_.clear();
  at_ = 0;
}

const Entry *Playlist::current() const { return order_.empty() ? nullptr : &entries_[order_[at_]]; }

std::optional<size_t> Playlist::following() const {
  if (order_.empty()) {
    return std::nullopt;
  }
  if (at_ + 1 < order_.size()) {
    return order_[at_ + 1];
  }
  // A shuffled playlist starting again is shuffled again, so which comes first is not known yet.
  if (!repeating_ || order_.size() < 2 || shuffled_) {
    return std::nullopt;
  }
  return order_.front();
}

std::optional<size_t> Playlist::preceding() const {
  if (order_.empty()) {
    return std::nullopt;
  }
  if (at_ > 0) {
    return order_[at_ - 1];
  }
  if (!repeating_ || order_.size() < 2) {
    return std::nullopt;
  }
  return order_.back();
}

bool Playlist::next() {
  if (order_.empty()) {
    return false;
  }
  if (at_ + 1 < order_.size()) {
    ++at_;
    return true;
  }
  if (!repeating_ || order_.size() < 2) {
    return false;
  }
  if (shuffled_) {
    auto shown = order_[at_];
    scramble(0);
    // Not the one just shown again, which would look like nothing happened.
    if (order_.front() == shown) {
      std::uniform_int_distribution<size_t> other(1, order_.size() - 1);
      std::swap(order_.front(), order_[other(random_)]);
    }
  }
  at_ = 0;
  return true;
}

bool Playlist::previous() {
  if (order_.empty()) {
    return false;
  }
  if (at_ > 0) {
    --at_;
    return true;
  }
  if (!repeating_ || order_.size() < 2) {
    return false;
  }
  at_ = order_.size() - 1;
  return true;
}

void Playlist::first() { at_ = 0; }

void Playlist::last() { at_ = order_.empty() ? 0 : order_.size() - 1; }

void Playlist::select(size_t index) {
  auto found = std::find(order_.begin(), order_.end(), index);
  if (found != order_.end()) {
    at_ = static_cast<size_t>(found - order_.begin());
  }
}

void Playlist::scramble(size_t from) {
  if (from < order_.size()) {
    std::shuffle(order_.begin() + static_cast<std::ptrdiff_t>(from), order_.end(), random_);
  }
}

void Playlist::shuffle(bool shuffled) {
  if (shuffled == shuffled_) {
    return;
  }
  shuffled_ = shuffled;
  if (order_.empty()) {
    return;
  }
  auto shown = order_[at_];
  if (shuffled) {
    // The entry shown first, then the rest in a random order.
    std::swap(order_[0], order_[at_]);
    at_ = 0;
    scramble(1);
    return;
  }
  for (size_t index = 0; index < order_.size(); ++index) {
    order_[index] = index;
  }
  at_ = shown;
}
} // namespace desktop::viewer
