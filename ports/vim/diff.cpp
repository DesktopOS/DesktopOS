/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Comparing files by line for Vim
 *   Vim port
 **********************************************************/
#include "xdiff/xdiff.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Vim's internal diff. Each line becomes a number, equal for lines the caller counts as equal, and
// the comparison is Myers's "An O(ND) Difference Algorithm and Its Variations", in the form that
// divides at the middle of the shortest edit and so keeps only two rows. What it finds is then
// moved to where a reader would put it, since an inserted line equal to its neighbor can be shown
// in more than one place.
namespace desktop {
namespace {

// How many edits to look through for the middle of a region before dividing it at the best place
// found. Two large files with little in common would otherwise take time in the square of their
// differences. XDF_NEED_MINIMAL looks through them all.
constexpr int kEditLimit = 2048;

// How many of the places a change could be shown in are considered, and how many blank lines are
// passed over to find the text after one.
constexpr int kPlacesConsidered = 100;
constexpr size_t kBlankLinesPassed = 20;

bool isSpace(char character) {
  return (character == ' ') || (character == '\t') || (character == '\n') || (character == '\r') ||
         (character == '\v') || (character == '\f');
}

struct Side {
  std::vector<std::string_view> lines; // each with its newline, which the last may lack
  std::vector<uint32_t> numbers;       // one for each line, equal where the lines are
  std::vector<char> changed;           // whether the other side lacks the line
};

struct Hunk {
  int oldStart, oldEnd;
  int newStart, newEnd;
};

// The text two lines must share to be equal.
std::string comparable(std::string_view line, unsigned long flags) {
  if (!(flags &
        (XDF_IGNORE_WHITESPACE | XDF_IGNORE_WHITESPACE_CHANGE | XDF_IGNORE_WHITESPACE_AT_EOL))) {
    return std::string(line);
  }
  while (!line.empty() && isSpace(line.back())) {
    line.remove_suffix(1);
  }
  if (!(flags & (XDF_IGNORE_WHITESPACE | XDF_IGNORE_WHITESPACE_CHANGE))) {
    return std::string(line);
  }

  std::string text;
  text.reserve(line.size());
  bool spaced = false;
  for (auto character : line) {
    if (isSpace(character)) {
      spaced = true;
      continue;
    }
    if (spaced && !(flags & XDF_IGNORE_WHITESPACE)) {
      text += ' ';
    }
    spaced = false;
    text += character;
  }
  return text;
}

Side read(const mmfile_t &file, unsigned long flags,
          std::unordered_map<std::string, uint32_t> &numbers) {
  Side side;
  std::string_view rest(file.ptr, file.ptr ? static_cast<size_t>(file.size) : 0);
  while (!rest.empty()) {
    auto end = rest.find('\n');
    auto line = rest.substr(0, (end == std::string_view::npos) ? rest.size() : (end + 1));
    rest.remove_prefix(line.size());
    side.lines.push_back(line);
    auto number = static_cast<uint32_t>(numbers.size());
    side.numbers.push_back(numbers.try_emplace(comparable(line, flags), number).first->second);
  }
  side.changed.assign(side.lines.size(), false);
  return side;
}

// Finds the lines each side lacks.
class Comparison {
public:
  // Marks them in each side's `changed`.
  static void mark(Side &oldSide, Side &newSide, size_t distinct, unsigned long flags) {
    Comparison(oldSide, newSide, distinct, flags).run(flags);
  }

private:
  Comparison(Side &oldSide, Side &newSide, size_t distinct, unsigned long flags)
      : old_(oldSide, distinct), new_(newSide, distinct), minimal_(flags & XDF_NEED_MINIMAL) {
    // A line the other side has nowhere is a change whatever else is, so it is left out of the
    // search.
    old_.keepShared(new_.count);
    new_.keepShared(old_.count);
    auto rows = old_.numbers.size() + new_.numbers.size() + 3;
    forward_.resize(rows);
    backward_.resize(rows);
    occurrences_.resize((flags & XDF_PATIENCE_DIFF) ? distinct : 0);
  }

  void run(unsigned long flags) {
    if (flags & XDF_PATIENCE_DIFF) {
      anchored(0, old_.size(), 0, new_.size());
    } else {
      compare(0, old_.size(), 0, new_.size());
    }
  }

  // A side without the lines left out.
  struct Shared {
    Shared(Side &from, size_t distinct) : side(from), count(distinct) {
      for (auto number : side.numbers) {
        ++count[number];
      }
    }

    void keepShared(const std::vector<uint32_t> &others) {
      for (size_t line = 0; line < side.numbers.size(); ++line) {
        if (others[side.numbers[line]]) {
          numbers.push_back(side.numbers[line]);
          lines.push_back(static_cast<int>(line));
        } else {
          side.changed[line] = true;
        }
      }
    }

    int size() const { return static_cast<int>(numbers.size()); }

    void mark(int from, int to) {
      for (; from < to; ++from) {
        side.changed[static_cast<size_t>(lines[static_cast<size_t>(from)])] = true;
      }
    }

    uint32_t operator[](int index) const { return numbers[static_cast<size_t>(index)]; }

    Side &side;
    std::vector<uint32_t> count; // how often the side has each number
    std::vector<uint32_t> numbers;
    std::vector<int> lines; // where each is in the side
  };

  struct Point {
    int old, fresh;
  };

  // Narrows a region past the lines equal at its ends. Returns whether either side ran out, with
  // what is left of the other marked.
  bool trimmed(int &oldFrom, int &oldTo, int &newFrom, int &newTo) {
    while ((oldFrom < oldTo) && (newFrom < newTo) && (old_[oldFrom] == new_[newFrom])) {
      ++oldFrom;
      ++newFrom;
    }
    while ((oldFrom < oldTo) && (newFrom < newTo) && (old_[oldTo - 1] == new_[newTo - 1])) {
      --oldTo;
      --newTo;
    }
    if ((oldFrom < oldTo) && (newFrom < newTo)) {
      return false;
    }
    old_.mark(oldFrom, oldTo);
    new_.mark(newFrom, newTo);
    return true;
  }

  void compare(int oldFrom, int oldTo, int newFrom, int newTo) {
    // The larger half goes around again rather than deeper, so the depth stays logarithmic.
    while (!trimmed(oldFrom, oldTo, newFrom, newTo)) {
      auto middle = divide(oldFrom, oldTo, newFrom, newTo);
      auto before = (middle.old - oldFrom) + (middle.fresh - newFrom);
      auto after = (oldTo - middle.old) + (newTo - middle.fresh);
      if (before < after) {
        compare(oldFrom, middle.old, newFrom, middle.fresh);
        oldFrom = middle.old;
        newFrom = middle.fresh;
      } else {
        compare(middle.old, oldTo, middle.fresh, newTo);
        oldTo = middle.old;
        newTo = middle.fresh;
      }
    }
  }

  // Where to divide a trimmed region, neither side of which is empty: a point the shortest edit
  // passes through about halfway, searched for from both corners at once. `forward_` holds how far
  // along the old side a path of so many edits reaches on each diagonal, and `backward_` the same
  // measured from the far corner.
  Point divide(int oldFrom, int oldTo, int newFrom, int newTo) {
    int olds = oldTo - oldFrom;
    int news = newTo - newFrom;
    int delta = olds - news;
    bool odd = (delta & 1) != 0;
    int zero = news + 1; // the index of diagonal 0: they run from -news - 1 to olds + 1
    std::fill_n(forward_.begin(), olds + news + 3, 0);
    std::fill_n(backward_.begin(), olds + news + 3, 0);

    auto farthest = [zero](const std::vector<int> &row, int diagonal, int edits) {
      auto index = static_cast<size_t>(zero + diagonal);
      bool down =
          (diagonal == -edits) || ((diagonal != edits) && (row[index - 1] < row[index + 1]));
      return down ? row[index + 1] : (row[index - 1] + 1);
    };
    for (int edits = 0;; ++edits) {
      int lowest = -(edits - (2 * std::max(0, edits - news)));
      int highest = edits - (2 * std::max(0, edits - olds));

      for (int diagonal = lowest; diagonal <= highest; diagonal += 2) {
        int old = farthest(forward_, diagonal, edits);
        int fresh = old - diagonal;
        while ((old < olds) && (fresh < news) && (old_[oldFrom + old] == new_[newFrom + fresh])) {
          ++old;
          ++fresh;
        }
        forward_[static_cast<size_t>(zero + diagonal)] = old;
        int other = delta - diagonal;
        if (odd && (std::abs(other) < edits) &&
            ((old + backward_[static_cast<size_t>(zero + other)]) >= olds)) {
          return {oldFrom + old, newFrom + fresh};
        }
      }

      for (int diagonal = lowest; diagonal <= highest; diagonal += 2) {
        int old = farthest(backward_, diagonal, edits);
        int fresh = old - diagonal;
        while ((old < olds) && (fresh < news) &&
               (old_[oldTo - 1 - old] == new_[newTo - 1 - fresh])) {
          ++old;
          ++fresh;
        }
        backward_[static_cast<size_t>(zero + diagonal)] = old;
        int other = delta - diagonal;
        if (!odd && (std::abs(other) <= edits) &&
            ((old + forward_[static_cast<size_t>(zero + other)]) >= olds)) {
          return {oldTo - old, newTo - fresh};
        }
      }

      if (!minimal_ && (edits >= kEditLimit)) {
        Point best = {0, 0};
        for (int diagonal = lowest; diagonal <= highest; diagonal += 2) {
          int old = forward_[static_cast<size_t>(zero + diagonal)];
          int fresh = old - diagonal;
          if ((old <= olds) && (fresh <= news) && ((old + fresh) > (best.old + best.fresh))) {
            best = {old, fresh};
          }
        }
        return {oldFrom + best.old, newFrom + best.fresh};
      }
    }
  }

  // Matches the lines that occur once on each side, as many as keep their order, and compares what
  // lies between them the same way. A region with none is compared as any other.
  void anchored(int oldFrom, int oldTo, int newFrom, int newTo) {
    if (trimmed(oldFrom, oldTo, newFrom, newTo)) {
      return;
    }
    auto anchors = uniqueMatches(oldFrom, oldTo, newFrom, newTo);
    if (anchors.empty()) {
      compare(oldFrom, oldTo, newFrom, newTo);
      return;
    }
    for (auto anchor : anchors) {
      anchored(oldFrom, anchor.old, newFrom, anchor.fresh);
      oldFrom = anchor.old + 1;
      newFrom = anchor.fresh + 1;
    }
    anchored(oldFrom, oldTo, newFrom, newTo);
  }

  std::vector<Point> uniqueMatches(int oldFrom, int oldTo, int newFrom, int newTo) {
    for (int line = oldFrom; line < oldTo; ++line) {
      occurrences_[old_[line]] = {};
    }
    for (int line = newFrom; line < newTo; ++line) {
      occurrences_[new_[line]] = {};
    }
    for (int line = oldFrom; line < oldTo; ++line) {
      ++occurrences_[old_[line]].olds;
    }
    for (int line = newFrom; line < newTo; ++line) {
      auto &occurrence = occurrences_[new_[line]];
      ++occurrence.news;
      occurrence.fresh = line;
    }

    // The longest run of them in the same order on both sides: `ends` holds the one that a run of
    // each length can end with earliest on the new side, and `previous` the one before each.
    std::vector<Point> matches;
    std::vector<int> previous;
    std::vector<int> ends;
    for (int line = oldFrom; line < oldTo; ++line) {
      auto &occurrence = occurrences_[old_[line]];
      if ((occurrence.olds != 1) || (occurrence.news != 1)) {
        continue;
      }
      auto place = std::lower_bound(ends.begin(), ends.end(), occurrence.fresh,
                                    [&matches](int end, int fresh) {
                                      return matches[static_cast<size_t>(end)].fresh < fresh;
                                    });
      auto index = static_cast<int>(matches.size());
      matches.push_back({line, occurrence.fresh});
      previous.push_back((place == ends.begin()) ? -1 : *(place - 1));
      if (place == ends.end()) {
        ends.push_back(index);
      } else {
        *place = index;
      }
    }

    std::vector<Point> run;
    for (int index = ends.empty() ? -1 : ends.back(); index >= 0;
         index = previous[static_cast<size_t>(index)]) {
      run.push_back(matches[static_cast<size_t>(index)]);
    }
    std::reverse(run.begin(), run.end());
    return run;
  }

  struct Occurrence {
    uint32_t olds = 0, news = 0;
    int fresh = 0; // the last of them on the new side
  };

  Shared old_, new_;
  bool minimal_;
  std::vector<int> forward_, backward_;
  std::vector<Occurrence> occurrences_;
};

bool blank(std::string_view line) { return std::all_of(line.begin(), line.end(), isSpace); }

// How poor a place `line` is for a change to start or end: how far the text from there on is
// indented, and then whether it follows straight on from other text. The end of the file is best.
int boundaryCost(const std::vector<std::string_view> &lines, int line) {
  auto at = static_cast<size_t>(line);
  bool follows = (at > 0) && !blank(lines[at - 1]);
  auto end = std::min(lines.size(), at + kBlankLinesPassed);
  while ((at < end) && blank(lines[at])) {
    ++at;
  }
  if (at == end) {
    return 0;
  }
  int indent = 0;
  for (auto character : lines[at]) {
    if (character == '\t') {
      indent += 8 - (indent % 8);
    } else if (character == ' ') {
      ++indent;
    } else {
      break;
    }
  }
  return (2 * indent) + (follows ? 1 : 0);
}

// Moves a change that only adds lines, or only removes them, to the best of the places it could be
// shown in. Lines added between two equal ones can be shown a line later, starting with the second,
// and so on. Against the change before or after it is best, making one of the two. Otherwise it is
// where the cost of its boundaries is lowest, or without the heuristic, as late as it can be. It
// stays within `floor` and `ceiling`, which are where those changes are if `previous` and `next`
// say there are any.
void place(const Side &side, int &start, int &end, int &other, int floor, bool previous,
           int ceiling, bool next, bool heuristic) {
  const auto &numbers = side.numbers;
  auto same = [&numbers](int left, int right) {
    return numbers[static_cast<size_t>(left)] == numbers[static_cast<size_t>(right)];
  };
  int earliest = start;
  while ((earliest > floor) && same(earliest - 1, earliest - 1 + (end - start))) {
    --earliest;
  }
  int latest = start;
  while (((latest + (end - start)) < ceiling) && same(latest, latest + (end - start))) {
    ++latest;
  }

  int best = latest;
  if (previous && (earliest == floor)) {
    best = earliest;
  } else if (heuristic && !(next && ((latest + (end - start)) == ceiling))) {
    int lowest = INT32_MAX;
    for (int candidate = std::max(earliest, latest - kPlacesConsidered); candidate <= latest;
         ++candidate) {
      int cost =
          boundaryCost(side.lines, candidate) + boundaryCost(side.lines, candidate + (end - start));
      if (cost <= lowest) {
        lowest = cost;
        best = candidate;
      }
    }
  }
  other += best - start;
  end += best - start;
  start = best;
}

std::vector<Hunk> collect(const Side &oldSide, const Side &newSide, bool heuristic) {
  std::vector<Hunk> found;
  auto olds = static_cast<int>(oldSide.changed.size());
  auto news = static_cast<int>(newSide.changed.size());
  for (int old = 0, fresh = 0; (old < olds) || (fresh < news); ++old, ++fresh) {
    Hunk hunk = {old, old, fresh, fresh};
    while ((hunk.oldEnd < olds) && oldSide.changed[static_cast<size_t>(hunk.oldEnd)]) {
      ++hunk.oldEnd;
    }
    while ((hunk.newEnd < news) && newSide.changed[static_cast<size_t>(hunk.newEnd)]) {
      ++hunk.newEnd;
    }
    if ((hunk.oldEnd > old) || (hunk.newEnd > fresh)) {
      found.push_back(hunk);
      old = hunk.oldEnd;
      fresh = hunk.newEnd;
    }
  }

  std::vector<Hunk> placed;
  for (size_t index = 0; index < found.size(); ++index) {
    auto hunk = found[index];
    bool hasNext = index + 1 < found.size();
    auto next = hasNext ? found[index + 1] : Hunk{olds, olds, news, news};
    while (true) {
      auto last = placed.empty() ? Hunk{0, 0, 0, 0} : placed.back();
      if (hunk.oldStart == hunk.oldEnd) {
        place(newSide, hunk.newStart, hunk.newEnd, hunk.oldStart, last.newEnd, !placed.empty(),
              next.newStart, hasNext, heuristic);
        hunk.oldEnd = hunk.oldStart;
      } else if (hunk.newStart == hunk.newEnd) {
        place(oldSide, hunk.oldStart, hunk.oldEnd, hunk.newStart, last.oldEnd, !placed.empty(),
              next.oldStart, hasNext, heuristic);
        hunk.newEnd = hunk.newStart;
      }
      if (placed.empty() || (last.oldEnd != hunk.oldStart) || (last.newEnd != hunk.newStart)) {
        break;
      }
      // Against the last, so the two are one change, which may have a better place than where they
      // met.
      hunk.oldStart = last.oldStart;
      hunk.newStart = last.newStart;
      placed.pop_back();
    }
    placed.push_back(hunk);
  }
  return placed;
}

// Where a range of a unified diff starts, counted from one: an empty one names the line before it.
std::string range(int start, int end) {
  auto count = end - start;
  auto text = std::to_string(count ? (start + 1) : start);
  return (count == 1) ? text : (text + ',' + std::to_string(count));
}

int writeLine(xdemitcb_t &callbacks, const char *prefix, std::string_view line) {
  // The callback only reads what it is given.
  mmbuffer_t pieces[3] = {{const_cast<char *>(prefix), 1},
                          {const_cast<char *>(line.data()), static_cast<long>(line.size())},
                          {nullptr, 0}};
  if (!line.empty() && (line.back() == '\n')) {
    return callbacks.out_line(callbacks.priv, pieces, 2);
  }
  static constexpr std::string_view kUnended = "\n\\ No newline at end of file\n";
  pieces[2] = {const_cast<char *>(kUnended.data()), static_cast<long>(kUnended.size())};
  return callbacks.out_line(callbacks.priv, pieces, 3);
}

// Writes the hunks from `first` up to `last`, which share their context, as one of a unified diff.
int writeUnified(const Side &oldSide, const Side &newSide, const Hunk *first, const Hunk *last,
                 int context, xdemitcb_t &callbacks) {
  int before = std::min({context, first->oldStart, first->newStart});
  int after = std::min({context, static_cast<int>(oldSide.lines.size()) - (last - 1)->oldEnd,
                        static_cast<int>(newSide.lines.size()) - (last - 1)->newEnd});
  auto header = "@@ -" + range(first->oldStart - before, (last - 1)->oldEnd + after) + " +" +
                range(first->newStart - before, (last - 1)->newEnd + after) + " @@\n";
  mmbuffer_t piece = {header.data(), static_cast<long>(header.size())};
  if (callbacks.out_line(callbacks.priv, &piece, 1) < 0) {
    return -1;
  }

  auto write = [&callbacks](const Side &side, const char *prefix, int from, int to) {
    for (; from < to; ++from) {
      if (writeLine(callbacks, prefix, side.lines[static_cast<size_t>(from)]) < 0) {
        return false;
      }
    }
    return true;
  };
  int shown = first->newStart - before;
  for (; first != last; ++first) {
    if (!write(newSide, " ", shown, first->newStart) ||
        !write(oldSide, "-", first->oldStart, first->oldEnd) ||
        !write(newSide, "+", first->newStart, first->newEnd)) {
      return -1;
    }
    shown = first->newEnd;
  }
  return write(newSide, " ", shown, shown + after) ? 0 : -1;
}
} // namespace

extern "C" int xdl_diff(mmfile_t *oldFile, mmfile_t *newFile, xpparam_t const *parameters,
                        xdemitconf_t const *output, xdemitcb_t *callbacks) {
  std::unordered_map<std::string, uint32_t> numbers;
  auto oldSide = read(*oldFile, parameters->flags, numbers);
  auto newSide = read(*newFile, parameters->flags, numbers);
  Comparison::mark(oldSide, newSide, numbers.size(), parameters->flags);
  auto hunks = collect(oldSide, newSide, parameters->flags & XDF_INDENT_HEURISTIC);

  if (parameters->flags & XDF_IGNORE_BLANK_LINES) {
    // A line of spaces is blank only where the flags ignore the spaces too.
    auto blankLines = [flags = parameters->flags](const Side &side, int from, int to) {
      return std::all_of(side.lines.begin() + from, side.lines.begin() + to,
                         [flags](std::string_view line) {
                           auto text = comparable(line, flags);
                           return text.empty() || (text == "\n");
                         });
    };
    std::erase_if(hunks, [&](const Hunk &hunk) {
      return blankLines(oldSide, hunk.oldStart, hunk.oldEnd) &&
             blankLines(newSide, hunk.newStart, hunk.newEnd);
    });
  }

  auto context = static_cast<int>(std::clamp(output->ctxlen, 0L, 1L << 20));
  for (size_t first = 0, last = 0; first < hunks.size(); first = last) {
    for (last = first + 1; last < hunks.size(); ++last) {
      if ((hunks[last].oldStart - hunks[last - 1].oldEnd) > (2 * context)) {
        break;
      }
    }
    const auto &start = hunks[first];
    const auto &end = hunks[last - 1];
    int result =
        output->hunk_func
            ? output->hunk_func(start.oldStart, end.oldEnd - start.oldStart, start.newStart,
                                end.newEnd - start.newStart, callbacks->priv)
            : writeUnified(oldSide, newSide, &start, &end + 1, context, *callbacks);
    if (result < 0) {
      return -1;
    }
  }
  return 0;
}

} // namespace desktop
