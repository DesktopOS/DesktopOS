/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// The emoji picker's table, search, grid and choices, on the build machine. See emoji.md.
#include "emoji.h"
#include "emoji_table.h"

#include <cstdio>
#include <window/insertion.h>

namespace {
using namespace desktop::shell::emoji;
constexpr size_t kMost = desktop::window::kMaximumInsertion;
int failures = 0;

void check(bool passed, const char *what) {
  if (!passed) {
    std::fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
  }
}

std::string first(Picker &picker, std::string_view typed) {
  picker.type(typed);
  return picker.count() ? std::string(picker.at(0).text) : "";
}

void readsTheTable() {
  auto table = Table::read(kTable);
  check(table.emoji.size() > 1500 && table.groups.size() == 9,
        "the table has its emoji and groups");
  size_t grouped = 0;
  bool insertable = true, toned = true;
  for (const auto &group : table.groups) {
    check(group.first == grouped && group.count > 0, "the groups follow one another");
    grouped += group.count;
  }
  for (const auto &emoji : table.emoji) {
    insertable &= !emoji.name.empty() && desktop::window::insertable(emoji.text);
    for (size_t tone = 0; tone < kTones.size(); ++tone) {
      auto text = emoji.with(tone);
      insertable &= desktop::window::insertable(text);
      toned &= (tone && !emoji.toned.empty()) == (text != emoji.text);
    }
  }
  check(grouped == table.emoji.size(), "every emoji is in a group");
  check(insertable, "every emoji can be inserted");
  check(toned, "a tone changes those that take one, and no others");
  auto wave = table.find("\U0001f44b");
  check(wave && table.emoji[*wave].with(3) == "\U0001f44b\U0001f3fd", "a tone follows its hand");
  auto pointing = table.find("\u261d\ufe0f");
  check(pointing && table.emoji[*pointing].with(1) == "\u261d\U0001f3fb",
        "a tone takes the place of the presentation selector");
}

void searches() {
  Picker picker(Table::read(kTable), 13);
  check(first(picker, "fire") == "\U0001f525", "a whole name comes first");
  check(first(picker, "tada") == "\U0001f389" && first(picker, ":tada:") == "\U0001f389",
        "a word of its own finds an emoji, with colons too");
  check(first(picker, "red heart") == "\u2764\ufe0f" &&
            first(picker, "HEART red") == "\u2764\ufe0f",
        "words match in any order and case");
  check(first(picker, "+1") == "\U0001f44d" && first(picker, "thumbs_up") == "\U0001f44d",
        "+1 and thumbs_up are a thumb up");
  check(first(picker, "cote ivoire") == "\U0001f1e8\U0001f1ee", "a name is found without accents");
  check(first(picker, "japanese here button") == "\U0001f201", "a name is found without quotes");
  picker.type("zzzz");
  check(picker.count() == 0 && picker.lines().empty() && picker.chosen(kMost).empty() &&
            !picker.step(1) && !picker.stepLines(1) && !picker.gather(kMost),
        "with nothing found, nothing is chosen or moved");
  picker.type("  ");
  check(!picker.searching() && picker.count() == picker.table().emoji.size(),
        "spaces alone search for nothing");
  // One used lately comes first of its equals.
  picker.reset();
  auto usual = first(picker, "lol");
  picker.type("lol");
  picker.step(2);
  auto chosen = picker.choose(kMost);
  picker.reset();
  check(chosen != usual && first(picker, "lol") == chosen, "one used lately leads its equals");
}

void moves() {
  // Two groups of five and two, three to a line.
  Picker picker(Table::read("One\na\ta\t\nb\tb\t\nc\tc\t\nd\td\t\ne\te\t\nTwo\nf\tf\t\ng\tg\t\n"),
                3);
  check(picker.lines().size() == 5 && picker.headings() == std::vector<size_t>{0, 3},
        "each group has a heading and its lines");
  auto at = [&] { return picker.at(picker.selected()).text; };
  picker.select(2);
  check(picker.stepLines(1) && at() == "e", "Down takes the end of a shorter line");
  check(picker.stepLines(1) && at() == "g" && !picker.stepLines(1), "Down passes over a heading");
  check(picker.stepLines(-2) && at() == "c", "Up comes back to the column it left");
  check(picker.step(1) && at() == "d" && picker.stepLines(-9) && at() == "a" && !picker.step(-1),
        "Left and Right go along the lines, and Up stops at the first");
  check(picker.headingOf(1) == 0u && picker.headingOf(4) == 1u, "a line is under its heading");
}

void gathers() {
  Picker picker(Table::read(kTable), 13);
  picker.setTone(2);
  picker.type("wave");
  picker.type("waving hand");
  const std::string hand = "\U0001f44b\U0001f3fc", party = "\U0001f389";
  check(picker.chosen(kMost) == hand, "Enter inserts the one selected, in the tone");
  check(picker.gather(kMost) && !picker.searching() && picker.chosen(kMost) == hand,
        "one gathered is inserted once, and leaves the search");
  check(picker.at(picker.selected()).text == "\U0001f44b",
        "one gathered from a search stays selected");
  check(picker.gather(kMost) && picker.chosen(kMost) == hand + hand, "it can be gathered again");
  picker.type("tada");
  check(picker.chosen(kMost) == hand + hand + party, "and the next one selected goes after them");
  check(picker.preview(kMost, 1) == "\u2026" + hand + party &&
            picker.preview(kMost, 2) == hand + hand + party,
        "only the last gathered are shown where there are many");
  picker.type("");
  check(picker.release() && picker.gathering() && picker.release() && !picker.gathering() &&
            !picker.release(),
        "those gathered are let go of from the last");
  picker.type("tada");
  check(!picker.gather(3) && picker.gather(4) && !picker.gather(7),
        "no more is gathered than fits");
  check(picker.choose(kMost) == party &&
            picker.recent() == std::vector<std::string>{"\U0001f389", "\U0001f44b"},
        "what was used is kept without its tone, newest first");
  picker.reset();
  check(!picker.gathering() && picker.lines()[0].heading == "Recent" && picker.at(0).text == party,
        "it opens at the emoji used lately");
  picker.setRecent({"\U0001f525", "nothing", "\U0001f525", "\U0001f44b"});
  check(picker.recent() == std::vector<std::string>{"\U0001f525", "\U0001f44b"},
        "what is kept is read once each, without what is no emoji");
}
} // namespace

int main() {
  readsTheTable();
  searches();
  moves();
  gathers();
  if (!failures) {
    std::printf("The emoji picker's checks passed.\n");
  }
  return failures != 0;
}
