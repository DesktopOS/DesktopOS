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
  check(picker.count() == 0 && picker.lines().empty() && picker.choose().empty() &&
            !picker.step(1) && !picker.stepLines(1),
        "with nothing found, nothing is chosen or moved");
  picker.type("  ");
  check(!picker.searching() && picker.count() == picker.table().emoji.size(),
        "spaces alone search for nothing");
  // One used lately comes first of its equals.
  picker.reset();
  auto usual = first(picker, "lol");
  picker.type("lol");
  picker.step(2);
  auto chosen = picker.choose();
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

void chooses() {
  Picker fresh(Table::read(kTable), 13);
  fresh.choose();
  check(!fresh.recentFirst(), "the first one ever used has no heading until the next layout");
  fresh.type("tada");
  check(fresh.recentFirst(), "a search leads back to one that has it");
  fresh.reset();
  check(fresh.recentFirst() && fresh.lines()[0].heading == "Recent", "it has one then");

  Picker picker(Table::read(kTable), 13);
  picker.setTone(2);
  const std::string hand = "\U0001f44b", party = "\U0001f389", fire = "\U0001f525";
  picker.type("waving hand");
  check(picker.choose() == hand + "\U0001f3fc" && picker.choose() == hand + "\U0001f3fc",
        "one is chosen in the tone, as often as it is asked for");
  check(picker.searching() && picker.at(picker.selected()).text == hand,
        "choosing one leaves the search and the selection");
  picker.type("tada");
  check(picker.choose() == party && picker.recent() == std::vector<std::string>{party, hand},
        "what was used is kept without its tone, newest first");
  picker.reset();
  check(picker.lines()[0].heading == "Recent" && picker.at(0).text == party,
        "it opens at the emoji used lately");
  picker.select(1);
  check(picker.choose() == hand + "\U0001f3fc" && picker.at(0).text == party &&
            picker.at(1).text == hand && picker.selected() == 1,
        "choosing one moves none of those shown");
  picker.reset();
  check(picker.at(0).text == hand, "the next time it opens, the last one used is first");
  picker.setRecent({fire, "nothing", fire, hand});
  check(picker.recent() == std::vector<std::string>{fire, hand},
        "what is kept is read once each, without what is no emoji");
}
} // namespace

int main() {
  readsTheTable();
  searches();
  moves();
  chooses();
  if (!failures) {
    std::printf("The emoji picker's checks passed.\n");
  }
  return failures != 0;
}
