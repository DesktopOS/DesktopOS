#include <algorithm>
#include <cstdint>
#include <cstring>
#include <ui/editor/document.h>

// The text an editor shows: a gap buffer, its line starts and its history. See
// library/ui/editor.md#documents.
namespace desktop::ui::editor {
namespace {
// Each document's identity; documents belong to the UI thread.
uint64_t nextIdentity = 1;

// The free space a buffer keeps after it grows, so the next few changes move nothing.
constexpr size_t kSlack = 4096;
} // namespace

Document::Document() : identity_(nextIdentity++) {}
Document::Document(std::string_view text) : Document() { reset(text); }

void Document::reset(std::string_view text) {
  buffer_.assign(text.size() + kSlack, '\0');
  std::memcpy(buffer_.data(), text.data(), text.size());
  gapStart_ = text.size();
  gapEnd_ = buffer_.size();
  starts_ = {0};
  pendingFrom_ = 0;
  pendingDelta_ = 0;
  for (size_t at = 0; at < text.size(); ++at) {
    if (text[at] == '\n') {
      starts_.push_back(at + 1);
    }
  }
  open_.reset();
  undo_.clear();
  redo_.clear();
  base_ = saved_ = ++serials_;
  ++revision_;
  ++generation_;
}

std::string Document::text(size_t first, size_t last) const {
  last = std::min(last, size());
  first = std::min(first, last);
  std::string result;
  result.reserve(last - first);
  if (first < gapStart_) {
    auto end = std::min(last, gapStart_);
    result.append(buffer_.data() + first, end - first);
    first = end;
  }
  if (first < last) {
    auto gap = gapEnd_ - gapStart_;
    result.append(buffer_.data() + first + gap, last - first);
  }
  return result;
}

std::string_view Document::view() const {
  moveGap(size());
  return {buffer_.data(), size()};
}

size_t Document::lineStart(size_t line) const {
  return line < starts_.size() ? start(line) : size();
}
size_t Document::lineEnd(size_t line) const {
  return line + 1 < starts_.size() ? start(line + 1) - 1 : size();
}
size_t Document::lineOf(size_t offset) const {
  // The last line starting at or before the offset; starts stay in order with the pending delta.
  size_t low = 0, high = starts_.size();
  while (low < high) {
    auto middle = low + (high - low) / 2;
    if (start(middle) <= offset) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  return low ? low - 1 : 0;
}

void Document::moveGap(size_t to) const {
  if (to < gapStart_) {
    auto moved = gapStart_ - to;
    std::memmove(buffer_.data() + gapEnd_ - moved, buffer_.data() + to, moved);
    gapStart_ = to;
    gapEnd_ -= moved;
  } else if (to > gapStart_) {
    auto moved = to - gapStart_;
    std::memmove(buffer_.data() + gapStart_, buffer_.data() + gapEnd_, moved);
    gapStart_ = to;
    gapEnd_ += moved;
  }
}

// Entries from `from` on move by `delta`. The delta waiting to be applied moves to `from`, settling
// the entries between the two, so typing on one line adds to no other line's start.
void Document::shift(size_t from, ptrdiff_t delta) {
  if (!delta || from >= starts_.size()) {
    return;
  }
  if (!pendingDelta_) {
    pendingFrom_ = from;
    pendingDelta_ = delta;
    return;
  }
  auto pending = static_cast<size_t>(pendingDelta_);
  for (auto index = pendingFrom_; index < from; ++index) {
    starts_[index] += pending;
  }
  for (auto index = from; index < pendingFrom_; ++index) {
    starts_[index] -= pending;
  }
  pendingFrom_ = from;
  pendingDelta_ += delta;
}
void Document::settle() {
  auto pending = static_cast<size_t>(pendingDelta_);
  for (auto index = pendingFrom_; pendingDelta_ && index < starts_.size(); ++index) {
    starts_[index] += pending;
  }
  pendingDelta_ = 0;
  pendingFrom_ = 0;
}

void Document::edit(size_t first, size_t last, std::string_view text) {
  // The lines whose starts the change removes or moves: those starting after `first`, up to the
  // line holding `last`, lose their newlines.
  auto line = lineOf(first);
  auto through = lineOf(last);
  std::vector<size_t> added;
  for (size_t at = 0; at < text.size(); ++at) {
    if (text[at] == '\n') {
      added.push_back(first + at + 1);
    }
  }
  auto delta = static_cast<ptrdiff_t>(text.size()) - static_cast<ptrdiff_t>(last - first);
  if (through > line || !added.empty()) {
    settle();
    starts_.erase(starts_.begin() + static_cast<ptrdiff_t>(line + 1),
                  starts_.begin() + static_cast<ptrdiff_t>(through + 1));
    starts_.insert(starts_.begin() + static_cast<ptrdiff_t>(line + 1), added.begin(), added.end());
    shift(line + 1 + added.size(), delta);
  } else {
    shift(line + 1, delta);
  }

  moveGap(first);
  gapEnd_ += last - first;
  if (gapEnd_ - gapStart_ < text.size()) {
    auto length = size();
    auto tail = buffer_.size() - gapEnd_;
    std::vector<char> grown(std::max(buffer_.size() * 2, length + text.size() + kSlack));
    std::memcpy(grown.data(), buffer_.data(), gapStart_);
    std::memcpy(grown.data() + grown.size() - tail, buffer_.data() + gapEnd_, tail);
    gapEnd_ = grown.size() - tail;
    buffer_ = std::move(grown);
  }
  std::memcpy(buffer_.data() + gapStart_, text.data(), text.size());
  gapStart_ += text.size();
}

void Document::replace(size_t first, size_t last, std::string_view text, Selection before) {
  last = std::min(last, size());
  first = std::min(first, last);
  if (first == last && text.empty()) {
    return;
  }
  if (!open_) {
    open_ = Step{{}, before, before, ++serials_};
    redo_.clear();
  }
  auto removed = this->text(first, last);
  auto &changes = open_->changes;
  // Typing extends the insertion before it rather than adding a change per character.
  if (!changes.empty() && removed.empty() &&
      changes.back().at + changes.back().inserted.size() == first) {
    changes.back().inserted.append(text);
  } else {
    changes.push_back({first, std::move(removed), std::string(text)});
  }
  edit(first, last, text);
  ++revision_;
}

void Document::close(Selection after) {
  if (!open_) {
    return;
  }
  open_->after = after;
  undo_.push_back(std::move(*open_));
  open_.reset();
  if (undo_.size() > kHistory) {
    base_ = undo_.front().serial;
    undo_.erase(undo_.begin());
  }
}

void Document::apply(const Change &change, bool forward) {
  if (forward) {
    edit(change.at, change.at + change.removed.size(), change.inserted);
  } else {
    edit(change.at, change.at + change.inserted.size(), change.removed);
  }
}

std::optional<Selection> Document::undo() {
  if (open_) {
    const auto &last = open_->changes.back();
    auto end = last.at + last.inserted.size();
    close({end, end});
  }
  if (undo_.empty()) {
    return std::nullopt;
  }
  auto step = std::move(undo_.back());
  undo_.pop_back();
  changedAt_ = SIZE_MAX;
  for (auto change = step.changes.rbegin(); change != step.changes.rend(); ++change) {
    apply(*change, false);
    changedAt_ = std::min(changedAt_, change->at);
  }
  ++revision_;
  auto before = step.before;
  redo_.push_back(std::move(step));
  return before;
}

std::optional<Selection> Document::redo() {
  if (open_ || redo_.empty()) {
    return std::nullopt;
  }
  auto step = std::move(redo_.back());
  redo_.pop_back();
  changedAt_ = SIZE_MAX;
  for (const auto &change : step.changes) {
    apply(change, true);
    changedAt_ = std::min(changedAt_, change.at);
  }
  ++revision_;
  auto after = step.after;
  undo_.push_back(std::move(step));
  return after;
}

uint64_t Document::top() const {
  if (open_) {
    return open_->serial;
  }
  return undo_.empty() ? base_ : undo_.back().serial;
}
bool Document::modified() const { return top() != saved_; }
void Document::saved() { saved_ = top(); }
void Document::unsaved() { saved_ = 0; }
} // namespace desktop::ui::editor
