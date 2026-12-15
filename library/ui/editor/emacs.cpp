#include "session.h"
#include <algorithm>
#include <charconv>
#include <text/utf8.h>

// The editor's Emacs keys: the mark and region, the kill ring, prefix keys and arguments,
// incremental search, query replace and M-x. See library/ui/editor.md#emacs.
namespace desktop::ui::editor {
namespace {
// Where the mark is kept among the session's marks, so it moves with the text.
constexpr char32_t kMark = 0x10fffe;
constexpr size_t kKillRing = 60;
// Typing is undone in runs of this many characters, as Emacs amalgamates them.
constexpr size_t kTypingRun = 20;

// The commands M-x offers, in the order its completion lists them.
const char *const kCommands[] = {
    "delete-trailing-whitespace",
    "display-line-numbers-mode",
    "find-file",
    "goto-line",
    "indent-tabs-mode",
    "kill-emacs",
    "query-replace",
    "query-replace-regexp",
    "read-only-mode",
    "replace-regexp",
    "replace-string",
    "revert-buffer",
    "save-buffer",
    "save-buffers-kill-terminal",
    "sort-lines",
    "toggle-truncate-lines",
    "undo",
    "undo-redo",
    "upcase-region",
    "downcase-region",
    "whitespace-mode",
    "write-file",
};

bool hasCapital(std::string_view text) {
  return std::any_of(text.begin(), text.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
}

// A key as Emacs writes it: C-x, M-f, C-M-s, RET, DEL, TAB, or a character typed.
std::string described(const KeyPress &press) {
  std::string result;
  if (press.control) {
    result += "C-";
  }
  if (press.alt) {
    result += "M-";
  }
  switch (press.key) {
  case Key::Character: {
    auto text = press.text;
    if (press.control && text.size() == 1 && text[0] >= 'A' && text[0] <= 'Z') {
      text[0] = static_cast<char>(text[0] + 32);
    }
    return result + text;
  }
  case Key::Enter:
    return result + "RET";
  case Key::Backspace:
    return result + "DEL";
  case Key::Tab:
    return result + "TAB";
  case Key::Escape:
    return result + "ESC";
  case Key::Space:
    return result + "SPC";
  case Key::Delete:
    return result + "<delete>";
  case Key::Left:
    return result + (press.shift ? "S-" : "") + "<left>";
  case Key::Right:
    return result + (press.shift ? "S-" : "") + "<right>";
  case Key::Up:
    return result + (press.shift ? "S-" : "") + "<up>";
  case Key::Down:
    return result + (press.shift ? "S-" : "") + "<down>";
  case Key::Home:
    return result + (press.shift ? "S-" : "") + "<home>";
  case Key::End:
    return result + (press.shift ? "S-" : "") + "<end>";
  case Key::PageUp:
    return result + (press.shift ? "S-" : "") + "<prior>";
  case Key::PageDown:
    return result + (press.shift ? "S-" : "") + "<next>";
  case Key::Insert:
    return result + "<insert>";
  default:
    return result + "<f" +
           std::to_string(static_cast<int>(press.key) - static_cast<int>(Key::F1) + 1) + ">";
  }
}

class Emacs : public Keymap {
public:
  bool key(Session &s, const KeyPress &press) override {
    auto name = described(press);
    if (quoting_) {
      quoting_ = false;
      return insertQuoted(s, press);
    }
    if (query_) {
      return queryKey(s, name);
    }
    if (zapping_) {
      zapping_ = false;
      if (name == "C-g") {
        s.say("Quit");
        return true;
      }
      return false;
    }
    if (isearch_) {
      if (searchKey(s, press, name)) {
        return true;
      }
      // Any other command ends the search where it found, and then runs.
      exitSearch(s);
    }
    if (s.prompt) {
      if (name == "TAB" && completing_) {
        complete(s);
        return true;
      }
      return s.promptKey(press);
    }
    return command(s, name, press.shift);
  }

  bool text(Session &s, std::string_view text) override {
    if (quoting_) {
      quoting_ = false;
      return selfInsert(s, text, 1);
    }
    if (query_) {
      return queryKey(s, std::string(text));
    }
    if (zapping_) {
      zapping_ = false;
      return zap(s, std::string(text));
    }
    if (isearch_) {
      s.promptText(text);
      return true;
    }
    if (s.prompt) {
      return s.promptText(text);
    }
    // Digits after C-u make its argument; - after it negates.
    if (arguing_ &&
        (std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }) ||
         (text == "-" && digits_.empty()))) {
      digits_ += text;
      return true;
    }
    if (!prefix_.empty()) {
      return command(s, std::string(text), false);
    }
    auto count = argument();
    clearArgument();
    return selfInsert(s, text, count > 0 ? static_cast<size_t>(count) : 1);
  }

  std::string mode(const Session &) const override {
    std::string shown;
    if (arguing_) {
      shown = "C-u" + (digits_.empty() ? std::string() : " " + digits_) + "-";
    }
    if (!prefix_.empty()) {
      shown += (shown.empty() ? "" : " ") + prefix_ + "-";
    }
    return shown;
  }

  // C-y's text, or Super+V's: what another program copied joins the kill ring first. Super+V
  // replaces an active region, as typing does; C-y yanks at point.
  bool pasted(Session &s, std::optional<std::string> text) override {
    if (text && *text != copied_ && !ahead_) {
      push(*text);
      copied_ = *text;
    }
    if (!yanking_) {
      if (!text) {
        return false;
      }
      if (!active_) {
        s.selection.anchor = s.selection.caret;
      }
      s.close();
      s.insert(*text);
      deactivate(s);
      s.close();
      return true;
    }
    yanking_ = false;
    if (ring_.empty()) {
      return false;
    }
    yank(s, 0);
    // The yank finished after its command did, and M-y follows it.
    lastWasYank_ = true;
    return true;
  }
  bool cut(Session &s) override {
    bool changed = Keymap::cut(s);
    deactivate(s);
    return changed;
  }
  void pointed(Session &s, bool selecting) override {
    end(s);
    active_ = selecting;
    if (selecting) {
      s.marks[kMark] = s.selection.anchor;
    }
  }
  void interrupted(Session &s) override { end(s); }

  // As C-s does, with no prefix or argument.
  bool find(Session &s) override {
    if (query_) {
      return false;
    }
    begin(s);
    startSearch(s, true, false);
    return true;
  }
  // As C-s and C-r do in a search, which it starts with what was last searched for, except that
  // turning around leaves the match it is at rather than going to its other end.
  bool findAgain(Session &s, bool backward) override {
    if (!isearch_ && (s.prompt || !find(s))) {
      return false;
    }
    isearch_->forward = !backward;
    return searchKey(s, {}, backward ? "C-r" : "C-s");
  }
  // As M-% does, with no prefix or argument.
  bool replace(Session &s) override {
    if (query_) {
      return false;
    }
    begin(s);
    askReplace(s, false, true);
    return true;
  }

private:
  // Ends what the keys had under way, for a command to start.
  void begin(Session &s) {
    end(s);
    quoting_ = zapping_ = false;
    prefix_.clear();
    clearArgument();
    killed_ = lastWasYank_ = false;
  }

  // ---- Arguments, prefixes and the mark ----

  // The numeric argument: C-u alone is 4 and each C-u more multiplies it by 4; digits after it, or
  // after M-, give it; - negates it.
  long argument() const {
    if (!arguing_ && digits_.empty()) {
      return 1;
    }
    if (digits_ == "-") {
      return -1;
    }
    if (!digits_.empty()) {
      long value = 0;
      auto first = digits_.data() + (digits_[0] == '-' ? 1 : 0);
      std::from_chars(first, digits_.data() + digits_.size(), value);
      return digits_[0] == '-' ? -value : value;
    }
    return multiplier_;
  }
  bool argued() const { return arguing_ || !digits_.empty(); }
  void clearArgument() {
    arguing_ = false;
    digits_.clear();
    multiplier_ = 4;
  }

  bool active(const Session &) const { return active_; }
  void setMark(Session &s, size_t at, bool activate = true) {
    s.marks[kMark] = at;
    active_ = activate;
    s.select(at, s.selection.caret);
    if (!active_) {
      s.select(s.selection.caret, s.selection.caret);
    }
  }
  std::optional<size_t> mark(const Session &s) const {
    auto found = s.marks.find(kMark);
    return found == s.marks.end() ? std::nullopt : std::optional<size_t>(found->second);
  }
  void deactivate(Session &s) {
    active_ = false;
    shifted_ = false;
    s.selection.anchor = s.selection.caret;
  }
  // Moves point; with the region active it extends, as the mark stays. A shifted motion starts a
  // region of its own, and an unshifted one ends it.
  void go(Session &s, size_t offset, bool shift) {
    if (shift && !active_) {
      setMark(s, s.selection.caret);
      shifted_ = true;
    } else if (!shift && shifted_) {
      deactivate(s);
    }
    auto keep = s.goal;
    s.moveTo(offset, active_);
    s.goal = keep;
  }
  void goVertical(Session &s, long rows, bool shift) {
    if (shift && !active_) {
      setMark(s, s.selection.caret);
      shifted_ = true;
    } else if (!shift && shifted_) {
      deactivate(s);
    }
    if (!s.vertical(rows, true, active_)) {
      s.say(rows < 0 ? "Beginning of buffer" : "End of buffer");
    }
  }

  // Ends whatever run of input was going on: typing, killing, yanking.
  void end(Session &s) {
    if (typed_) {
      s.close();
      typed_ = 0;
    }
  }

  // ---- The kill ring ----

  void push(std::string text) {
    ring_.insert(ring_.begin(), std::move(text));
    if (ring_.size() > kKillRing) {
      ring_.pop_back();
    }
  }
  // Kills [first, last): a kill following a kill joins it, after it or, killing backward, before.
  void kill(Session &s, size_t first, size_t last, bool backward) {
    if (first > last) {
      std::swap(first, last);
    }
    auto text = s.text(first, last);
    auto appended = killed_ && !ring_.empty();
    if (appended) {
      ring_.front() = backward ? text + ring_.front() : ring_.front() + text;
    } else {
      push(text);
    }
    keep(s, ring_.front(), appended);
    if (s.editable()) {
      s.replace(first, last, {});
      s.moveTo(first);
    }
    killedNow_ = true;
  }
  // What the kill ring takes reaches the clipboard too, unless it is more than it holds: a kill
  // appended to the last amends the clipboard's history rather than adding to it.
  void keep(Session &s, const std::string &text, bool appended = false) {
    ahead_ =
        !s.copy(text, appended ? window::ClipboardKeep::kAmend : window::ClipboardKeep::kHistory);
    if (!ahead_) {
      copied_ = text;
    }
  }
  // Inserts kill ring entry `index` at point, remembering where for M-y, with the mark before it.
  void yank(Session &s, size_t index) {
    if (ring_.empty() || !s.editable()) {
      return;
    }
    index %= ring_.size();
    auto at = s.selection.caret;
    s.close();
    s.replace(at, at, ring_[index]);
    s.marks[kMark] = at;
    s.moveTo(at + ring_[index].size());
    s.close();
    yanked_ = {at, at + ring_[index].size(), index};
    yankedNow_ = true;
  }

  // ---- Words and lines ----

  char32_t characterAt(Session &s, size_t offset) {
    if (offset >= s.size()) {
      return '\n';
    }
    auto text = s.text(offset, s.next(offset));
    size_t at = 0;
    return text.empty() ? '\n' : text::next(text, at);
  }
  bool word(Session &s, size_t offset) { return wordCharacter(characterAt(s, offset)); }
  // Forward over anything that is not a word, then over a word, to its end.
  size_t forwardWord(Session &s, size_t offset) {
    while (offset < s.size() && !word(s, offset)) {
      offset = s.next(offset);
    }
    while (offset < s.size() && word(s, offset)) {
      offset = s.next(offset);
    }
    return offset;
  }
  size_t backwardWord(Session &s, size_t offset) {
    while (offset > 0 && !word(s, s.previous(offset))) {
      offset = s.previous(offset);
    }
    while (offset > 0 && word(s, s.previous(offset))) {
      offset = s.previous(offset);
    }
    return offset;
  }
  size_t words(Session &s, size_t offset, long count) {
    for (long step = 0; step < std::abs(count); ++step) {
      offset = count > 0 ? forwardWord(s, offset) : backwardWord(s, offset);
    }
    return offset;
  }
  // The end of the paragraph after or before point: the next or previous blank line.
  size_t paragraph(Session &s, size_t offset, bool forward) {
    auto line = s.lineOf(offset);
    if (forward) {
      while (line + 1 < s.lines() && s.blank(line)) {
        ++line;
      }
      while (line + 1 < s.lines() && !s.blank(line)) {
        ++line;
      }
      return s.blank(line) ? s.lineStart(line) : s.lineEnd(line);
    }
    while (line > 0 && s.blank(line)) {
      --line;
    }
    while (line > 0 && !s.blank(line)) {
      --line;
    }
    return s.lineStart(line);
  }

  // ---- Commands ----

  bool command(Session &s, const std::string &key, bool shift) {
    // Space is typed, as text, unless it follows a prefix.
    if (key == "SPC" && prefix_.empty()) {
      return false;
    }
    // A prefix gathers the key after it.
    auto name = prefix_.empty() ? key : prefix_ + " " + key;
    prefix_.clear();
    if (name == "C-x" || name == "M-g" || name == "C-c" || name == "ESC") {
      prefix_ = name;
      return true;
    }
    if (name.starts_with("ESC ")) {
      name = "M-" + name.substr(4);
    }
    if (name == "C-u") {
      if (arguing_ && digits_.empty()) {
        multiplier_ *= 4;
      }
      arguing_ = true;
      return true;
    }
    if (name.size() == 3 && name.starts_with("M-") &&
        ((name[2] >= '0' && name[2] <= '9') || name[2] == '-')) {
      digits_ += name.substr(2);
      return true;
    }
    auto count = argument();
    bool argued = this->argued();
    clearArgument();
    bool killed = killed_;
    killed_ = false;
    killedNow_ = false;
    bool yanked = yanked_.has_value() && lastWasYank_;
    lastWasYank_ = false;
    yankedNow_ = false;
    bool changed = run(s, name, count, argued, shift, killed, yanked);
    killed_ = killedNow_;
    lastWasYank_ = yankedNow_;
    return changed;
  }

  bool run(Session &s, const std::string &name, long count, bool argued, bool shift, bool killed,
           bool yanked) {
    auto caret = s.selection.caret;
    auto line = s.lineOf(caret);
    // A key that is not typing ends a run of typing.
    if (typed_) {
      s.close();
      typed_ = 0;
    }
    auto region = [&]() -> std::optional<Match> {
      auto marked = mark(s);
      if (!marked) {
        s.say("The mark is not set now, so there is no region");
        return std::nullopt;
      }
      return Match{std::min(*marked, caret), std::max(*marked, caret)};
    };
    auto edit = [&](auto change) {
      if (!s.editable()) {
        s.say("Buffer is read-only");
        return true;
      }
      s.close();
      change();
      s.close();
      deactivate(s);
      return true;
    };
    // Motions.
    if (name == "C-f" || name == "<right>" || name == "S-<right>") {
      auto to = caret;
      for (long step = 0; step < std::abs(count); ++step) {
        to = count > 0 ? s.next(to) : s.previous(to);
      }
      go(s, to, shift);
      return true;
    }
    if (name == "C-b" || name == "<left>" || name == "S-<left>") {
      auto to = caret;
      for (long step = 0; step < std::abs(count); ++step) {
        to = count > 0 ? s.previous(to) : s.next(to);
      }
      go(s, to, shift);
      return true;
    }
    if (name == "C-n" || name == "<down>" || name == "S-<down>") {
      goVertical(s, count, shift);
      return true;
    }
    if (name == "C-p" || name == "<up>" || name == "S-<up>") {
      goVertical(s, -count, shift);
      return true;
    }
    if (name == "M-f" || name == "M-<right>" || name == "M-S-<right>" || name == "C-<right>") {
      go(s, words(s, caret, count), shift);
      return true;
    }
    if (name == "M-b" || name == "M-<left>" || name == "M-S-<left>" || name == "C-<left>") {
      go(s, words(s, caret, -count), shift);
      return true;
    }
    if (name == "C-a" || name == "<home>" || name == "S-<home>") {
      go(s,
         s.lineStart(std::min(s.lines() - 1, line + static_cast<size_t>(std::max(0L, count - 1)))),
         shift);
      return true;
    }
    if (name == "C-e" || name == "<end>" || name == "S-<end>") {
      go(s, s.lineEnd(std::min(s.lines() - 1, line + static_cast<size_t>(std::max(0L, count - 1)))),
         shift);
      return true;
    }
    if (name == "M-m") {
      go(s, s.firstNonBlank(line), shift);
      return true;
    }
    if (name == "M-<" || name == "C-<home>" || name == "M->" || name == "C-<end>") {
      // The mark is left where point was, as for any long jump.
      if (!active_) {
        s.marks[kMark] = caret;
        s.say("Mark set");
      }
      go(s, name == "M-<" || name == "C-<home>" ? 0 : s.size(), shift);
      return true;
    }
    if (name == "C-v" || name == "<next>" || name == "M-v" || name == "<prior>") {
      bool down = name == "C-v" || name == "<next>";
      auto rows = static_cast<long>(std::max<size_t>(1, s.shownRows() - 2));
      if (argued) {
        rows = count;
      }
      if (!down) {
        rows = -rows;
      }
      if (!s.scroll(rows)) {
        s.say(down ? "End of buffer" : "Beginning of buffer");
      }
      goVertical(s, rows, shift);
      return true;
    }
    if (name == "M-}" || name == "M-{") {
      auto to = caret;
      for (long step = 0; step < std::abs(count); ++step) {
        to = paragraph(s, to, name == "M-}");
      }
      go(s, to, shift);
      return true;
    }
    if (name == "C-l") {
      // Center, then top, then bottom, as it goes round when pressed again.
      recenter_ = lastWasRecenter_ ? (recenter_ + 1) % 3 : 0;
      s.align(recenter_ == 0   ? Session::Align::Center
              : recenter_ == 1 ? Session::Align::Top
                               : Session::Align::Bottom);
      lastWasRecenter_ = true;
      return true;
    }
    lastWasRecenter_ = false;
    if (name == "M-g g" || name == "M-g M-g") {
      if (argued) {
        goToLine(s, static_cast<size_t>(std::max(1L, count)));
        return true;
      }
      askLine(s);
      return true;
    }

    // The mark.
    if (name == "C-SPC" || name == "C-@") {
      if (argued) {
        // C-u C-SPC goes back to the mark.
        if (auto marked = mark(s)) {
          deactivate(s);
          s.moveTo(*marked);
        }
        return true;
      }
      setMark(s, caret);
      s.say("Mark set");
      return true;
    }
    if (name == "C-x C-x") {
      auto marked = mark(s);
      if (!marked) {
        s.say("No mark set in this buffer");
        return true;
      }
      s.marks[kMark] = caret;
      active_ = true;
      s.select(caret, *marked);
      return true;
    }
    if (name == "C-x h") {
      s.marks[kMark] = s.size();
      active_ = true;
      s.select(s.size(), 0);
      return true;
    }
    if (name == "C-g" || name == "ESC ESC" || name == "M-ESC") {
      deactivate(s);
      s.say("Quit");
      return true;
    }

    // Killing and yanking.
    if (name == "C-k") {
      if (!s.editable()) {
        s.say("Buffer is read-only");
        return true;
      }
      size_t to = caret;
      killed_ = killed;
      if (argued && count == 0) {
        kill(s, s.lineStart(line), caret, true);
      } else if (argued) {
        auto target = static_cast<long>(line) + count;
        target = std::clamp(target, 0L, static_cast<long>(s.lines()));
        to = target >= static_cast<long>(s.lines()) ? s.size()
                                                    : s.lineStart(static_cast<size_t>(target));
        kill(s, caret, to, count < 0);
      } else {
        // The rest of the line, or with only white space left, the line's end too.
        auto end = s.lineEnd(line);
        bool blank = true;
        for (auto at = caret; at < end; ++at) {
          blank = blank && (s.at(at) == ' ' || s.at(at) == '\t');
        }
        to = blank && end < s.size() ? end + 1 : end;
        if (to == caret) {
          s.say("End of buffer");
          return true;
        }
        kill(s, caret, to, false);
      }
      deactivate(s);
      return true;
    }
    if (name == "C-w" || name == "S-<delete>") {
      auto range = region();
      if (!range) {
        return true;
      }
      if (!s.editable()) {
        // Read-only: kept, as copy-region would.
        push(s.text(range->first, range->last));
        keep(s, ring_.front());
        return true;
      }
      s.close();
      killed_ = killed;
      kill(s, range->first, range->last, false);
      s.close();
      deactivate(s);
      return true;
    }
    if (name == "M-w" || name == "C-<insert>") {
      auto range = region();
      if (!range) {
        return true;
      }
      push(s.text(range->first, range->last));
      keep(s, ring_.front());
      deactivate(s);
      return true;
    }
    if (name == "M-d" || name == "C-<delete>" || name == "M-<delete>") {
      if (!s.editable()) {
        return true;
      }
      s.close();
      killed_ = killed;
      kill(s, caret, words(s, caret, count), count < 0);
      s.close();
      deactivate(s);
      return true;
    }
    if (name == "M-DEL" || name == "C-DEL") {
      if (!s.editable()) {
        return true;
      }
      s.close();
      killed_ = killed;
      kill(s, words(s, caret, -count), caret, count > 0);
      s.close();
      deactivate(s);
      return true;
    }
    if (name == "C-y" || name == "S-<insert>") {
      if (!s.editable()) {
        s.say("Buffer is read-only");
        return true;
      }
      deactivate(s);
      // The clipboard comes first, when another program has copied since.
      if (!ahead_) {
        yanking_ = true;
        s.paste();
        return true;
      }
      yank(s, argued ? static_cast<size_t>(std::max(0L, count - 1)) : 0);
      return true;
    }
    if (name == "M-y") {
      if (!yanked || !yanked_) {
        s.say("Previous command was not a yank");
        return true;
      }
      auto previous = *yanked_;
      auto index = (previous.index + static_cast<size_t>(std::max(1L, count))) % ring_.size();
      s.close();
      s.replace(previous.first, previous.last, ring_[index]);
      s.moveTo(previous.first + ring_[index].size());
      s.close();
      yanked_ = {previous.first, previous.first + ring_[index].size(), index};
      yankedNow_ = true;
      return true;
    }

    // Deleting.
    if (name == "C-d" || name == "<delete>") {
      return edit([&] {
        auto to = caret;
        for (long step = 0; step < std::abs(count); ++step) {
          to = count > 0 ? s.next(to) : s.previous(to);
        }
        if (argued) {
          killed_ = false;
          kill(s, caret, to, count < 0);
        } else {
          s.replace(std::min(caret, to), std::max(caret, to), {});
          s.moveTo(std::min(caret, to));
        }
      });
    }
    if (name == "DEL" || name == "C-h") {
      if (active_ && !s.selection.empty()) {
        return edit([&] {
          auto first = s.selection.first(), last = s.selection.last();
          s.replace(first, last, {});
          s.moveTo(first);
        });
      }
      return edit([&] {
        auto from = caret;
        for (long step = 0; step < std::abs(count); ++step) {
          from = count > 0 ? s.previous(from) : s.next(from);
        }
        s.replace(std::min(caret, from), std::max(caret, from), {});
        s.moveTo(std::min(caret, from));
      });
    }
    if (name == "M-\\" || name == "M-SPC") {
      return edit([&] {
        auto start = s.lineStart(line), end = s.lineEnd(line);
        auto first = caret, last = caret;
        while (first > start && (s.at(first - 1) == ' ' || s.at(first - 1) == '\t')) {
          --first;
        }
        while (last < end && (s.at(last) == ' ' || s.at(last) == '\t')) {
          ++last;
        }
        auto keep = name == "M-SPC" ? std::string(" ") : std::string();
        s.replace(first, last, keep);
        s.moveTo(first + keep.size());
      });
    }
    if (name == "M-^") {
      if (line == 0) {
        return true;
      }
      return edit([&] {
        // This line joins the one before, with one space between.
        auto start = s.lineStart(line);
        auto first = start - 1;
        while (first > s.lineStart(line - 1) &&
               (s.at(first - 1) == ' ' || s.at(first - 1) == '\t')) {
          --first;
        }
        auto last = s.firstNonBlank(line);
        bool spaced = first > s.lineStart(line - 1) && last < s.lineEnd(line) && s.at(last) != ')';
        s.replace(first, last, spaced ? " " : "");
        s.moveTo(first);
      });
    }
    if (name == "C-x C-o") {
      return edit([&] {
        // Blank lines around point go, but for one when point is on one.
        auto first = line, last = line;
        if (!s.blank(line)) {
          if (line + 1 >= s.lines() || !s.blank(line + 1)) {
            return;
          }
          first = last = line + 1;
        }
        while (first > 0 && s.blank(first - 1)) {
          --first;
        }
        while (last + 1 < s.lines() && s.blank(last + 1)) {
          ++last;
        }
        bool onBlank = s.blank(line);
        auto from = onBlank ? s.lineEnd(first) : s.lineStart(first);
        auto to =
            s.lineEnd(last) < s.size() ? s.lineEnd(last) + (onBlank ? 0 : 1) : s.lineEnd(last);
        if (onBlank && first == last) {
          from = s.lineStart(first);
          to = std::min(s.size(), s.lineEnd(last) + 1);
        }
        s.replace(from, to, {});
        s.moveTo(std::min(from, s.size()));
      });
    }
    if (name == "M-z") {
      zapping_ = true;
      zapCount_ = count;
      s.say("Zap to char: ");
      return true;
    }

    // Inserting.
    if (name == "RET" || name == "C-m" || name == "C-j") {
      return edit([&] {
        if (active_ && !s.selection.empty()) {
          auto first = s.selection.first();
          s.replace(first, s.selection.last(), {});
          s.moveTo(first);
        }
        for (long step = 0; step < std::max(1L, count); ++step) {
          auto at = s.selection.caret;
          auto indent = s.newLine(s.lineOf(at));
          auto within = at - s.lineStart(s.lineOf(at));
          if (within < indent.size()) {
            indent.resize(within);
          }
          s.insert("\n" + indent);
        }
      });
    }
    if (name == "C-o") {
      return edit([&] {
        std::string lines(static_cast<size_t>(std::max(1L, count)), '\n');
        s.replace(caret, caret, lines);
        s.moveTo(caret);
      });
    }
    if (name == "TAB") {
      if (active_ && s.lineOf(s.selection.first()) != s.lineOf(s.selection.last())) {
        return edit(
            [&] { s.indent(s.lineOf(s.selection.first()), s.lineOf(s.selection.last()), 1); });
      }
      if (s.options.expandTabs) {
        auto step = std::max(1u, s.options.indentWidth);
        return selfInsert(s, std::string(step - s.column(caret) % step, ' '), 1);
      }
      return selfInsert(s, "\t", 1);
    }
    if (name == "S-TAB" || name == "C-x TAB") {
      auto first = s.lineOf(s.selection.first()), last = s.lineOf(s.selection.last());
      return edit([&] { s.indent(first, last, name == "S-TAB" ? -1 : count); });
    }
    if (name == "C-q") {
      quoting_ = true;
      return true;
    }

    // Transposing and case.
    if (name == "C-t") {
      return edit([&] {
        auto end = s.lineEnd(line);
        // At the end of a line, the two characters before point; otherwise those either side.
        auto at = caret == end && caret > s.lineStart(line) ? s.previous(caret) : caret;
        if (at == s.lineStart(line) || at >= s.size()) {
          return;
        }
        auto before = s.previous(at), after = s.next(at);
        auto swapped = s.text(at, after) + s.text(before, at);
        s.replace(before, after, swapped);
        s.moveTo(after);
      });
    }
    if (name == "M-t") {
      return edit([&] {
        auto secondEnd = forwardWord(s, caret);
        auto secondStart = backwardWord(s, secondEnd);
        auto firstStart = backwardWord(s, secondStart);
        auto firstEnd = forwardWord(s, firstStart);
        if (firstStart == secondStart || firstEnd > secondStart) {
          return;
        }
        auto first = s.text(firstStart, firstEnd), between = s.text(firstEnd, secondStart),
             second = s.text(secondStart, secondEnd);
        s.replace(firstStart, secondEnd, second + between + first);
        s.moveTo(secondEnd);
      });
    }
    if (name == "M-u" || name == "M-l" || name == "M-c") {
      return edit([&] {
        auto to = words(s, caret, count);
        auto first = std::min(caret, to), last = std::max(caret, to);
        auto text = s.text(first, last);
        std::string made;
        if (name == "M-u") {
          made = upper(text);
        } else if (name == "M-l") {
          made = lower(text);
        } else {
          // Each word's first letter capital, the rest small.
          bool start = true;
          for (size_t at = 0; at < text.size();) {
            auto begin = at;
            auto character = text::next(text, at);
            bool letter = wordCharacter(character);
            if (letter) {
              text::append(made, start ? upper(character) : lower(character));
            } else {
              made.append(text, begin, at - begin);
            }
            start = !letter;
          }
        }
        s.replace(first, last, made);
        s.moveTo(count > 0 ? last : first);
      });
    }
    if (name == "C-x C-u" || name == "C-x C-l" || name == "upcase-region" ||
        name == "downcase-region") {
      auto range = region();
      if (!range) {
        return true;
      }
      bool up = name == "C-x C-u" || name == "upcase-region";
      return edit([&] {
        auto text = s.text(range->first, range->last);
        s.replace(range->first, range->last, up ? upper(text) : lower(text));
        s.moveTo(caret);
      });
    }

    // Undo.
    if (name == "C-/" || name == "C-_" || name == "C-x u" || name == "C-z") {
      deactivate(s);
      for (long step = 0; step < std::max(1L, count); ++step) {
        if (!s.undo()) {
          s.say("No further undo information");
          break;
        }
      }
      deactivate(s);
      return true;
    }
    if (name == "C-?" || name == "C-M-_" || name == "C-S-/" || name == "C-M-/") {
      for (long step = 0; step < std::max(1L, count); ++step) {
        if (!s.redo()) {
          s.say("No further redo information");
          break;
        }
      }
      deactivate(s);
      return true;
    }

    // Searching and replacing.
    if (name == "C-s" || name == "C-r" || name == "C-M-s" || name == "C-M-r") {
      startSearch(s, name == "C-s" || name == "C-M-s", name.starts_with("C-M-") || argued);
      return true;
    }
    if (name == "M-%" || name == "C-M-%") {
      askReplace(s, name == "C-M-%", true);
      return true;
    }

    // Files and the window.
    if (name == "C-x C-s" || name == "C-x s") {
      s.request({Request::Kind::Save});
      return true;
    }
    if (name == "C-x C-w") {
      askPath(s, "Write file: ", Request::Kind::SaveAs);
      return true;
    }
    if (name == "C-x C-f") {
      askPath(s, "Find file: ", Request::Kind::Open);
      return true;
    }
    if (name == "C-x C-c" || name == "C-x k") {
      s.request({Request::Kind::Close});
      return true;
    }
    if (name == "C-x C-q") {
      s.options.readOnly = !s.options.readOnly;
      s.say(s.options.readOnly ? "Read-Only mode enabled" : "Read-Only mode disabled");
      return true;
    }
    if (name == "M-x") {
      askCommand(s);
      return true;
    }
    if (name == "<insert>") {
      s.overwrite = !s.overwrite;
      s.say(s.overwrite ? "Overwrite mode enabled" : "Overwrite mode disabled");
      return true;
    }
    if (name.starts_with("C-x ") || name.starts_with("M-g ") || name.starts_with("C-c ")) {
      s.say(name + " is undefined");
      return true;
    }
    return false;
  }

  bool selfInsert(Session &s, std::string_view text, size_t count) {
    if (!s.editable()) {
      s.say("Buffer is read-only");
      return true;
    }
    killed_ = false;
    lastWasYank_ = false;
    lastWasRecenter_ = false;
    // With the region active, typing replaces it.
    if (active_ && !s.selection.empty()) {
      s.close();
      typed_ = 0;
    }
    if (!active_) {
      s.selection.anchor = s.selection.caret;
    }
    active_ = false;
    shifted_ = false;
    if (typed_ >= kTypingRun) {
      s.close();
      typed_ = 0;
    }
    std::string repeated;
    for (size_t step = 0; step < count; ++step) {
      repeated += text;
    }
    s.insert(repeated);
    ++typed_;
    return true;
  }
  bool insertQuoted(Session &s, const KeyPress &press) {
    std::string text;
    if (press.key == Key::Tab) {
      text = "\t";
    } else if (press.key == Key::Enter) {
      text = "\n";
    } else if (press.key == Key::Escape) {
      text = "\x1b";
    } else if (press.key == Key::Character && press.control && press.text.size() == 1) {
      text = std::string(1, static_cast<char>(press.text[0] & 0x1f));
    } else if (press.key == Key::Character) {
      text = press.text;
    }
    return !text.empty() && selfInsert(s, text, 1);
  }
  bool zap(Session &s, const std::string &sought) {
    auto caret = s.selection.caret;
    auto at = caret;
    long found = 0;
    while (at < s.size() && found < std::abs(zapCount_)) {
      auto next = s.next(at);
      if (s.text(at, next) == sought) {
        ++found;
      }
      at = next;
      if (found == std::abs(zapCount_)) {
        break;
      }
    }
    if (found < std::abs(zapCount_)) {
      s.say("Search failed: \"" + sought + "\"");
      return true;
    }
    s.close();
    killed_ = false;
    kill(s, caret, at, false);
    s.close();
    return true;
  }

  // ---- Going to a line ----

  void goToLine(Session &s, size_t line) {
    s.marks[kMark] = s.selection.caret;
    deactivate(s);
    s.moveTo(s.lineStart(std::min(line - 1, s.lines() - 1)));
    s.align(Session::Align::Center);
  }
  void askLine(Session &s) {
    Prompt prompt;
    prompt.label = "Goto line: ";
    prompt.entered = [this](Session &session, std::string typed) {
      size_t line = 0;
      auto [end, error] = std::from_chars(typed.data(), typed.data() + typed.size(), line);
      if (error != std::errc() || !line) {
        session.say("Not a line number: " + typed);
        return;
      }
      goToLine(session, line);
    };
    s.ask(std::move(prompt));
  }
  void askPath(Session &s, std::string label, Request::Kind kind) {
    Prompt prompt;
    prompt.label = std::move(label);
    prompt.history = &paths_;
    prompt.entered = [kind](Session &session, std::string typed) {
      if (!typed.empty() || kind == Request::Kind::Open || kind == Request::Kind::SaveAs) {
        session.request({kind, std::move(typed)});
      }
    };
    s.ask(std::move(prompt));
  }

  // ---- Incremental search ----

  struct Search {
    bool forward = true;
    bool regex = false;
    Selection started;
    Place top;
    bool failing = false;
  };
  Pattern pattern(const std::string &text, bool regex) {
    Pattern made;
    made.text = text;
    made.regex = regex;
    made.ignoreCase = !hasCapital(text);
    return made;
  }
  void startSearch(Session &s, bool forward, bool regex) {
    isearch_ = Search{forward, regex, s.selection, s.top, false};
    deactivate(s);
    Prompt prompt;
    prompt.label = label();
    prompt.changed = [this](Session &session) {
      if (!isearch_) {
        return;
      }
      // From where the search began, or the match being extended, for what is typed so far.
      auto from = isearch_->forward ? std::min(session.selection.first(), session.selection.caret)
                                    : session.selection.last();
      if (session.prompt->text.empty()) {
        session.select(isearch_->started.caret, isearch_->started.caret);
        session.highlight = {};
        isearch_->failing = false;
      } else {
        findNext(session, from, false);
      }
      if (session.prompt) {
        session.prompt->label = label();
      }
    };
    s.ask(std::move(prompt));
  }
  std::string label() const {
    std::string made = isearch_ && isearch_->failing ? "Failing " : "";
    if (isearch_ && isearch_->regex) {
      made += "Regexp ";
    }
    made += "I-search";
    if (isearch_ && !isearch_->forward) {
      made += " backward";
    }
    return made + ": ";
  }
  // Finds the search's text from `from`, selecting the match with point at its far end. Wrapping
  // starts again at the top or the bottom once a search has failed.
  void findNext(Session &s, size_t from, bool wrap) {
    auto text = s.prompt ? s.prompt->text : std::string();
    auto made = pattern(text, isearch_->regex);
    s.highlight = made;
    auto found = s.find(made, from, !isearch_->forward, wrap);
    if (!found) {
      isearch_->failing = true;
      return;
    }
    isearch_->failing = false;
    if (isearch_->forward) {
      s.select(found->first, found->last);
    } else {
      s.select(found->last, found->first);
    }
  }
  bool searchKey(Session &s, const KeyPress &press, const std::string &name) {
    bool forward = name == "C-s" || name == "C-M-s";
    if (forward || name == "C-r" || name == "C-M-r") {
      if (s.prompt && s.prompt->text.empty()) {
        // Again at once: the last search.
        s.prompt->text = lastSearch_;
        s.prompt->caret = lastSearch_.size();
        s.prompt->fresh = false;
      }
      bool turned = isearch_->forward != forward;
      isearch_->forward = forward;
      if (s.prompt && !s.prompt->text.empty()) {
        auto from = turned ? s.selection.caret : forward ? s.selection.last() : s.selection.first();
        bool wrap = isearch_->failing;
        if (wrap) {
          from = forward ? 0 : s.size();
        }
        findNext(s, from, wrap);
      }
      if (s.prompt) {
        s.prompt->label = label();
      }
      return true;
    }
    if (name == "RET") {
      exitSearch(s);
      return true;
    }
    if (name == "C-g") {
      // A failing search loses what failed; otherwise the search is abandoned.
      if (isearch_->failing && s.prompt) {
        while (!s.prompt->text.empty() && isearch_->failing) {
          s.prompt->text.pop_back();
          s.prompt->caret = s.prompt->text.size();
          auto from = isearch_->forward ? isearch_->started.caret : isearch_->started.caret;
          if (s.prompt->text.empty()) {
            isearch_->failing = false;
            s.select(isearch_->started.caret, isearch_->started.caret);
          } else {
            findNext(s, from, false);
          }
        }
        s.prompt->label = label();
        return true;
      }
      auto started = isearch_->started;
      auto top = isearch_->top;
      isearch_.reset();
      s.prompt.reset();
      s.highlight = {};
      s.select(started.anchor, started.caret);
      s.top = top;
      s.say("Quit");
      return true;
    }
    if (name == "DEL") {
      s.promptKey(press);
      return true;
    }
    if (name == "M-c") {
      return true;
    }
    return false;
  }
  void exitSearch(Session &s) {
    if (!isearch_) {
      return;
    }
    if (s.prompt && !s.prompt->text.empty()) {
      lastSearch_ = s.prompt->text;
    }
    // Point stays where the match left it, and the mark where the search began.
    s.marks[kMark] = isearch_->started.caret;
    isearch_.reset();
    s.prompt.reset();
    s.highlight = {};
    auto caret = s.selection.caret;
    s.select(caret, caret);
    if (s.selection.caret != s.marks[kMark]) {
      s.say("Mark saved where search started");
    }
  }

  // ---- Query replace ----

  struct Query {
    Pattern pattern;
    std::string replacement;
    std::string shown;
    size_t replaced = 0;
    Match current;
  };
  void askReplace(Session &s, bool regex, bool query) {
    if (!s.editable()) {
      s.say("Buffer is read-only");
      return;
    }
    Prompt prompt;
    prompt.label = std::string(query ? "Query replace" : "Replace") + (regex ? " regexp: " : ": ");
    prompt.history = &replaceHistory_;
    prompt.entered = [this, regex, query](Session &session, std::string sought) {
      if (sought.empty()) {
        return;
      }
      Prompt with;
      with.label = std::string(query ? "Query replace" : "Replace") + (regex ? " regexp " : " ") +
                   sought + " with: ";
      with.entered = [this, regex, query, sought](Session &inner, std::string replacement) {
        auto made = pattern(sought, regex);
        // In a regular expression's replacement, \1 and \& stand for groups and the match.
        std::string format;
        for (size_t at = 0; at < replacement.size(); ++at) {
          if (regex && replacement[at] == '\\' && at + 1 < replacement.size()) {
            char next = replacement[++at];
            format += next == '&'                  ? "$&"
                      : next >= '0' && next <= '9' ? std::string("$") + next
                                                   : std::string(1, next);
          } else if (regex && replacement[at] == '$') {
            format += "$$";
          } else {
            format += replacement[at];
          }
        }
        if (!query) {
          auto from = inner.lineOf(inner.selection.caret);
          auto count = inner.substitute(made, format, from, inner.lines() - 1, true);
          inner.say("Replaced " + std::to_string(count) +
                    (count == 1 ? " occurrence" : " occurrences"));
          return;
        }
        query_ = Query{made, format, sought + " with " + replacement, 0, {}};
        inner.begin();
        queryNext(inner, inner.selection.caret);
      };
      session.ask(std::move(with));
    };
    s.ask(std::move(prompt));
  }
  void queryNext(Session &s, size_t from) {
    auto found = s.find(query_->pattern, from, false, false);
    if (!found) {
      finishQuery(s);
      return;
    }
    query_->current = *found;
    s.select(found->first, found->last);
    s.highlight = query_->pattern;
    s.say("Query replacing " + query_->shown + ": (y, n, !, q, .)");
  }
  void replaceCurrent(Session &s) {
    auto match = query_->current;
    std::string made = query_->replacement;
    if (query_->pattern.regex) {
      // The matched line is searched again for its groups, as a substitution of one match.
      auto line = s.lineOf(match.first);
      auto start = s.lineStart(line);
      auto text = s.text(start, s.lineEnd(line));
      std::regex expression(query_->pattern.text, query_->pattern.ignoreCase
                                                      ? std::regex::ECMAScript | std::regex::icase
                                                      : std::regex::ECMAScript);
      std::smatch found;
      auto begin = text.cbegin() + static_cast<ptrdiff_t>(match.first - start);
      if (std::regex_search(begin, text.cend(), found, expression,
                            match.first > start ? std::regex_constants::match_prev_avail
                                                : std::regex_constants::match_default)) {
        made = found.format(query_->replacement);
      }
    }
    s.replace(match.first, match.last, made);
    s.moveTo(match.first + made.size());
    ++query_->replaced;
  }
  void finishQuery(Session &s) {
    auto count = query_->replaced;
    query_.reset();
    s.end();
    s.highlight = {};
    deactivate(s);
    s.say("Replaced " + std::to_string(count) + (count == 1 ? " occurrence" : " occurrences"));
  }
  bool queryKey(Session &s, const std::string &name) {
    if (name == "y" || name == "SPC" || name == " ") {
      replaceCurrent(s);
      queryNext(s, s.selection.caret);
    } else if (name == "n" || name == "DEL") {
      queryNext(s, query_->current.last > query_->current.first ? query_->current.last
                                                                : s.next(query_->current.last));
    } else if (name == "!") {
      while (query_) {
        replaceCurrent(s);
        queryNext(s, s.selection.caret);
      }
    } else if (name == ".") {
      replaceCurrent(s);
      finishQuery(s);
    } else if (name == "q" || name == "RET" || name == "ESC" || name == "C-g") {
      finishQuery(s);
    } else {
      s.say("Query replacing " + query_->shown + ": y to replace, n to skip, ! for all, q to quit");
    }
    return true;
  }

  // ---- M-x ----

  void askCommand(Session &s) {
    Prompt prompt;
    prompt.label = "M-x ";
    prompt.history = &commands_;
    completing_ = true;
    prompt.canceled = [this](Session &) { completing_ = false; };
    prompt.entered = [this](Session &session, std::string typed) {
      completing_ = false;
      named(session, typed);
    };
    s.ask(std::move(prompt));
  }
  // Tab completes as far as every command matching agrees.
  void complete(Session &s) {
    auto &typed = s.prompt->text;
    std::vector<std::string_view> matching;
    for (const auto *command : kCommands) {
      if (std::string_view(command).starts_with(typed)) {
        matching.push_back(command);
      }
    }
    if (matching.empty()) {
      s.say("[No match]");
      return;
    }
    auto common = matching.front();
    for (auto other : matching) {
      size_t length = 0;
      while (length < common.size() && length < other.size() && common[length] == other[length]) {
        ++length;
      }
      common = common.substr(0, length);
    }
    typed = std::string(common);
    s.prompt->caret = typed.size();
    s.prompt->fresh = false;
    if (matching.size() > 1) {
      std::string listed;
      for (auto other : matching) {
        listed += (listed.empty() ? "" : " ") + std::string(other);
      }
      s.say(listed);
    }
  }
  void named(Session &s, const std::string &name) {
    if (name == "goto-line") {
      askLine(s);
    } else if (name == "replace-string" || name == "replace-regexp") {
      askReplace(s, name == "replace-regexp", false);
    } else if (name == "query-replace" || name == "query-replace-regexp") {
      askReplace(s, name == "query-replace-regexp", true);
    } else if (name == "toggle-truncate-lines") {
      s.options.wrap = !s.options.wrap;
      s.reveal = true;
      s.say(s.options.wrap ? "Truncate long lines disabled" : "Truncate long lines enabled");
    } else if (name == "display-line-numbers-mode") {
      s.options.numbers = !s.options.numbers;
    } else if (name == "whitespace-mode") {
      s.options.whitespace = !s.options.whitespace;
    } else if (name == "indent-tabs-mode") {
      s.options.expandTabs = !s.options.expandTabs;
      s.say(s.options.expandTabs ? "Indent Tabs mode disabled" : "Indent Tabs mode enabled");
    } else if (name == "read-only-mode") {
      s.options.readOnly = !s.options.readOnly;
    } else if (name == "save-buffer") {
      s.request({Request::Kind::Save});
    } else if (name == "write-file") {
      askPath(s, "Write file: ", Request::Kind::SaveAs);
    } else if (name == "find-file") {
      askPath(s, "Find file: ", Request::Kind::Open);
    } else if (name == "revert-buffer") {
      s.request({Request::Kind::Revert, {}, true});
    } else if (name == "kill-emacs" || name == "save-buffers-kill-terminal") {
      s.request({Request::Kind::Close});
    } else if (name == "undo") {
      s.undo();
    } else if (name == "undo-redo") {
      s.redo();
    } else if (name == "upcase-region" || name == "downcase-region") {
      run(s, name, 1, false, false, false, false);
    } else if (name == "sort-lines" || name == "delete-trailing-whitespace") {
      auto first = s.lineOf(s.selection.first()), last = s.lineOf(s.selection.last());
      if (!active_ || s.selection.empty()) {
        first = 0;
        last = s.lines() - 1;
      }
      s.close();
      if (name == "sort-lines") {
        std::vector<std::string> lines;
        for (auto index = first; index <= last; ++index) {
          lines.push_back(s.text(s.lineStart(index), s.lineEnd(index)));
        }
        std::stable_sort(lines.begin(), lines.end());
        std::string joined;
        for (size_t index = 0; index < lines.size(); ++index) {
          joined += lines[index] + (index + 1 < lines.size() ? "\n" : "");
        }
        s.replace(s.lineStart(first), s.lineEnd(last), joined);
      } else {
        for (auto index = first; index <= last; ++index) {
          auto end = s.lineEnd(index), trimmed = end;
          while (trimmed > s.lineStart(index) &&
                 (s.at(trimmed - 1) == ' ' || s.at(trimmed - 1) == '\t')) {
            --trimmed;
          }
          if (trimmed < end) {
            s.replace(trimmed, end, {});
          }
        }
      }
      s.close();
      deactivate(s);
    } else if (!name.empty()) {
      s.say("[No match] " + name);
    }
  }

  struct Yanked {
    size_t first = 0, last = 0, index = 0;
  };

  std::string prefix_;
  bool arguing_ = false;
  std::string digits_;
  long multiplier_ = 4;
  bool active_ = false;
  bool shifted_ = false;
  size_t typed_ = 0;

  std::vector<std::string> ring_;
  bool killed_ = false, killedNow_ = false;
  std::optional<Yanked> yanked_;
  bool lastWasYank_ = false, yankedNow_ = false;
  bool yanking_ = false;
  std::string copied_;
  bool ahead_ = false;

  bool quoting_ = false;
  bool zapping_ = false;
  long zapCount_ = 1;
  int recenter_ = 0;
  bool lastWasRecenter_ = false;

  std::optional<Search> isearch_;
  std::string lastSearch_;
  std::optional<Query> query_;
  bool completing_ = false;
  std::vector<std::string> paths_, replaceHistory_, commands_;
};
} // namespace

std::unique_ptr<Keymap> emacsKeys() { return std::make_unique<Emacs>(); }
} // namespace desktop::ui::editor
