/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HDR from a panel's backlight, checked
 *   Desktop Core Program
 **********************************************************/
#include "brightness.h"
#include "headroom.h"

#include <cstdio>

// How far the backlight rises for an HDR window and how fast, as time and the brightness change,
// and that ordinary colors keep their light at every step of it.
namespace {
using desktop::compositor::PanelHeadroom;
using desktop::compositor::panelTable;
using desktop::display::color::headroomScale;
using desktop::display::color::srgbDecode;
using desktop::display::color::srgbEncode;

int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    printf("%s\n", what);
    ++failures;
  }
}

// The XPS 13's panel, whose backlight at its lowest gives 6/255 of its light.
PanelHeadroom::Panel at(double percent, bool onBattery = false) {
  constexpr double kDimmest = 6 / 255.0;
  auto level = desktop::compositor::brightnessLevel(percent) / 65535.0;
  return {kDimmest + (1 - kDimmest) * level, onBattery, true};
}

// Runs `room` as the Screen does, a picture composed as it asks always on the screen, until it
// needs no more calls or `limit` microseconds pass. Answers the time it took.
uint64_t follow(PanelHeadroom &room, uint64_t &time, const PanelHeadroom::Panel &panel, bool wanted,
                uint64_t limit = 60'000'000) {
  auto began = time;
  while (auto due = room.advance(time, panel, wanted, true)) {
    if (*due - began > limit) {
      break;
    }
    time = *due;
  }
  return time - began;
}

void offers() {
  check("half brightness leaves 3.6 times white", PanelHeadroom::offered(at(50)) == 3.625);
  check("twice at most on battery", PanelHeadroom::offered(at(50, true)) == 2);
  check("a dim panel rises no further than films need",
        PanelHeadroom::offered(at(10)) == PanelHeadroom::kRange.headroom());
  check("none at full brightness", PanelHeadroom::offered(at(100)) == 1);
  check("nor where there is hardly any", PanelHeadroom::offered(at(92)) == 1);
  auto refused = at(50);
  refused.allowed = false;
  check("nor where it is not allowed", PanelHeadroom::offered(refused) == 1);
}

void rises() {
  PanelHeadroom room;
  uint64_t time = 5'000'000;
  check("nothing happens without an HDR window",
        !room.advance(time, at(50), false, true) && !room.extended() && room.now() == 1);

  check("a picture with room is asked for first",
        !room.advance(time, at(50), true, false) && room.extended() && room.now() == 1);
  auto largest = 1.0;
  auto last = room.now();
  auto began = time;
  while (auto due = room.advance(time, at(50), true, true)) {
    largest = std::max(largest, room.now() / last);
    last = room.now();
    time = *due;
  }
  check("then the backlight rises as far as is offered", room.now() == 3.625);
  check("by steps of under two percent", largest < 1.02);
  check("over about a second", time - began > 1'000'000 && time - began < 1'400'000);

  // Another window's video starts just as the last ends.
  (void)room.advance(time, at(50), false, true);
  time += PanelHeadroom::kLinger / 2;
  (void)room.advance(time, at(50), false, true);
  check("it stays up for a while after", room.now() == 3.625);
  check("and if another comes, on", !room.advance(time, at(50), true, true));

  auto took = follow(room, time, at(50), false);
  check("then falls all the way", room.now() == 1 && !room.extended());
  check("after its wait",
        took > PanelHeadroom::kLinger + 1'000'000 && took < PanelHeadroom::kLinger + 1'500'000);
}

void follows() {
  PanelHeadroom room;
  uint64_t time = 1'000'000;
  (void)room.advance(time, at(50), true, false);
  follow(room, time, at(50), true);

  (void)room.advance(++time, at(90), true, true);
  check("a brighter white takes its room at once", room.now() * at(90).light <= 1);
  follow(room, time, at(100), true);
  check("all of it at full brightness", room.now() == 1 && !room.extended());

  (void)room.advance(++time, at(30), true, false);
  follow(room, time, at(30), true);
  check("a dimmer one gives more", room.now() == PanelHeadroom::kRange.headroom());
  auto took = follow(room, time, at(30, true), true);
  check("unplugging brings it down slowly", room.now() == 2 && took > 500'000);

  auto off = at(30);
  off.allowed = false;
  follow(room, time, off, true);
  check("turning it off ends it", room.now() == 1 && !room.extended());
}

// Every color an ordinary window has, composed in ten bits below the range's white, through the
// table and the ten bits the panel is sent: the light it gives as a share of white's at the
// brightness set, encoded again, is what it was to within the two roundings to ten bits, which are
// less than one of an ordinary window's 255 levels.
void keepsOrdinaryColors() {
  auto scale = headroomScale(PanelHeadroom::kRange.headroom());
  for (auto room : {1.0, 1.0083, 1.5, 2.0, 3.625, PanelHeadroom::kRange.headroom()}) {
    auto table = panelTable(room, {1, 1, 1});
    auto worst = 0.0;
    for (int value = 0; value < 256; ++value) {
      auto composed = static_cast<size_t>(std::lround(value / 255.0 / scale * 1023));
      auto sent = std::lround(table[composed] / 65535.0 * 1023) / 1023.0;
      auto shown = srgbEncode(srgbDecode(sent) * room) * 255;
      worst = std::max(worst, std::abs(shown - value));
    }
    if (worst > 0.75) {
      printf("ordinary colors move by up to %.2f at %.3f times white\n", worst, room);
      ++failures;
    }
  }
  auto up = panelTable(2, {1, 1, 1});
  check("black stays black", up[0] == 0);
  auto twice = static_cast<size_t>(std::lround(srgbEncode(2) / scale * 1023));
  check("what is twice as bright as white is the panel's brightest",
        up[twice] > 65300 && up[twice - 20] < 65000);
  check("and what is brighter still is held there", up[1023] == 65535);
}

void warms() {
  auto table = panelTable(1, {1, 0.8, 0.5});
  auto scale = headroomScale(PanelHeadroom::kRange.headroom());
  auto white = static_cast<size_t>(std::lround(1023 / scale));
  auto near = [](uint16_t got, double wanted) { return std::abs(got / 65535.0 - wanted) < 0.003; };
  check("the night light's gains are of the light",
        near(table[white], 1) && near(table[1024 + white], srgbEncode(0.8)) &&
            near(table[2048 + white], srgbEncode(0.5)));

  // A panel measured to respond as the square of what it is sent.
  std::vector<uint16_t> curve;
  for (int point = 0; point < 3 * 1024; ++point) {
    curve.push_back(static_cast<uint16_t>(std::lround(std::sqrt((point % 1024) / 1023.0) * 65535)));
  }
  auto measured = panelTable(2, {1, 1, 1}, curve);
  check("a profile's curve encodes it", near(measured[white], std::sqrt(0.5)));
}
} // namespace

int main() {
  offers();
  rises();
  follows();
  keepsOrdinaryColors();
  warms();
  if (failures) {
    printf("%d check(s) of the panel's headroom failed.\n", failures);
    return 1;
  }
  return 0;
}
