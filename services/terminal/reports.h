/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Terminal's window says about the programs in it
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <text/utf8.h>
#include <utility>
#include <window/status.h>

// The status of a Terminal's window, from what the shell and the programs in it write. No screen
// and no clock, so it can be tested on the build machine. See services/terminal.md#status.
namespace desktop::terminal {

// The states of OSC 7501, the first of which only takes a record away.
enum class ReportState : uint8_t { kClear, kIdle, kWorking, kDone, kBlocked, kError };

// What a blocked program waits for.
enum class ReportKind : uint8_t { kOther, kPermission, kQuestion, kSignIn };

// One report of OSC 7501.
struct Report {
  ReportState state = ReportState::kClear;
  // Which of the program's records it is, as names joined by `/`, each beneath the one before.
  // Empty for the one above them all.
  std::string id;
  ReportKind kind = ReportKind::kOther;
  std::optional<unsigned> progress;
  std::string app;
  std::string title;
  std::string message;
};

// What a query for OSC 7501 is answered with.
inline constexpr std::string_view kReportSupport =
    "\33]7501;?:states=idle,working,done,blocked,error:kinds=permission,question,auth\33\\";

namespace reports {

// Decodes standard base64, with its padding or without.
inline std::optional<std::string> fromBase64(std::string_view encoded) {
  for (int padding = 0; padding < 2 && encoded.ends_with('='); ++padding) {
    encoded.remove_suffix(1);
  }
  std::string decoded;
  uint32_t bits = 0;
  unsigned held = 0;
  for (auto c : encoded) {
    auto value = (c >= 'A' && c <= 'Z')   ? c - 'A'
                 : (c >= 'a' && c <= 'z') ? c - 'a' + 26
                 : (c >= '0' && c <= '9') ? c - '0' + 52
                 : c == '+'               ? 62
                 : c == '/'               ? 63
                                          : -1;
    if (value < 0) {
      return std::nullopt;
    }
    bits = (bits << 6) | static_cast<uint32_t>(value);
    held += 6;
    if (held >= 8) {
      held -= 8;
      decoded.push_back(static_cast<char>((bits >> held) & 0xff));
    }
  }
  // A single character left over holds no whole byte.
  if (held == 6) {
    return std::nullopt;
  }
  return decoded;
}

// A name of 1 to 32 letters, digits and `_.+-`, as an app and each part of an id are.
inline bool named(std::string_view text) {
  return !text.empty() && text.size() <= 32 && std::ranges::all_of(text, [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '.' || c == '+' || c == '-';
  });
}

inline bool validId(std::string_view id) {
  if (id.size() > 128) {
    return false;
  }
  for (int depth = 0; depth < 8; ++depth) {
    auto slash = id.find('/');
    if (!named(id.substr(0, slash))) {
      return false;
    }
    if (slash == std::string_view::npos) {
      return true;
    }
    id.remove_prefix(slash + 1);
  }
  return false;
}

inline std::string_view trimmed(std::string_view text) {
  while (text.starts_with(' ')) {
    text.remove_prefix(1);
  }
  while (text.ends_with(' ')) {
    text.remove_suffix(1);
  }
  return text;
}

inline std::optional<unsigned> percentage(std::string_view text) {
  if (text.empty() || text.size() > 3) {
    return std::nullopt;
  }
  unsigned value = 0;
  for (auto c : text) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    value = value * 10 + static_cast<unsigned>(c - '0');
  }
  return value <= 100 ? std::optional(value) : std::nullopt;
}

// Text of at most `most` bytes in at most `encoded` of base64, on one line.
inline std::optional<std::string> textFrom(std::string_view value, size_t encoded, size_t most) {
  if (value.size() > encoded) {
    return std::nullopt;
  }
  auto text = fromBase64(value);
  if (!text || text->size() > most || !desktop::text::valid(*text) || !window::singleLine(*text)) {
    return std::nullopt;
  }
  return text;
}

} // namespace reports

// Reads what follows `7501;`: pairs of a key and a value separated by colons, of which a pair that
// is not understood is skipped, and the last of a key counts. Nothing for a report to ignore: one
// without a known state, with a malformed id, or whose text could not be shown on a line.
inline std::optional<Report> parseReport(std::string_view body) {
  Report report;
  std::optional<ReportState> state;
  while (!body.empty()) {
    auto colon = body.find(':');
    auto pair = body.substr(0, colon);
    body.remove_prefix(colon == std::string_view::npos ? body.size() : colon + 1);
    auto equals = pair.find('=');
    if (equals == std::string_view::npos) {
      continue;
    }
    auto key = reports::trimmed(pair.substr(0, equals));
    auto value = reports::trimmed(pair.substr(equals + 1));
    if (key == "state") {
      state = value == "idle"      ? std::optional(ReportState::kIdle)
              : value == "working" ? std::optional(ReportState::kWorking)
              : value == "done"    ? std::optional(ReportState::kDone)
              : value == "blocked" ? std::optional(ReportState::kBlocked)
              : value == "error"   ? std::optional(ReportState::kError)
              : value == "clear"   ? std::optional(ReportState::kClear)
                                   : std::nullopt;
    } else if (key == "id") {
      if (!reports::validId(value)) {
        return std::nullopt;
      }
      report.id = value;
    } else if (key == "kind") {
      report.kind = value == "permission" ? ReportKind::kPermission
                    : value == "question" ? ReportKind::kQuestion
                    : value == "auth"     ? ReportKind::kSignIn
                                          : ReportKind::kOther;
    } else if (key == "progress") {
      report.progress = reports::percentage(value);
    } else if (key == "app") {
      report.app = reports::named(value) ? value : std::string_view();
    } else if (key == "title" || key == "msg") {
      auto title = key == "title";
      auto text = reports::textFrom(value, title ? 256 : 2732, title ? 192 : 2048);
      if (!text) {
        return std::nullopt;
      }
      (title ? report.title : report.message) = std::move(*text);
    }
  }
  if (!state) {
    return std::nullopt;
  }
  report.state = *state;
  return report;
}

// What to call a typed command: the program it runs, without its directory, past any variables set
// for it, a change of directory before it, and a program such as sudo that runs another. "Command"
// where there is no such name, as for a loop.
inline std::string commandName(std::string_view typed) {
  constexpr std::string_view kSpaces = " \t\r\n";
  constexpr std::string_view kRunners[] = {"command", "env",  "exec", "nice",   "noglob",
                                           "nohup",   "sudo", "time", "builtin"};
  constexpr std::string_view kKeywords[] = {"case",   "for",    "function", "if",
                                            "repeat", "select", "until",    "while"};
  auto next = [&] {
    auto start = typed.find_first_not_of(kSpaces);
    typed.remove_prefix(start == std::string_view::npos ? typed.size() : start);
    auto word = typed.substr(0, typed.find_first_of(kSpaces));
    typed.remove_prefix(word.size());
    return word;
  };
  bool runner = false;
  for (auto word = next(); !word.empty(); word = next()) {
    if (word == "cd") {
      // Past what joins it to the command after it.
      auto joined = typed.find_first_of(";&\n");
      auto after =
          joined == std::string_view::npos ? joined : typed.find_first_not_of(";& \n", joined);
      if (after == std::string_view::npos) {
        return "cd";
      }
      typed.remove_prefix(after);
      continue;
    }
    if (runner && word.starts_with('-')) {
      continue;
    }
    auto equals = word.find('=');
    if (equals != std::string_view::npos && equals &&
        std::ranges::all_of(word.substr(0, equals), [](char c) {
          return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                 c == '_';
        })) {
      continue;
    }
    if (std::ranges::contains(kRunners, word)) {
      runner = true;
      continue;
    }
    if (std::ranges::contains(kKeywords, word)) {
      break;
    }
    // What ends or redirects the command may follow its name without a space.
    auto name = word.substr(0, word.find_first_of(";&|<>()"));
    name = name.substr(name.rfind('/') + 1);
    if (name.empty() || name.find_first_of("{}[]$\"'`\\*?!#") != std::string_view::npos) {
      break;
    }
    return std::string(name);
  }
  return "Command";
}

// What a shell reports for a command ended with Control+C and one stopped with Control+Z.
inline constexpr int kInterrupted = 130;
inline constexpr int kStopped = 148;

// Whether a command failed by its status, which one a person ended or stopped from the keyboard did
// not.
constexpr bool commandFailed(int status) {
  return status != 0 && status != kInterrupted && status != kStopped;
}

// How long a command took, as "2.3s", "42s", "3m 04s" or "1h 02m", or empty for less than a second.
inline std::string durationText(uint64_t milliseconds) {
  auto padded = [](uint64_t value) { return (value < 10 ? "0" : "") + std::to_string(value); };
  auto seconds = milliseconds / 1000, minutes = seconds / 60;
  if (!seconds) {
    return {};
  }
  if (seconds < 10) {
    return std::to_string(seconds) + "." + std::to_string(milliseconds / 100 % 10) + "s";
  }
  if (!minutes) {
    return std::to_string(seconds) + "s";
  }
  return minutes < 60 ? std::to_string(minutes) + "m " + padded(seconds % 60) + "s"
                      : std::to_string(minutes / 60) + "h " + padded(minutes % 60) + "m";
}

// Keeps what the programs in a Terminal have reported and the command its shell is running, and
// gives the window's status for them.
class Reports {
public:
  // How long a command runs before its ending is worth telling, in microseconds.
  static constexpr uint64_t kLongCommand = 10 * 1000 * 1000;

  // The most records kept, past which the one unchanged for longest goes.
  static constexpr size_t kMaximumRecords = 256;

  // An OSC 7501 report, after its number.
  void report(std::string_view body) {
    auto report = parseReport(body);
    if (!report) {
      return;
    }
    // From here on the program speaks for itself, and progress alone would replace what it says.
    speaks_ = true;
    progress_.reset();
    if (report->state == ReportState::kClear) {
      std::erase_if(records_, [&](const auto &entry) {
        return report->id.empty() || entry.first == report->id ||
               (entry.first.starts_with(report->id) && entry.first[report->id.size()] == '/');
      });
      return;
    }
    if (report->state != ReportState::kIdle) {
      endsItself_ = report->state == ReportState::kDone || report->state == ReportState::kError;
    }
    auto id = report->id;
    records_.insert_or_assign(std::move(id), Record{std::move(*report), ++updates_});
    if (records_.size() > kMaximumRecords) {
      records_.erase(std::ranges::min_element(
          records_, {}, [](const auto &entry) { return entry.second.updated; }));
    }
  }

  // An OSC 9;4 report: no progress, some, an error, busy with none to give, and paused, in the
  // order of their numbers, with how far along it is where that is said.
  void progress(unsigned state, std::optional<unsigned> percent) {
    if (speaks_ || state > 4) {
      return;
    }
    if (state == 0) {
      progress_.reset();
    } else if (state == 3) {
      progress_ = Progress{};
    } else if (percent) {
      progress_ = Progress{std::min(*percent, 100U)};
    } else if (!progress_) {
      progress_ = Progress{};
    }
  }

  // The shell began a prompt, so the command before it has ended, and nothing it left unfinished is
  // still going on.
  void prompt() {
    std::erase_if(records_, [](const auto &entry) {
      return entry.second.report.state != ReportState::kDone &&
             entry.second.report.state != ReportState::kError;
    });
    progress_.reset();
    command_.reset();
  }

  // A command began, named by commandName().
  void began(std::string name, uint64_t now) {
    command_ = Command{std::move(name), now};
    ending_.reset();
    progress_.reset();
    endsItself_ = false;
  }

  // And ended, with the status a shell gives it. One that ran for a while is told, unless it told
  // of its own ending, or a person ended or stopped it from the keyboard.
  void finished(std::optional<int> status, uint64_t now) {
    auto command = std::exchange(command_, std::nullopt);
    if (!command || now - command->began < kLongCommand || endsItself_ || status == kInterrupted ||
        status == kStopped) {
      return;
    }
    auto failed = status.value_or(0) != 0;
    ending_ = Ending{failed, failed ? command->name + " failed, status " + std::to_string(*status)
                                    : command->name + " finished"};
    ending_->updated = ++updates_;
  }

  // A person has looked at the window, so nothing that ended is news.
  void seen() {
    ending_.reset();
    std::erase_if(records_, [](const auto &entry) {
      return entry.second.report.state == ReportState::kDone ||
             entry.second.report.state == ReportState::kError;
    });
  }

  // The terminal was reset, which leaves only the command that is running.
  void reset() {
    auto command = std::move(command_);
    *this = Reports();
    command_ = std::move(command);
  }

  // The most urgent of all this, and of those the latest.
  window::Status status() const {
    using window::StatusState;
    window::Status best;
    uint64_t updated = 0;
    size_t depth = 0;
    auto offer = [&](StatusState state, uint64_t when, size_t beneath) {
      // Of what is going on, what the rest are part of says most.
      auto better = state != best.state                                  ? state > best.state
                    : state == StatusState::kWorking && beneath != depth ? beneath < depth
                                                                         : when > updated;
      if (better) {
        best = {};
        best.state = state;
        updated = when;
        depth = beneath;
      }
      return better;
    };
    if (progress_ && offer(StatusState::kWorking, 1, 0)) {
      best.line = window::statusText(command_ ? command_->name : "");
      best.progress = fraction(progress_->percent);
    }
    if (ending_ &&
        offer(ending_->failed ? StatusState::kFailed : StatusState::kNew, ending_->updated, 0)) {
      best.line = window::statusText(ending_->line);
    }
    for (const auto &[id, record] : records_) {
      auto state = stateOf(record.report.state);
      auto beneath = id.empty() ? 0 : 1 + static_cast<size_t>(std::ranges::count(id, '/'));
      if (state == StatusState::kNone || !offer(state, record.updated, beneath)) {
        continue;
      }
      best.line = window::statusText(lineOf(record.report));
      if (state == StatusState::kWorking) {
        best.progress = fraction(record.report.progress);
      }
    }
    return best;
  }

private:
  struct Record {
    Report report;
    uint64_t updated = 0;
  };
  struct Progress {
    std::optional<unsigned> percent;
  };
  struct Command {
    std::string name;
    uint64_t began = 0;
  };
  struct Ending {
    bool failed = false;
    std::string line;
    uint64_t updated = 0;
  };

  static std::optional<float> fraction(std::optional<unsigned> percent) {
    return percent ? std::optional(static_cast<float>(*percent) / 100) : std::nullopt;
  }

  static window::StatusState stateOf(ReportState state) {
    switch (state) {
    case ReportState::kWorking:
      return window::StatusState::kWorking;
    case ReportState::kDone:
      return window::StatusState::kNew;
    case ReportState::kBlocked:
      return window::StatusState::kWaiting;
    case ReportState::kError:
      return window::StatusState::kFailed;
    default:
      return window::StatusState::kNone;
    }
  }

  // The name of the program a record is of: its own, that of the nearest record above it that has
  // one, or the running command's.
  std::string nameOf(const Report &report) const {
    if (!report.app.empty()) {
      return report.app;
    }
    std::string_view id = report.id;
    while (!id.empty()) {
      auto slash = id.rfind('/');
      id = slash == std::string_view::npos ? std::string_view() : id.substr(0, slash);
      if (auto above = records_.find(id);
          above != records_.end() && !above->second.report.app.empty()) {
        return above->second.report.app;
      }
    }
    return command_ ? command_->name : "";
  }

  // What a record says, after its label where it has one, or else what can be said of its program.
  std::string lineOf(const Report &report) const {
    if (!report.message.empty()) {
      return report.title.empty() ? report.message : report.title + ": " + report.message;
    }
    auto name = report.title.empty() ? nameOf(report) : report.title;
    if (name.empty()) {
      return name;
    }
    switch (report.state) {
    case ReportState::kDone:
      return name + " finished";
    case ReportState::kError:
      return name + " failed";
    case ReportState::kBlocked:
      return name + (report.kind == ReportKind::kPermission ? " needs permission"
                     : report.kind == ReportKind::kQuestion ? " has a question"
                     : report.kind == ReportKind::kSignIn   ? " needs you to sign in"
                                                            : " is waiting");
    default:
      return name;
    }
  }

  std::map<std::string, Record, std::less<>> records_;
  uint64_t updates_ = 0;
  // Whether a program has reported with OSC 7501, and whether the last thing said was an ending.
  bool speaks_ = false;
  bool endsItself_ = false;
  std::optional<Progress> progress_;
  std::optional<Command> command_;
  std::optional<Ending> ending_;
};

} // namespace desktop::terminal
