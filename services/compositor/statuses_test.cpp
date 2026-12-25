/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Window status tests
 *   Desktop Core Program
 **********************************************************/
#include "statuses.h"

#include <stdio.h>
#include <string>

namespace {

using desktop::compositor::Statuses;
using desktop::window::Status;
using desktop::window::StatusAction;
using desktop::window::StatusProblem;
using desktop::window::StatusState;

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

Status said(StatusState state, std::string line = {}) {
  Status status;
  status.state = state;
  status.line = std::move(line);
  return status;
}

// Something to see is never shown on the window a person is looking at, and goes once they look.
void testLooking() {
  Statuses statuses;
  check(statuses.set(1, said(StatusState::kNew, "done"), true, false, 10) == StatusState::kNone &&
            !statuses.of(1),
        "a window being looked at has nothing new");
  check(statuses.set(1, said(StatusState::kFailed), true, false, 10) == StatusState::kNone,
        "nor does it fail");
  check(statuses.set(1, said(StatusState::kWorking), true, false, 10) == StatusState::kWorking,
        "work shows wherever the window is");
  check(!statuses.look(1) && statuses.of(1), "looking does not end work");
  check(statuses.set(1, said(StatusState::kWaiting), true, false, 20) == StatusState::kWaiting,
        "waiting shows wherever the window is");
  check(!statuses.look(1) && statuses.of(1), "looking does not answer a question");

  // Finishing in front of a person takes the work's mark away.
  statuses.set(1, said(StatusState::kWorking), true, false, 30);
  statuses.set(1, said(StatusState::kNew, "done"), true, false, 40);
  check(!statuses.of(1), "work finishing while looked at leaves no mark");

  statuses.set(2, said(StatusState::kNew, "done"), false, false, 50);
  check(statuses.of(2) && statuses.look(2) && !statuses.of(2), "looking ends something new");
  check(!statuses.look(2), "once");
}

// A program that may not interrupt waits instead, and the switch takes effect at once.
void testInterrupting() {
  Statuses statuses;
  Status call = said(StatusState::kCritical, "Dana is calling");
  call.kind = desktop::window::StatusKind::kCall;
  call.actions = {{"answer", "Answer"}, {"decline", "Decline"}};
  check(statuses.set(1, call, false, false, 10) == StatusState::kWaiting, "refused, it waits");
  check(statuses.of(1)->shown().actions.empty(), "and has no buttons");
  auto serial = statuses.of(1)->serial;
  check(!statuses.offers(1, serial, "answer") && !statuses.dismiss(1, serial),
        "nor anything to answer");
  auto generation = statuses.generation();
  statuses.permit(1, true);
  check(statuses.of(1)->state() == StatusState::kCritical && statuses.generation() != generation,
        "allowed, it interrupts");
  check(statuses.offers(1, serial, "decline") && !statuses.offers(1, serial, "ignore") &&
            !statuses.offers(1, serial + 1, "decline"),
        "a button is of the status it was given with");
  check(!statuses.look(1), "looking does not answer it");
  check(!statuses.dismiss(1, serial + 1) && statuses.dismiss(1, serial) && !statuses.of(1),
        "dismissing the status shown takes it away");
}

// A status keeps its place while work goes on, and is a new one when what it says changes.
void testSerials() {
  Statuses statuses;
  auto working = said(StatusState::kWorking, "1 of 9");
  working.progress = 0.11f;
  statuses.set(1, working, false, false, 10);
  auto serial = statuses.of(1)->serial;
  auto generation = statuses.generation();
  working.progress = 0.1101f;
  statuses.set(1, working, false, false, 20);
  check(statuses.generation() == generation, "progress under a hundredth changes nothing");
  working.line = "5 of 9";
  working.progress = 0.55f;
  statuses.set(1, working, false, false, 30);
  check(statuses.of(1)->serial == serial && statuses.of(1)->since == 10 &&
            statuses.generation() != generation,
        "work going on is the same status");
  check(statuses.markOf(1).sixteenths == 9, "its mark shows sixteenths");

  statuses.set(1, said(StatusState::kNew, "Dana"), false, false, 40);
  check(statuses.of(1)->serial != serial && statuses.of(1)->since == 40, "ending is another");
  serial = statuses.of(1)->serial;
  statuses.set(1, said(StatusState::kNew, "Dana"), false, false, 50);
  check(statuses.of(1)->serial == serial && statuses.of(1)->since == 40,
        "saying the same again changes nothing");
  statuses.set(1, said(StatusState::kNew, "Dana and 1 other"), false, false, 60);
  check(statuses.of(1)->serial != serial && statuses.of(1)->since == 60,
        "a line that changed is newer");
  statuses.set(1, said(StatusState::kNone), false, false, 70);
  check(statuses.all().empty(), "none takes it away");
}

// What the desktop asks shows in place of what the program says, which shows again once it is
// answered.
void testAsking() {
  Statuses statuses;
  statuses.set(1, said(StatusState::kWorking, "Reading"), false, false, 10);
  statuses.ask(1, "Change 2 settings?", 20);
  check(statuses.asking(1) && statuses.of(1)->state() == StatusState::kWaiting &&
            statuses.of(1)->asked.line == "Change 2 settings?" && statuses.of(1)->since == 20,
        "a question shows in place of work");
  auto serial = statuses.of(1)->serial;
  auto generation = statuses.generation();
  statuses.ask(1, "Change 2 settings?", 30);
  check(statuses.generation() == generation, "asking the same again changes nothing");
  check(statuses.set(1, said(StatusState::kNew, "Read"), false, false, 40) == StatusState::kNew &&
            statuses.of(1)->serial == serial && !statuses.look(1),
        "what the program says meanwhile does not take the question away");
  statuses.answered(1);
  check(!statuses.asking(1) && statuses.of(1)->state() == StatusState::kNew &&
            statuses.of(1)->asked.line == "Read",
        "answered, what the program said last shows");

  statuses.ask(1, "Change a setting?", 50);
  statuses.set(1, said(StatusState::kNone), false, false, 60);
  check(statuses.of(1)->asked.line == "Change a setting?", "a program with nothing to say");
  statuses.answered(1);
  check(statuses.all().empty(), "has nothing once it is answered");
  statuses.ask(2, "Change a setting?", 70);
  statuses.forget(2);
  check(!statuses.asking(2) && statuses.all().empty(), "a question ends with its window");
}

// What a status may hold.
void testRules() {
  using desktop::window::problemOf;
  using desktop::window::statusText;
  Status status = said(StatusState::kWaiting, std::string(160, 'a'));
  check(problemOf(status) == StatusProblem::kNone, "the longest line");
  status.line += 'a';
  check(problemOf(status) == StatusProblem::kInvalid, "a line too long");
  check(problemOf(said(StatusState::kNew, "a\nb")) == StatusProblem::kInvalid, "two lines");
  check(problemOf(said(StatusState::kNew, "\xff")) == StatusProblem::kNotText, "not text");
  status = said(StatusState::kCritical);
  status.actions = {{"answer", "Answer"}, {"answer", "Again"}};
  check(problemOf(status) == StatusProblem::kInvalid, "a button named twice");
  status.actions = {{"a", "A"}, {"b", "B"}, {"c", "C"}, {"d", "D"}};
  check(problemOf(status) == StatusProblem::kInvalid, "too many buttons");
  status.actions = {{"Answer", "Answer"}};
  check(problemOf(status) == StatusProblem::kInvalid, "a button's id in capitals");
  status.actions.clear();
  status.progress = 1.5f;
  check(problemOf(status) == StatusProblem::kInvalid, "past done");

  check(statusText("  ninja\n\tfinished  ") == "ninja finished", "spaces and lines are joined");
  check(statusText("abcdefgh", 8) == "abcdefgh", "text that just fits is whole");
  check(statusText("a\u202eb\u2066c\u200bd") == "abcd", "text cannot turn itself around");
  check(statusText("abcdefghi", 8) == "abcde\u2026", "text too long is cut");
  check(statusText("ab\xc3\xa9\xc3\xa9\xc3\xa9", 7) == "ab\xc3\xa9\u2026", "between characters");
}

} // namespace

int main() {
  testLooking();
  testInterrupting();
  testSerials();
  testAsking();
  testRules();
  if (failures) {
    fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  return 0;
}
