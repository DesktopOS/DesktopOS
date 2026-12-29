/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the emoji picker offers and inserts
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The picker's emoji, their search, the grid they are laid out in and what a person has chosen from
// it. Pure policy, tested on the build machine (`emoji picker`). See emoji.md.
namespace desktop::shell::emoji {

// The skin tones, lightest first, after none, which leaves an emoji its own color.
inline constexpr std::array<std::string_view, 6> kTones = {
    "", "\U0001f3fb", "\U0001f3fc", "\U0001f3fd", "\U0001f3fe", "\U0001f3ff"};

// One emoji, its strings those of the table it was read from.
struct Emoji {
  std::string_view text;
  std::string_view name;
  // The words it is found by besides its name's.
  std::vector<std::string_view> words;
  // Its text with a ~ wherever a skin tone goes, or empty for one that takes none.
  std::string_view toned;

  // As it is inserted with `tone`, an index of kTones.
  std::string with(size_t tone) const {
    if (toned.empty() || tone == 0 || tone >= kTones.size()) {
      return std::string(text);
    }
    std::string made;
    for (auto byte : toned) {
      if (byte == '~') {
        made += kTones[tone];
      } else {
        made += byte;
      }
    }
    return made;
  }
};

// A run of the emoji under one heading.
struct Group {
  std::string_view name;
  size_t first = 0;
  size_t count = 0;
};

// The table tools/emoji-table.py writes, read: its lines are tab-separated fields, and one without
// a tab names the group of those after it.
struct Table {
  std::vector<Emoji> emoji;
  std::vector<Group> groups;

  static Table read(std::string_view lines) {
    Table table;
    auto take = [](std::string_view &from, char until) {
      auto end = from.find(until);
      auto taken = from.substr(0, end);
      from = end == std::string_view::npos ? std::string_view() : from.substr(end + 1);
      return taken;
    };
    while (!lines.empty()) {
      auto line = take(lines, '\n');
      if (line.find('\t') == std::string_view::npos) {
        table.groups.push_back({line, table.emoji.size(), 0});
        continue;
      }
      Emoji emoji;
      emoji.text = take(line, '\t');
      emoji.name = take(line, '\t');
      for (auto words = take(line, '\t'); !words.empty();) {
        emoji.words.push_back(take(words, '|'));
      }
      emoji.toned = line;
      table.emoji.push_back(std::move(emoji));
      if (!table.groups.empty()) {
        ++table.groups.back().count;
      }
    }
    return table;
  }

  // The emoji whose text is `text`, with no tone, or none.
  std::optional<size_t> find(std::string_view text) const {
    auto found = std::ranges::find(emoji, text, &Emoji::text);
    return found == emoji.end() ? std::nullopt
                                : std::optional(static_cast<size_t>(found - emoji.begin()));
  }
};

// The words of what is typed or of a name, in lower case. A hyphen, an underscore or a colon
// divides words, so ":thumbs_up:" finds what "thumbs up" does, as do the quotation marks and
// apostrophes of names; a plus does not, since "+1" is a word.
inline std::vector<std::string> wordsOf(std::string_view text) {
  std::vector<std::string> words;
  bool inside = false;
  for (size_t at = 0; at < text.size(); ++at) {
    // The curly quotation marks, U+2018 to U+201F, are these two bytes and one more.
    auto quote = text.substr(at).starts_with("\xe2\x80") && at + 2 < text.size() &&
                 text[at + 2] >= '\x98' && text[at + 2] <= '\x9f';
    if (quote || std::string_view(" \t-_:,.()'").find(text[at]) != std::string_view::npos) {
      inside = false;
      at += quote ? 2 : 0;
      continue;
    }
    if (!inside) {
      words.emplace_back();
      inside = true;
    }
    auto byte = text[at];
    words.back() += (byte >= 'A' && byte <= 'Z') ? static_cast<char>(byte - 'A' + 'a') : byte;
  }
  return words;
}

// How well `emoji` matches every one of the words typed, best first, or none if one matches
// nothing: 0 where they are its whole name, then by the worst matched of them: 1 where that is a
// word of its name, 2 another word it is found by, 3 the start of one of its name's, and 4 of
// another.
inline std::optional<int> match(const Emoji &emoji, const std::vector<std::string> &typed) {
  auto name = wordsOf(emoji.name);
  if (name == typed) {
    return 0;
  }
  std::vector<std::string> others;
  for (auto word : emoji.words) {
    std::ranges::move(wordsOf(word), std::back_inserter(others));
  }
  int worst = 0;
  for (const auto &word : typed) {
    auto starts = [&](const std::string &with) { return with.starts_with(word); };
    int best = std::ranges::contains(name, word)     ? 1
               : std::ranges::contains(others, word) ? 2
               : std::ranges::any_of(name, starts)   ? 3
               : std::ranges::any_of(others, starts) ? 4
                                                     : 5;
    if (best == 5) {
      return std::nullopt;
    }
    worst = std::max(worst, best);
  }
  return worst;
}

// One line of the picker's grid: a heading, or a run of the emoji shown.
struct Line {
  std::string_view heading;
  size_t first = 0;
  size_t count = 0;
};

// The picker: the emoji shown, recently used ones and then every group, or what matches what is
// typed; the one selected; and those gathered to be inserted together.
class Picker {
public:
  // How many emoji used lately are kept, which fill `kRecentLines` lines.
  static constexpr size_t kRecentLines = 2;

  Picker(Table table, size_t columns) : table_(std::move(table)), columns_(columns) { lay(); }

  const Table &table() const { return table_; }
  size_t columns() const { return columns_; }

  // As the picker opens: everything shown from the top, with nothing typed or gathered.
  void reset() {
    typed_.clear();
    gathered_.clear();
    counted_ = true;
    lay();
  }

  // What is typed, which shows only what matches it, best first. Whether it changed.
  bool type(std::string_view typed) {
    if (typed == typed_) {
      return false;
    }
    typed_ = typed;
    counted_ = true;
    lay();
    return true;
  }
  bool searching() const { return searching_; }

  const std::vector<Line> &lines() const { return lines_; }

  // The emoji at a place in the grid, which counts the emoji shown and no headings, as Line does.
  const Emoji &at(size_t place) const { return table_.emoji[shown_[place]]; }
  size_t count() const { return shown_.size(); }

  // The place selected; count() is zero where nothing is.
  size_t selected() const { return selected_; }
  void select(size_t place) {
    if (place < shown_.size()) {
      selected_ = place;
      column_ = place - lines_[lineOf(place)].first;
      counted_ = true;
    }
  }

  // Moves the selection `by` emoji, or `by` lines, keeping to its column where a line is long
  // enough, and stops at either end. Whether it moved.
  bool step(int by) {
    auto to = static_cast<int64_t>(selected_) + by;
    if (to < 0 || to >= static_cast<int64_t>(shown_.size())) {
      return false;
    }
    select(static_cast<size_t>(to));
    return true;
  }
  bool stepLines(int by) {
    if (shown_.empty()) {
      return false;
    }
    auto line = static_cast<int64_t>(lineOf(selected_));
    auto last = line;
    for (auto left = std::abs(by); left > 0;) {
      line += by < 0 ? -1 : 1;
      if (line < 0 || line >= static_cast<int64_t>(lines_.size())) {
        break;
      }
      if (lines_[static_cast<size_t>(line)].count) {
        last = line;
        --left;
      }
    }
    const auto &to = lines_[static_cast<size_t>(last)];
    auto place = to.first + std::min(column_, to.count - 1);
    if (place == selected_) {
      return false;
    }
    selected_ = place;
    counted_ = true;
    return true;
  }

  // The line a place is on.
  size_t lineOf(size_t place) const {
    for (size_t index = 0; index < lines_.size(); ++index) {
      const auto &line = lines_[index];
      if (place >= line.first && place < line.first + line.count) {
        return index;
      }
    }
    return 0;
  }

  // Where each heading's line is, in order, none while searching: first the recent emoji's, if
  // there are any, and then each group's.
  const std::vector<size_t> &headings() const { return headings_; }
  // The heading a line is under, or none while searching.
  std::optional<size_t> headingOf(size_t line) const {
    std::optional<size_t> found;
    for (size_t index = 0; index < headings_.size() && headings_[index] <= line; ++index) {
      found = index;
    }
    return found;
  }

  // The skin tone emoji are shown and inserted in, an index of kTones.
  size_t tone() const { return tone_; }
  void setTone(size_t tone) { tone_ = tone < kTones.size() ? tone : 0; }

  // Keeps the selected emoji to be inserted with what is chosen next, and shows everything again if
  // something was typed. False with nothing selected, or no room for it in `most` bytes.
  bool gather(size_t most) {
    if (shown_.empty()) {
      return false;
    }
    auto text = at(selected_).with(tone_);
    if (joined().size() + text.size() > most) {
      return false;
    }
    gathered_.push_back(std::move(text));
    use(shown_[selected_]);
    if (!typed_.empty()) {
      typed_.clear();
      lay();
    }
    counted_ = false;
    return true;
  }

  // Lets go of the last one gathered. False with none.
  bool release() {
    if (gathered_.empty()) {
      return false;
    }
    gathered_.pop_back();
    counted_ = true;
    return true;
  }
  bool gathering() const { return !gathered_.empty(); }

  // What would be inserted now: those gathered and the one selected, unless that was the last one
  // gathered and nothing has been selected since.
  std::string chosen(size_t most) const {
    auto text = joined();
    if (counted_ && !shown_.empty()) {
      auto last = at(selected_).with(tone_);
      if (text.size() + last.size() <= most) {
        text += last;
      }
    }
    return text;
  }

  // The same as it is shown, only the last `most` gathered after an ellipsis where there are more.
  std::string preview(size_t bytes, size_t most) const {
    std::string text = gathered_.size() > most ? "\u2026" : "";
    for (auto index = gathered_.size() - std::min(gathered_.size(), most); index < gathered_.size();
         ++index) {
      text += gathered_[index];
    }
    return text + chosen(bytes).substr(joined().size());
  }

  // The same, as it is inserted, which makes the one selected the most recently used.
  std::string choose(size_t most) {
    auto text = chosen(most);
    if (counted_ && !shown_.empty()) {
      use(shown_[selected_]);
    }
    return text;
  }

  // The emoji used lately, newest first, with no tone, as they are kept between runs.
  std::vector<std::string> recent() const {
    std::vector<std::string> texts;
    for (auto index : recent_) {
      texts.emplace_back(table_.emoji[index].text);
    }
    return texts;
  }
  void setRecent(const std::vector<std::string> &texts) {
    recent_.clear();
    for (const auto &text : texts) {
      if (auto index = table_.find(text);
          index && !std::ranges::contains(recent_, *index) && recent_.size() < mostRecent()) {
        recent_.push_back(*index);
      }
    }
    lay();
  }

private:
  size_t mostRecent() const { return kRecentLines * columns_; }

  void use(size_t index) {
    std::erase(recent_, index);
    recent_.insert(recent_.begin(), index);
    recent_.resize(std::min(recent_.size(), mostRecent()));
  }

  std::string joined() const {
    std::string text;
    for (const auto &each : gathered_) {
      text += each;
    }
    return text;
  }

  // Lays the grid out again for what is typed, the first emoji selected.
  void lay() {
    shown_.clear();
    lines_.clear();
    headings_.clear();
    selected_ = column_ = 0;
    auto typed = wordsOf(typed_);
    searching_ = !typed.empty();
    if (searching_) {
      // Best first, and among equals those used lately, then the table's order.
      struct Found {
        int tier;
        size_t used;
        size_t index;
        auto operator<=>(const Found &) const = default;
      };
      std::vector<Found> found;
      for (size_t index = 0; index < table_.emoji.size(); ++index) {
        if (auto tier = match(table_.emoji[index], typed)) {
          auto used = std::ranges::find(recent_, index) - recent_.begin();
          found.push_back({*tier, static_cast<size_t>(used), index});
        }
      }
      std::ranges::sort(found);
      for (const auto &each : found) {
        shown_.push_back(each.index);
      }
      wrap(0);
      return;
    }
    auto section = [this](std::string_view name, auto &&fill) {
      auto first = shown_.size();
      headings_.push_back(lines_.size());
      lines_.push_back({name, first, 0});
      fill();
      wrap(first);
    };
    if (!recent_.empty()) {
      section("Recent", [this] { shown_.insert(shown_.end(), recent_.begin(), recent_.end()); });
    }
    for (const auto &group : table_.groups) {
      section(group.name, [&] {
        for (size_t index = 0; index < group.count; ++index) {
          shown_.push_back(group.first + index);
        }
      });
    }
  }

  // Lines for the emoji shown from `first` on.
  void wrap(size_t first) {
    for (; first < shown_.size(); first += columns_) {
      lines_.push_back({{}, first, std::min(columns_, shown_.size() - first)});
    }
  }

  Table table_;
  size_t columns_;
  std::string typed_;
  bool searching_ = false;
  // The emoji shown, by index in the table.
  std::vector<size_t> shown_;
  std::vector<Line> lines_;
  std::vector<size_t> headings_;
  size_t selected_ = 0;
  // The column Up and Down keep to.
  size_t column_ = 0;
  size_t tone_ = 0;
  std::vector<size_t> recent_;
  std::vector<std::string> gathered_;
  // Whether the one selected is inserted with those gathered: not once it has been gathered itself.
  bool counted_ = true;
};

} // namespace desktop::shell::emoji
