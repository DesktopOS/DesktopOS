/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Terminal's window says about the programs in it: checks
 *   Desktop Core Program
 **********************************************************/
#include "reports.h"
#include <cstdio>

namespace {
using desktop::terminal::commandName;
using desktop::terminal::parseReport;
using desktop::terminal::ReportKind;
using desktop::terminal::Reports;
using desktop::terminal::ReportState;
using State = desktop::window::StatusState;

int failures = 0;

void check(bool passed, const char *what) {
  if (!passed) {
    std::fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
  }
}

bool says(const Reports &reports, State state, std::string_view line,
          std::optional<float> progress = std::nullopt) {
  auto status = reports.status();
  auto same = status.state == state && status.line == line && status.progress == progress &&
              desktop::window::problemOf(status) == desktop::window::StatusProblem::kNone;
  if (!same) {
    std::fprintf(stderr, "  state %d, \"%s\"\n", static_cast<int>(status.state),
                 status.line.c_str());
  }
  return same;
}

constexpr uint64_t kSecond = 1000 * 1000;

void parsing() {
  // From the specification's own examples.
  auto report = parseReport("state=blocked:kind=permission:app=terraform:"
                            "msg=QXBwbHkgMyB0byBhZGQsIDEgdG8gY2hhbmdlLCAwIHRvIGRlc3Ryb3k/");
  check(report && report->state == ReportState::kBlocked && report->app == "terraform" &&
            report->kind == ReportKind::kPermission && report->id.empty() &&
            report->message == "Apply 3 to add, 1 to change, 0 to destroy?",
        "a report's keys are read");
  report =
      parseReport("state=working:id=us-east:title=VVMgRWFzdA==:progress=40:msg=UHVzaGluZyBpbWFnZQ");
  check(report && report->id == "us-east" && report->title == "US East" &&
            report->progress == 40u && report->message == "Pushing image",
        "base64 is read with its padding and without");
  report = parseReport(" state = idle : nonsense : color=red : progress=101 : state=done ");
  check(report && report->state == ReportState::kDone && !report->progress,
        "the last of a key counts, and what is not understood is skipped");
  for (const auto *body :
       {"", "id=a", "state=resting", "state=done:id=", "state=done:id=a//b", "state=done:id=a b",
        "state=done:id=a/b/c/d/e/f/g/h/i", "state=done:msg=A", "state=done:msg=!!!!",
        // A line break, and a byte that is not UTF-8.
        "state=done:msg=YQpi", "state=done:title=/w=="}) {
    check(!parseReport(body), body);
  }
  check(parseReport("state=done:id=a/b/c/d/e/f/g/h").has_value(), "an id is eight deep at most");
}

void names() {
  struct Case {
    const char *typed;
    const char *name;
  };
  for (const auto &[typed, name] : {
           Case{"ninja -C build/x86_64\n", "ninja"},
           Case{"  ./tools/run.py test", "run.py"},
           Case{"CC=clang DEBUG=1 make -j8", "make"},
           Case{"cd build && ninja", "ninja"},
           Case{"cd build; ./test", "test"},
           Case{"cd /tmp", "cd"},
           Case{"sudo -E apt upgrade", "apt"},
           Case{"time nice ninja", "ninja"},
           Case{"make|tee log", "make"},
           Case{"for file in *; do sleep 1; done", "Command"},
           Case{"(sleep 20)", "Command"},
           Case{"$EDITOR", "Command"},
           Case{"", "Command"},
       }) {
    check(commandName(typed) == name, typed);
  }
}

void durations() {
  using desktop::terminal::durationText;
  struct Case {
    uint64_t milliseconds;
    const char *text;
  };
  for (auto [milliseconds, text] : {
           Case{999, ""},
           Case{1000, "1.0s"},
           Case{2399, "2.3s"},
           Case{42'900, "42s"},
           Case{184'000, "3m 04s"},
           Case{3'720'000, "1h 02m"},
           Case{100'000'000, "27h 46m"},
       }) {
    check(durationText(milliseconds) == text, text);
  }
}

void endings() {
  Reports reports;
  check(says(reports, State::kNone, ""), "a Terminal says nothing to begin with");
  reports.began("ninja", 0);
  check(says(reports, State::kNone, ""), "a running command is not by itself working");
  reports.finished(0, 9 * kSecond);
  reports.prompt();
  check(says(reports, State::kNone, ""), "a short command's ending is not told");

  reports.began("ninja", 0);
  reports.finished(0, 10 * kSecond);
  reports.prompt();
  check(says(reports, State::kNew, "ninja finished"), "a long one's is");
  reports.seen();
  check(says(reports, State::kNone, ""), "until the window is looked at");

  reports.began("ninja", 0);
  reports.finished(1, 10 * kSecond);
  check(says(reports, State::kFailed, "ninja failed, status 1"), "and how it failed");
  reports.began("ls", 11 * kSecond);
  check(says(reports, State::kNone, ""), "or the next command begins");

  for (int status : {130, 148}) {
    reports.began("sleep", 0);
    reports.finished(status, 20 * kSecond);
    check(says(reports, State::kNone, ""), "one ended or stopped from the keyboard is not told");
  }
  reports.finished(1, 40 * kSecond);
  check(says(reports, State::kNone, ""), "an ending without a beginning is ignored");
}

void records() {
  Reports reports;
  reports.began("deploy", 0);
  reports.report("state=working:app=deploy:msg=RGVwbG95aW5nIHYyLjQuMQ==");
  reports.report(
      "state=working:id=us-east:title=VVMgRWFzdA==:progress=40:msg=UHVzaGluZyBpbWFnZQ==");
  check(says(reports, State::kWorking, "Deploying v2.4.1"), "work is told by what it is part of");
  reports.report("state=blocked:kind=permission:id=eu-west");
  check(says(reports, State::kWaiting, "deploy needs permission"),
        "the most urgent record is shown, named by the one above it");
  reports.report("state=error:id=us-east:title=VVMgRWFzdA==");
  reports.report("state=clear:id=eu-west");
  check(says(reports, State::kFailed, "US East failed"), "clearing one record shows the next");
  reports.seen();
  check(says(reports, State::kWorking, "Deploying v2.4.1"), "looking leaves the work going on");
  reports.report("state=done:app=deploy:msg=RGVwbG95ZWQgdG8gMyByZWdpb25z");
  reports.finished(1, 60 * kSecond);
  reports.prompt();
  check(says(reports, State::kNew, "Deployed to 3 regions"),
        "a program's own ending stands in place of the shell's");

  // One that dies while it says it works did not tell of its ending.
  reports.seen();
  reports.began("agent", 0);
  reports.report("state=done:app=agent");
  reports.report("state=working:app=agent");
  reports.finished(139, 60 * kSecond);
  reports.prompt();
  check(says(reports, State::kFailed, "agent failed, status 139"),
        "a crash is the shell's to tell");

  reports.report("state=working:id=a/b");
  reports.report("state=blocked:id=ab");
  reports.report("state=clear:id=a");
  check(reports.status().state == State::kWaiting, "clearing takes only what is beneath");
  reports.report("state=clear");
  reports.seen();
  check(says(reports, State::kNone, ""), "and with no id, everything");

  // The one updated longest ago goes.
  for (size_t index = 0; index <= Reports::kMaximumRecords; ++index) {
    reports.report((index ? "state=working:id=r" : "state=blocked:id=r") + std::to_string(index));
  }
  check(reports.status().state == State::kWorking, "the records kept are bounded");
  reports.reset();
  check(says(reports, State::kNone, ""), "a reset forgets them");
}

void progress() {
  Reports reports;
  reports.began("curl", 0);
  reports.progress(1, 25);
  check(says(reports, State::kWorking, "curl", 0.25f), "progress alone is work");
  reports.progress(4, std::nullopt);
  check(says(reports, State::kWorking, "curl", 0.25f), "a pause keeps how far it got");
  reports.progress(3, 0);
  check(says(reports, State::kWorking, "curl"), "work need not say how far along it is");
  reports.progress(0, 0);
  check(says(reports, State::kNone, ""), "and ends when it says so");
  reports.progress(1, 90);
  reports.prompt();
  check(says(reports, State::kNone, ""), "or when a prompt begins");
  reports.report("state=idle");
  reports.progress(1, 50);
  check(says(reports, State::kNone, ""), "a program that reports its state speaks for itself");
}
} // namespace

int main() {
  parsing();
  names();
  durations();
  endings();
  records();
  progress();
  if (!failures) {
    std::puts("Terminal reports: passed");
  }
  return failures ? 1 : 0;
}
