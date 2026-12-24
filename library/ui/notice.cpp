#include <algorithm>
#include <cmath>
#include <ui/files/browser.h>
#include <ui/files/notice.h>
#include <utility>

// What a window says of the files it copies, moves or deletes. See
// library/ui/files.md#progress-and-errors.
namespace desktop::ui::files {
namespace {
// What making, opening or deleting an entry counts for beside the bytes of one copied.
constexpr double kEntryBytes = 64 * 1024;

// How long a request works before the rate it goes at says anything about the rest.
constexpr auto kSettled = std::chrono::seconds(1);

std::string counted(int64_t count, const char *unit) {
  return "about " + std::to_string(count) + " " + unit + (count == 1 ? "" : "s") + " left";
}

// A time left, as roughly as it is known: to 5 seconds, then to a minute, then to an hour.
std::string remaining(std::chrono::seconds left) {
  auto seconds = std::max<int64_t>(5, (left.count() + 4) / 5 * 5);
  if (seconds < 60) {
    return counted(seconds, "second");
  }
  auto minutes = (seconds + 30) / 60;
  return minutes < 60 ? counted(minutes, "minute") : counted((minutes + 30) / 60, "hour");
}
} // namespace

void Failures::add(std::string failure) {
  if (listed.size() < kMost) {
    listed.push_back(std::move(failure));
  } else {
    ++more;
  }
}
void Failures::add(const Failures &others) {
  for (const auto &failure : others.listed) {
    add(failure);
  }
  more += others.more;
}

float Progress::fraction() const {
  auto weigh = [](uint64_t bytes, uint64_t entries) {
    return static_cast<double>(bytes) + static_cast<double>(entries) * kEntryBytes;
  };
  auto all = weigh(ofBytes, ofEntries);
  return all > 0 ? static_cast<float>(std::min(1.0, weigh(bytes, entries) / all)) : 0.0f;
}

std::optional<std::chrono::seconds> Progress::left() const {
  double done = fraction();
  if (working < kSettled || done <= 0) {
    return std::nullopt;
  }
  auto spent = std::chrono::duration<double>(working).count();
  return std::chrono::seconds(std::llround(std::ceil(spent * (1 - done) / done)));
}

std::string Progress::text(const locale::Locale &locale) const {
  if (!ofEntries) {
    return "Preparing\u2026";
  }
  auto said =
      ofBytes ? formatSize(std::min(bytes, ofBytes), locale) + " of " + formatSize(ofBytes, locale)
              : locale.integer(static_cast<int64_t>(std::min(entries, ofEntries))) + " of " +
                    locale.integer(static_cast<int64_t>(ofEntries)) +
                    (ofEntries == 1 ? " item" : " items");
  if (auto rest = left()) {
    said += ", " + remaining(*rest);
  }
  return said;
}

Element Notice::view(std::string key, const locale::Locale &locale) const {
  std::vector<Element> parts;
  if (doing) {
    auto title = label("title", doing->title);
    title.width = fill();
    parts.push_back(row(
        "doing", {std::move(title), button("cancel", "Cancel", doing->cancel, !doing->canceling)}));
    parts.push_back(meter("progress", doing->title, doing->progress.fraction()));
    parts.push_back(label("detail",
                          doing->canceling ? "Canceling\u2026" : doing->progress.text(locale),
                          LabelStyle::Secondary));
  }
  if (!failures.empty()) {
    if (doing) {
      parts.push_back(etchedLine("divider"));
    }
    std::vector<Element> lines;
    for (size_t i = 0; i < failures.listed.size(); ++i) {
      lines.push_back(paragraph("failure-" + std::to_string(i), failures.listed[i]));
    }
    if (failures.more) {
      lines.push_back(paragraph(
          "more", "And " + locale.integer(static_cast<int64_t>(failures.more)) + " more."));
    }
    // One is as tall as its text. More share a few lines, and scroll.
    std::vector<Element> across;
    if (lines.size() == 1) {
      across.push_back(std::move(lines.front()));
    } else {
      auto shown = static_cast<float>(std::min(lines.size(), kShown));
      across.push_back(scroll("failures", std::move(lines), 0, {.gap = 0}));
      across.back().height = textHeight(18 * shown, shown);
    }
    if (!doing) {
      across.push_back(button("close", "Close", close));
    }
    parts.push_back(row("failed", std::move(across), {.alignTop = true}));
  }
  return notice(std::move(key), std::move(parts));
}

window::Status statusOf(const Notice::Doing &doing) {
  window::Status status;
  status.state = window::StatusState::kWorking;
  status.line = window::statusText(doing.title);
  // To the hundredth the compositor keeps, so progress too small to show is not told.
  if (doing.progress.ofEntries) {
    status.progress = std::floor(doing.progress.fraction() * 100) / 100;
  }
  return status;
}

window::Status statusOf(const std::vector<std::string> &finished, const Failures &failures) {
  window::Status status;
  if (!failures.empty()) {
    status.state = window::StatusState::kFailed;
    auto line = failures.listed.front();
    if (auto others = failures.listed.size() - 1 + failures.more) {
      line += " And " + std::to_string(others) + " more.";
    }
    status.line = window::statusText(line);
  } else if (!finished.empty()) {
    status.state = window::StatusState::kNew;
    auto line = finished.back();
    if (auto others = finished.size() - 1) {
      line += ", and " + std::to_string(others) + " more";
    }
    status.line = window::statusText(line);
  }
  return status;
}
} // namespace desktop::ui::files
