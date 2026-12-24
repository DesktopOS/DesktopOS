#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <locale/locale.h>
#include <optional>
#include <string>
#include <ui/controls.h>
#include <vector>
#include <window/status.h>

// How far copying, moving or deleting files has come and what of it failed, and the notice and the
// status a window shows of both. Nothing here touches a file, so the build machine's tests have it.
// See library/ui/files.md#progress-and-errors.
namespace desktop::ui::files {

// What could not be done, a sentence each. Past the first kMost it only counts them.
struct Failures {
  static constexpr size_t kMost = 100;
  std::vector<std::string> listed;
  size_t more = 0;

  bool empty() const { return listed.empty(); }
  Export void add(std::string failure);
  Export void add(const Failures &others);
};

// How far a request has come. What there is to do is zero until it has been counted.
struct Progress {
  // Bytes copied, of those in the files to copy; none of either for a delete.
  uint64_t bytes = 0, ofBytes = 0;
  // Files, folders and links done, of those there are.
  uint64_t entries = 0, ofEntries = 0;
  // Since the request began, and since what there is to do was counted.
  std::chrono::nanoseconds elapsed{0}, working{0};
  Failures failures;

  // How much is done, from 0 to 1. Each entry counts as some bytes, since a small or empty file
  // takes time too.
  Export float fraction() const;
  // How long the rest takes at the rate so far, or nothing while it is too early to say.
  Export std::optional<std::chrono::seconds> left() const;
  // As a person reads it: "1.2 GB of 3.4 GB, about 2 minutes left", or "12 of 40 items" when there
  // are no bytes to copy.
  Export std::string text(const locale::Locale &locale) const;
};

// What a window says of the files it copies, moves or deletes: how far it has come, with a button
// to cancel it, and what failed, listed until closed.
struct Notice {
  struct Doing {
    std::string title; // "Copying 3 items to Documents"
    Progress progress;
    bool canceling = false; // Canceled, and ending.
    Action cancel;
  };
  std::optional<Doing> doing;
  Failures failures;
  Action close; // Offered while nothing is being done.

  // Failures shown before they scroll.
  static constexpr size_t kShown = 4;

  // The notice, as an element keyed `key` across its window's width (ui::notice). Its buttons are
  // keyed "cancel" and "close".
  Export Element view(std::string key, const locale::Locale &locale) const;
};

// The window's status (services/status.md) while `doing` is under way.
Export window::Status statusOf(const Notice::Doing &doing);

// The window's status once nothing is: that there is something to see for what ended since a person
// last looked, "Copied film.mkv to Media" each, or that some of it failed.
Export window::Status statusOf(const std::vector<std::string> &finished, const Failures &failures);
} // namespace desktop::ui::files
