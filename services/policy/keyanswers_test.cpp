/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Key answer tests
 *   Desktop Policy Service
 **********************************************************/
#include "keyanswers.h"

#include <stdio.h>

namespace {

using desktop::policy::KeyAnswer;
using desktop::policy::KeyAnswers;

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

// An answer is kept for one sandbox and one key, replaced by a later one, and forgotten.
void testAnswers() {
  KeyAnswers answers;
  check(!answers.find("Agent", "ssh:SHA256:a"), "nothing is answered at first");
  answers.answer({"Agent", "ssh:SHA256:a", "github", true, 10});
  answers.answer({"app-Doom", "ssh:SHA256:a", "github", false, 20});
  check(answers.find("Agent", "ssh:SHA256:a") && answers.find("Agent", "ssh:SHA256:a")->allowed,
        "an answer is kept");
  check(!answers.find("Agent", "ssh:SHA256:b") && !answers.find("agent", "ssh:SHA256:a"),
        "an answer is for its own sandbox and key");
  answers.answer({"Agent", "ssh:SHA256:a", "github", false, 30});
  check((answers.all().size() == 2) && !answers.find("Agent", "ssh:SHA256:a")->allowed,
        "a later answer replaces the earlier one");

  KeyAnswers reread;
  check(reread.load(answers.save()) && (reread.all() == answers.all()), "the answers read back");
  check(answers.forget("Agent", "ssh:SHA256:a") && !answers.forget("Agent", "ssh:SHA256:a") &&
            !answers.find("Agent", "ssh:SHA256:a"),
        "an answer is forgotten once");
  check(!reread.load(desktop::settings::Value("nothing")),
        "something that is no answers is refused");
}
} // namespace

int main() {
  testAnswers();
  if (failures) {
    fprintf(stderr, "%d key answer check(s) failed.\n", failures);
    return 1;
  }
  return 0;
}
