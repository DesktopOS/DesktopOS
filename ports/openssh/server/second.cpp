/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A second terminal in a session
 *   SSH Server
 **********************************************************/
#include "second.h"
#include "../../../services/ssh/settling.h"
#include <algorithm>
#include <base/files.h>
#include <base/process.h>
#include <base/pseudoterminal.h>
#include <base/readiness.h>
#include <base/system/object.h>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <unistd.h>

using Clock = std::chrono::steady_clock;

namespace {
// How often the client's terminal is asked again, and how long it has to answer.
constexpr auto kAskAgain = std::chrono::milliseconds(2500);
constexpr auto kAnswerTime = std::chrono::seconds(10);

// How long typing is dropped once the program shows something, since it was meant for the shell,
// and how long it is where the program shows nothing.
constexpr auto kNoticed = std::chrono::milliseconds(500);
constexpr auto kUnnoticed = std::chrono::seconds(3);

// The most typing kept for a program that is not reading it.
constexpr size_t kTyped = 64 * 1024;

std::string returned() {
  return std::string(desktop::ssh::kReturned) + std::string(desktop::ssh::kQuiet) +
         std::string(desktop::ssh::kRestored);
}

// Descriptors holding a terminal's end, which take the handles whether or not there are any.
int wrapEnds(desktop::PagesetHandle pages, desktop::EventHandle event, int ends[2]) {
  auto wrap = [](desktop::Handle handle, int &descriptor) {
    desktop::ObjectInfo about{};
    return (desktop::base::objectInfo(handle, &about) == desktop::SystemCallError::kSuccess) &&
           !desktop::base::fileOperations()->wrapHandle(handle, about.rights, &descriptor);
  };
  ends[0] = ends[1] = -1;
  auto first = wrap(pages, ends[0]);
  auto other = wrap(event, ends[1]);
  if (first && other) {
    return 0;
  }
  for (int at = 0; at < 2; ++at) {
    if (ends[at] >= 0) {
      close(ends[at]);
    }
  }
  return -1;
}

// The process a descriptor holds.
desktop::base::Process processIn(int descriptor) {
  desktop::Handle handle{};
  desktop::HandleRights rights;
  if (desktop::base::fileOperations()->readHandle(descriptor, &handle, &rights)) {
    return {};
  }
  return desktop::base::Process(desktop::ProcessHandle(static_cast<uint64_t>(handle)));
}
} // namespace

struct second {
  explicit second(std::unique_ptr<desktop::base::Pseudoterminal> made)
      : terminal(std::move(made)) {}

  std::unique_ptr<desktop::base::Pseudoterminal> terminal;

  // Holds the terminal's event, to be waited on beside OpenSSH's descriptors.
  int descriptor = -1;

  second_state state = SECOND_READY;
  std::optional<desktop::ssh::Settling> settling;
  std::random_device random;
  Clock::time_point asked;
  Clock::time_point deadline;

  // When typing starts to reach the program: once settled, and a moment after it shows something.
  std::optional<Clock::time_point> listens;
  bool shown = false;

  // What goes to the client's terminal before the program's output, and typing the program has not
  // had room for.
  std::string say;
  std::string typed;

  void ask() {
    asked = Clock::now();
    say += settling->ask();
  }

  void type() {
    auto taken = terminal->type(typed.data(), typed.size());
    typed.erase(0, taken);
  }
};

second *second_create(unsigned rows, unsigned columns, int settle) {
  auto terminal = desktop::base::Pseudoterminal::create();
  const auto *files = desktop::base::fileOperations();
  if (!terminal || !files || !files->wrapHandle) {
    return nullptr;
  }
  // The size a terminal that says none is taken to have.
  rows = rows ? rows : 24;
  columns = columns ? columns : 80;
  auto made = std::make_unique<second>(std::move(terminal));
  made->terminal->setWindowSize(static_cast<uint16_t>(columns), static_cast<uint16_t>(rows));

  desktop::EventHandle event;
  constexpr desktop::HandleRights kWatched(desktop::base::kReadinessWatchRights);
  if ((desktop::base::handleDuplicate(made->terminal->event().handle(), kWatched, &event) !=
       desktop::SystemCallError::kSuccess) ||
      files->wrapHandle(event, kWatched, &made->descriptor)) {
    return nullptr;
  }

  if (settle) {
    made->settling.emplace(rows, columns, [made = made.get()] { return made->random(); });
    if (!made->settling->possible()) {
      close(made->descriptor);
      return nullptr;
    }
    made->state = SECOND_SETTLING;
    made->deadline = Clock::now() + kAnswerTime;
    made->ask();
  }
  return made.release();
}

void second_free(second *second) {
  second->terminal->hangUp();
  close(second->descriptor);
  delete second;
}

second_state second_now(const second *second) { return second->state; }

int second_ends(second *second, int ends[2]) {
  desktop::PagesetHandle pages;
  desktop::EventHandle event;
  if ((second->state != SECOND_READY) || second->terminal->slave(&pages, &event) ||
      wrapEnds(pages, event, ends)) {
    return -1;
  }
  // Once whoever is given them has closed them, nobody has the terminal.
  second->terminal->releaseSlave();
  second->state = SECOND_OPEN;
  if (second->settling) {
    second->listens = Clock::now() + kUnnoticed;
  }
  return 0;
}

void second_program(second *second, int program) {
  if (auto process = processIn(program); process.valid()) {
    (void)second->terminal->setSession(process.handle());
  }
}

void second_resize(second *second, unsigned rows, unsigned columns) {
  second->terminal->setWindowSize(static_cast<uint16_t>(columns), static_cast<uint16_t>(rows));
}

void second_input(second *second, const void *bytes, size_t count) {
  std::string_view text(static_cast<const char *>(bytes), count);
  if (second->state == SECOND_SETTLING) {
    if (second->settling->hear(text)) {
      second->state = SECOND_READY;
    }
    return;
  }
  if ((second->state != SECOND_OPEN) || (second->listens && (Clock::now() < *second->listens))) {
    return;
  }
  second->listens.reset();
  second->typed.append(text.substr(0, kTyped - std::min(kTyped, second->typed.size())));
  second->type();
}

size_t second_output(second *second, void *into, size_t count) {
  if (second->state == SECOND_SETTLING) {
    auto now = Clock::now();
    if (now >= second->deadline) {
      second->state = SECOND_FAILED;
    } else if (now >= second->asked + kAskAgain) {
      second->ask();
    }
  }
  if (!second->say.empty()) {
    auto taken = std::min(count, second->say.size());
    std::copy_n(second->say.data(), taken, static_cast<char *>(into));
    second->say.erase(0, taken);
    return taken;
  }
  if (second->state != SECOND_OPEN) {
    return 0;
  }
  second->type();
  auto got = second->terminal->read(into, count);
  if (got && !second->shown) {
    second->shown = true;
    if (second->listens) {
      second->listens = std::min(*second->listens, Clock::now() + kNoticed);
    }
  }
  if (!got && second->terminal->ended()) {
    second->state = SECOND_ENDED;
  }
  return got;
}

int second_descriptor(const second *second) { return second->descriptor; }

int second_wait(const second *second, int room) {
  if (room && !second->say.empty()) {
    return 0;
  }
  // What the client sends is taken after the terminals are served, so one that has just settled has
  // still to be handed out.
  if ((second->state == SECOND_READY) || (second->state == SECOND_FAILED)) {
    return 0;
  }
  if (second->state != SECOND_SETTLING) {
    return -1;
  }
  auto until = std::min(second->deadline, second->asked + kAskAgain) - Clock::now();
  return static_cast<int>(
      std::max<int64_t>(std::chrono::ceil<std::chrono::milliseconds>(until).count(), 0));
}

int second_blocked(const second *second) { return !second->typed.empty(); }

const char *second_returned(void) {
  static const std::string text = returned();
  return text.c_str();
}

int terminal_ends(int slave, int ends[2]) {
  desktop::PagesetHandle pages;
  desktop::EventHandle event;
  return desktop::base::fileOperations()->ringEnd(slave, &pages, &event)
             ? -1
             : wrapEnds(pages, event, ends);
}

void terminal_program(int master, int program) {
  if (auto process = processIn(program); process.valid()) {
    (void)desktop::base::fileOperations()->setTerminalSession(master, process.handle());
  }
}
