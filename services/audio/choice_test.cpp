/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Output choice tests
 *   Desktop Audio Service
 **********************************************************/
#include "choice.h"

#include <cstdio>
#include <vector>

using desktop::audio::Choice;
using Kind = Choice::Kind;

namespace {
int failures = 0;

const Choice::Output kMonitor{"monitor", Kind::kDisplay};
const Choice::Output kSpeakers{"speakers", Kind::kBuiltIn};
const Choice::Output kHeadphones{"headphones", Kind::kBluetooth};
const Choice::Output kSpeaker{"speaker", Kind::kBluetooth};
const Choice::Output kInterface{"interface", Kind::kUsb};
const Choice::Output kHeadset{"headset", Kind::kUsbHeadphones};

void expect(const Choice &choice, const std::vector<Choice::Output> &offered, const char *identity,
            const char *what) {
  auto picked = choice.among(offered);
  if (picked ? offered[*picked].identity != identity : *identity != 0) {
    printf("FAILED: %s: %s\n", what, picked ? offered[*picked].identity.c_str() : "none");
    ++failures;
  }
}
} // namespace

int main() {
  Choice choice;
  expect(choice, {}, "", "nothing offered");
  expect(choice, {kMonitor, kSpeakers}, "speakers", "the machine's own by default");
  expect(choice, {kMonitor}, "monitor", "the first with none of its own");
  expect(choice, {kHeadphones, kSpeakers}, "speakers", "headphones not heard to connect");

  if (!choice.choose(kMonitor)) {
    printf("FAILED: a monitor's choice is saved\n");
    ++failures;
  }
  expect(choice, {kMonitor, kSpeakers}, "monitor", "the one chosen");
  expect(choice, {kSpeakers}, "speakers", "another while it is away");

  choice.appeared("headphones");
  expect(choice, {kMonitor, kSpeakers, kHeadphones}, "headphones", "headphones that connect");
  expect(choice, {kMonitor, kSpeakers}, "monitor", "back to the choice when they go");
  expect(choice, {kMonitor, kSpeakers, kHeadphones}, "headphones", "headphones that come back");
  choice.appeared("speaker");
  expect(choice, {kSpeakers, kHeadphones, kSpeaker}, "speaker", "the latest to connect");
  if (choice.choose(kHeadphones)) {
    printf("FAILED: headphones' choice is not saved\n");
    ++failures;
  }
  expect(choice, {kMonitor, kSpeakers, kHeadphones, kSpeaker}, "headphones", "the other chosen");
  expect(choice, {kMonitor, kSpeakers, kSpeaker}, "monitor", "the saved choice after it goes");

  (void)choice.choose(kSpeakers);
  expect(choice, {kMonitor, kSpeakers, kHeadphones}, "speakers", "chosen over headphones");
  choice.appeared("headphones");
  expect(choice, {kMonitor, kSpeakers, kHeadphones}, "headphones", "until they connect again");

  if (choice.prefer("speakers") || !choice.prefer("monitor")) {
    printf("FAILED: a setting that did not change is not a choice\n");
    ++failures;
  }
  expect(choice, {kMonitor, kSpeakers, kHeadphones}, "monitor", "a choice made in the settings");

  // USB headphones are as Bluetooth ones, and any other USB output waits to be chosen.
  choice.appeared("headset");
  expect(choice, {kMonitor, kSpeakers, kHeadset}, "headset", "USB headphones that connect");
  if (choice.choose(kHeadset) || !choice.choose(kInterface)) {
    printf("FAILED: only the USB output that is not headphones is saved\n");
    ++failures;
  }
  expect(choice, {kSpeakers, kInterface}, "interface", "a USB output chosen");
  expect(Choice(), {kInterface, kSpeakers}, "speakers", "a USB output not chosen");
  if (!failures) {
    printf("audio output choice: all passed\n");
  }
  return failures ? 1 : 0;
}
