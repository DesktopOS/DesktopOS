#include "session.h"
#include <algorithm>
#include <drawing/text.h>
#include <text/casefold.h>
#include <text/utf8.h>
#include <text/width.h>

// The editor's engine. See library/ui/editor.md.
namespace desktop::ui::editor {
namespace {
// Lines kept laid out; past this the cache starts again, which costs time rather than memory.
constexpr size_t kLaidOut = 4096;

// The cells a grapheme cluster beyond ASCII is drawn over: two where any of it is wide, as an
// emoji's skin tone is where the emoji itself is not, where it asks for emoji presentation, and for
// a flag, which is two letters of one cell each.
uint32_t clusterCells(std::string_view cluster) {
  constexpr char32_t kPresentation = 0xfe0f;
  int letters = 0;
  for (size_t offset = 0; offset < cluster.size();) {
    auto character = text::next(cluster, offset);
    letters += character >= 0x1f1e6 && character <= 0x1f1ff;
    if (character == kPresentation || letters == 2 || text::columns(character) == 2) {
      return 2;
    }
  }
  return 1;
}

bool printableAscii(unsigned char byte) { return byte >= 0x20 && byte < 0x7f; }

// The boundary before and after `at` in a sorted list that starts with zero.
size_t before(const std::vector<size_t> &list, size_t at) {
  auto found = std::lower_bound(list.begin(), list.end(), at);
  return found == list.begin() ? 0 : *(found - 1);
}
size_t after(const std::vector<size_t> &list, size_t at) {
  auto found = std::upper_bound(list.begin(), list.end(), at);
  return found == list.end() ? list.back() : *found;
}

// Unicode's word segments of one line: a word, a run of white space or a mark. A gap is white
// space alone. Moving and deleting by a word go by them, as a text field's do.
struct Segments {
  drawing::Breaks breaks;
  explicit Segments(std::string_view text) : breaks(drawing::breaks(text)) {}
  bool gap(size_t first) const { return first < breaks.space.size() && breaks.space[first]; }
  std::pair<size_t, size_t> around(size_t at) const {
    const auto &words = breaks.words;
    if (words.size() < 2) {
      return {0, 0};
    }
    at = std::min(at, words.back() - 1);
    auto last = after(words, at);
    return {before(words, last), last};
  }
  size_t left(size_t at) const {
    if (!at) {
      return 0;
    }
    auto segment = around(at - 1);
    if (gap(segment.first) && segment.first) {
      segment = around(segment.first - 1);
    }
    return segment.first;
  }
  // Past any gap at `at`, then to the end of the word after it.
  size_t end(size_t at) const {
    const auto end = breaks.words.back();
    while (at < end && gap(at)) {
      at = around(at).second;
    }
    return at < end ? around(at).second : at;
  }
};

// Characters of a line that is not all printable ASCII: grapheme clusters, or for text that is not
// UTF-8, each character and each stray byte alone.
std::vector<size_t> clusters(std::string_view text) {
  if (text::valid(text)) {
    return drawing::breaks(text).graphemes;
  }
  std::vector<size_t> found = {0};
  for (size_t offset = 0; offset < text.size();) {
    text::next(text, offset);
    found.push_back(offset);
  }
  return found;
}

// Each character of `text` folded, and where each folded character came from, so a match in the
// folded text maps back.
struct Folded {
  std::u32string characters;
  std::vector<size_t> offsets; // one per character, then the end
};
Folded fold(std::string_view text) {
  Folded result;
  for (size_t offset = 0; offset < text.size();) {
    result.offsets.push_back(offset);
    result.characters.push_back(text::fold(text::next(text, offset)));
  }
  result.offsets.push_back(text.size());
  return result;
}
std::u32string foldedCharacters(std::string_view text) { return fold(text).characters; }

// Whether the character starting at `at` is part of a word.
bool wordAt(std::string_view text, size_t at) {
  if (at >= text.size()) {
    return false;
  }
  return wordCharacter(text::next(text, at));
}
// The start of the character before `at`.
size_t characterBefore(std::string_view text, size_t at) {
  while (at > 0 && (static_cast<unsigned char>(text[--at]) & 0xc0) == 0x80) {
  }
  return at;
}
// Whether [first, last) of `text` is a whole word: no word runs on past either end.
bool wholeWord(std::string_view text, size_t first, size_t last) {
  if (first > 0 && wordAt(text, characterBefore(text, first)) && wordAt(text, first)) {
    return false;
  }
  return !(last > first && last < text.size() && wordAt(text, characterBefore(text, last)) &&
           wordAt(text, last));
}
} // namespace

bool wordCharacter(char32_t character) {
  if (character < 0x80) {
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '_';
  }
  // Beyond ASCII, everything but spaces and the common punctuation blocks.
  if (character == 0xa0 || (character >= 0x2000 && character <= 0x206f) ||
      (character >= 0x3000 && character <= 0x303f) ||
      (character >= 0xff00 && character <= 0xff0f) ||
      (character >= 0xa1 && character <= 0xbf && character != 0xaa && character != 0xb5 &&
       character != 0xba) ||
      character == 0xd7 || character == 0xf7 || character == 0xfeff) {
    return false;
  }
  return true;
}

char32_t lower(char32_t character) { return text::fold(character); }
char32_t upper(char32_t character) {
  if (character < 0x80) {
    return (character >= 'a' && character <= 'z') ? character - ('a' - 'A') : character;
  }
  // The character that folds to this one, nearest to it, since folding takes most capitals to
  // their small letters and a few other characters (the micro and Kelvin signs) to them too.
  char32_t found = character;
  uint32_t nearest = UINT32_MAX;
  for (const auto &run : text::folding::kRuns) {
    for (uint32_t index = 0; index < run.count; ++index) {
      auto source = run.first + index * run.stride;
      if (static_cast<char32_t>(static_cast<int32_t>(source) + run.delta) != character) {
        continue;
      }
      auto distance = source > character ? source - character : character - source;
      if (distance < nearest) {
        nearest = distance;
        found = source;
      }
    }
  }
  return found;
}
std::string upper(std::string_view value) {
  std::string result;
  for (size_t offset = 0; offset < value.size();) {
    char32_t malformed = 0;
    auto start = offset;
    auto character = text::next(value, offset, &malformed);
    if (malformed) {
      result.append(value.substr(start, offset - start));
    } else {
      text::append(result, upper(character));
    }
  }
  return result;
}
std::string lower(std::string_view value) {
  std::string result;
  for (size_t offset = 0; offset < value.size();) {
    char32_t malformed = 0;
    auto start = offset;
    auto character = text::next(value, offset, &malformed);
    if (malformed) {
      result.append(value.substr(start, offset - start));
    } else {
      text::append(result, lower(character));
    }
  }
  return result;
}

size_t Line::index(size_t offset) const {
  auto found = std::upper_bound(bounds.begin(), bounds.end(), offset);
  size_t at = static_cast<size_t>(found - bounds.begin());
  return std::min(at ? at - 1 : 0, count());
}

size_t Line::at(uint32_t column) const {
  auto found = std::upper_bound(columns.begin(), columns.end(), column);
  auto at = static_cast<size_t>(found - columns.begin());
  if (at >= columns.size()) {
    return bounds.back();
  }
  return bounds[at ? at - 1 : 0];
}

std::vector<size_t> Line::rows(uint32_t width) const {
  std::vector<size_t> starts = {0};
  if (!width) {
    return starts;
  }
  size_t start = 0, lastBreak = 0;
  for (size_t index = 0; index < count(); ++index) {
    if (index > start && columns[index + 1] - columns[start] > width) {
      start = lastBreak > start && lastBreak <= index ? lastBreak : index;
      starts.push_back(start);
      if (index > start && columns[index + 1] - columns[start] > width) {
        start = index;
        starts.push_back(start);
      }
    }
    if (breaks[index + 1]) {
      lastBreak = index + 1;
    }
  }
  return starts;
}

std::shared_ptr<const Line> Layout::line(std::string_view text, unsigned tabWidth) {
  tabWidth = std::max(1u, tabWidth);
  if (tabWidth != tabWidth_ || lines_.size() >= kLaidOut) {
    lines_.clear();
    tabWidth_ = tabWidth;
  }
  std::string key(text);
  if (auto found = lines_.find(key); found != lines_.end()) {
    return found->second;
  }
  auto made = std::make_shared<Line>();
  made->text = key;
  bool simple = std::all_of(text.begin(), text.end(), [](char byte) {
    return printableAscii(static_cast<unsigned char>(byte)) || byte == '\t';
  });
  std::vector<size_t> starts;
  if (simple) {
    starts.resize(text.size() + 1);
    for (size_t index = 0; index <= text.size(); ++index) {
      starts[index] = index;
    }
  } else {
    starts = clusters(text);
  }
  // Where a row may begin: after white space, or where Unicode's line breaking allows in text
  // beyond ASCII, as between ideographs.
  std::vector<bool> breakable(text.size() + 1, false);
  if (!simple && text::valid(text)) {
    for (auto at : drawing::breaks(text).lines) {
      breakable[at] = true;
    }
  }
  made->bounds.reserve(starts.size());
  made->columns.reserve(starts.size());
  made->breaks.reserve(starts.size());
  uint32_t column = 0;
  for (size_t index = 0; index + 1 < starts.size(); ++index) {
    auto first = starts[index];
    auto cluster = text.substr(first, starts[index + 1] - first);
    made->bounds.push_back(static_cast<uint32_t>(first));
    made->columns.push_back(column);
    made->breaks.push_back(index > 0 &&
                           (breakable[first] || text[first - 1] == ' ' || text[first - 1] == '\t'));
    size_t offset = 0;
    char32_t malformed = 0;
    auto character = text::next(cluster, offset, &malformed);
    Line::Kind kind = Line::Kind::Other;
    uint32_t cells = 1;
    if (malformed) {
      kind = Line::Kind::Malformed;
    } else if (character == '\t') {
      kind = Line::Kind::Tab;
      cells = tabWidth - column % tabWidth;
    } else if (character < 0x20 || character == 0x7f || (character >= 0x80 && character < 0xa0)) {
      kind = Line::Kind::Control;
      cells = 2;
    } else if (cluster.size() == 1) {
      kind = Line::Kind::Plain;
    } else {
      cells = clusterCells(cluster);
    }
    made->kinds.push_back(kind);
    column += cells;
  }
  made->bounds.push_back(static_cast<uint32_t>(text.size()));
  made->columns.push_back(column);
  made->breaks.push_back(!text.empty() && (text.back() == ' ' || text.back() == '\t'));
  return lines_.emplace(std::move(key), std::move(made)).first->second;
}

Keymap::~Keymap() = default;
std::string Keymap::mode(const Session &) const { return {}; }
Shape Keymap::shape(const Session &) const { return Shape::Bar; }
bool Keymap::pasted(Session &session, std::optional<std::string> text) {
  if (!text || !session.editable()) {
    return false;
  }
  session.close();
  session.insert(*text);
  session.close();
  return true;
}
bool Keymap::cut(Session &session) {
  if (session.selection.empty() || !session.editable()) {
    return false;
  }
  auto range = session.selectedRange();
  session.close();
  session.replace(range.first, range.last, {});
  session.moveTo(range.first);
  session.close();
  return true;
}
void Keymap::pointed(Session &, bool) {}
void Keymap::scrolled(Session &) {}
void Keymap::interrupted(Session &session) { session.close(); }

Session::Session(const Options &options) : options(options) {
  switch (options.keys) {
  case Keys::Vi:
    keymap = viKeys();
    break;
  case Keys::Emacs:
    keymap = emacsKeys();
    break;
  default:
    keymap = standardKeys();
    break;
  }
}

std::shared_ptr<const Line> Session::line(size_t index) {
  index = std::min(index, lines() - 1);
  return layout.line(document->text(lineStart(index), lineEnd(index)), options.tabWidth);
}

size_t Session::next(size_t offset) {
  if (offset >= size()) {
    return size();
  }
  auto index = lineOf(offset);
  auto start = lineStart(index);
  if (offset == lineEnd(index)) {
    return offset + 1;
  }
  auto laid = line(index);
  return start + laid->bounds[laid->index(offset - start) + 1];
}
size_t Session::previous(size_t offset) {
  if (!offset) {
    return 0;
  }
  offset = std::min(offset, size());
  auto index = lineOf(offset);
  auto start = lineStart(index);
  if (offset == start) {
    return offset - 1;
  }
  auto laid = line(index);
  auto at = laid->index(offset - start);
  if (laid->bounds[at] == offset - start && at > 0) {
    --at;
  }
  return start + laid->bounds[at];
}

size_t Session::wordLeft(size_t offset) {
  auto index = lineOf(offset);
  auto start = lineStart(index);
  if (offset == start) {
    return offset ? offset - 1 : 0;
  }
  return start + Segments(text(start, lineEnd(index))).left(offset - start);
}
size_t Session::wordRight(size_t offset) {
  auto index = lineOf(offset);
  auto start = lineStart(index);
  auto end = lineEnd(index);
  if (offset >= end) {
    return std::min(size(), offset + 1);
  }
  return start + Segments(text(start, end)).end(offset - start);
}
size_t Session::previousWord(size_t offset) {
  auto index = lineOf(offset);
  // Only white space before it on its line, so the word is on a line above.
  while (index > 0 && offset <= firstNonBlank(index)) {
    --index;
    offset = lineEnd(index);
  }
  auto start = lineStart(index);
  return start + Segments(text(start, lineEnd(index))).left(offset - start);
}
size_t Session::nextWord(size_t offset) {
  for (auto index = lineOf(offset);; ++index) {
    auto start = lineStart(index);
    auto line = text(start, lineEnd(index));
    Segments segments(line);
    auto from = offset > start ? offset - start : 0;
    auto to = segments.end(from);
    // It ended on a word, unless all it passed was white space.
    if (to > from && !segments.gap(segments.around(to - 1).first)) {
      return start + to;
    }
    if (index + 1 >= lines()) {
      return size();
    }
  }
}
Match Session::wordAt(size_t offset) {
  auto index = lineOf(offset);
  auto start = lineStart(index);
  auto end = lineEnd(index);
  if (start == end) {
    return {start, start};
  }
  auto around = Segments(text(start, end)).around(std::min(offset, end - 1) - start);
  return {start + around.first, start + around.second};
}

size_t Session::firstNonBlank(size_t index) {
  auto offset = lineStart(index);
  auto end = lineEnd(index);
  while (offset < end && (at(offset) == ' ' || at(offset) == '\t')) {
    ++offset;
  }
  return offset;
}
std::string Session::indentation(size_t index) {
  return text(lineStart(index), firstNonBlank(index));
}
bool Session::blank(size_t index) { return firstNonBlank(index) == lineEnd(index); }

uint32_t Session::column(size_t offset) {
  auto index = lineOf(offset);
  return line(index)->column(offset - lineStart(index));
}
size_t Session::atColumn(size_t index, uint32_t column) {
  index = std::min(index, lines() - 1);
  return lineStart(index) + line(index)->at(column);
}

size_t Session::rows(size_t index) { return view.wrap ? line(index)->rows(view.wrap).size() : 1; }
Place Session::placeOf(size_t offset) {
  auto index = lineOf(offset);
  if (!view.wrap) {
    return {index, 0};
  }
  auto laid = line(index);
  auto starts = laid->rows(view.wrap);
  auto at = laid->index(offset - lineStart(index));
  auto found = std::upper_bound(starts.begin(), starts.end(), at);
  return {index, static_cast<size_t>(found - starts.begin()) - 1};
}
uint32_t Session::across(size_t offset) {
  auto index = lineOf(offset);
  auto laid = line(index);
  auto at = laid->index(offset - lineStart(index));
  if (!view.wrap) {
    return laid->columns[at];
  }
  auto starts = laid->rows(view.wrap);
  auto row = std::upper_bound(starts.begin(), starts.end(), at) - starts.begin() - 1;
  return laid->columns[at] - laid->columns[starts[static_cast<size_t>(row)]];
}
size_t Session::atAcross(Place place, uint32_t across) {
  place.line = std::min(place.line, lines() - 1);
  auto start = lineStart(place.line);
  auto laid = line(place.line);
  if (!view.wrap) {
    return start + laid->at(across);
  }
  auto starts = laid->rows(view.wrap);
  place.row = std::min(place.row, starts.size() - 1);
  auto first = starts[place.row];
  bool lastRow = place.row + 1 == starts.size();
  auto end = lastRow ? laid->count() : starts[place.row + 1];
  auto column = laid->columns[first] + across;
  for (auto index = first; index < end; ++index) {
    if (laid->columns[index + 1] > column) {
      return start + laid->bounds[index];
    }
  }
  // Past the row's end: the line's end on its last row, or else its last character, since the
  // boundary after that is the next row's start.
  return start + (lastRow ? laid->bounds[end] : laid->bounds[end > first ? end - 1 : first]);
}
Place Session::down(Place place, size_t count) {
  while (count--) {
    if (place.row + 1 < rows(place.line)) {
      ++place.row;
    } else if (place.line + 1 < lines()) {
      place = {place.line + 1, 0};
    } else {
      break;
    }
  }
  return place;
}
Place Session::up(Place place, size_t count) {
  while (count--) {
    if (place.row > 0) {
      --place.row;
    } else if (place.line > 0) {
      place = {place.line - 1, rows(place.line - 1) - 1};
    } else {
      break;
    }
  }
  return place;
}
size_t Session::distance(Place from, Place to) {
  if (!view.wrap) {
    return to.line > from.line ? to.line - from.line : 0;
  }
  size_t count = 0;
  while (from < to) {
    auto next = down(from, 1);
    if (next == from) {
      break;
    }
    from = next;
    ++count;
  }
  return count;
}
Place Session::last() {
  auto index = lines() - 1;
  return {index, rows(index) - 1};
}

void Session::moveTo(size_t offset, bool extend) {
  selection.caret = std::min(offset, size());
  if (!extend) {
    selection.anchor = selection.caret;
  }
  goal.reset();
  reveal = true;
}
void Session::select(size_t anchor, size_t caret) {
  selection = {std::min(caret, size()), std::min(anchor, size())};
  goal.reset();
  reveal = true;
}
bool Session::vertical(long count, bool visual, bool extend) {
  auto caret = selection.caret;
  visual = visual && view.wrap;
  if (!goal) {
    goal = visual ? across(caret) : column(caret);
  }
  auto keep = goal;
  size_t target = caret;
  if (visual) {
    auto from = placeOf(caret);
    auto to =
        count > 0 ? down(from, static_cast<size_t>(count)) : up(from, static_cast<size_t>(-count));
    if (to == from) {
      return false;
    }
    target = atAcross(to, *goal);
  } else {
    auto from = lineOf(caret);
    auto to = count > 0 ? std::min(lines() - 1, from + static_cast<size_t>(count))
                        : from - std::min(from, static_cast<size_t>(-count));
    if (to == from) {
      return false;
    }
    target = atColumn(to, *goal);
  }
  moveTo(target, extend);
  goal = keep;
  return true;
}

void Session::replace(size_t first, size_t last, std::string_view text) {
  if (!editable()) {
    return;
  }
  last = std::min(last, size());
  first = std::min(first, last);
  document->replace(first, last, text, selection);
  auto delta = static_cast<ptrdiff_t>(text.size()) - static_cast<ptrdiff_t>(last - first);
  // Places after the change move with the text; those in what it removed go to its start.
  auto follow = [&](size_t &offset) {
    if (offset >= last) {
      offset = static_cast<size_t>(static_cast<ptrdiff_t>(offset) + delta);
    } else if (offset > first) {
      offset = first;
    }
  };
  for (auto &[name, offset] : marks) {
    follow(offset);
  }
  follow(selection.caret);
  follow(selection.anchor);
  reveal = true;
}
void Session::insert(std::string_view text) {
  auto first = selection.first();
  auto last = selection.last();
  // Overwriting replaces the character at the caret, but never the end of a line.
  if (overwrite && first == last && first < lineEnd(lineOf(first)) && !text.empty() &&
      text.find('\n') == std::string_view::npos) {
    last = next(first);
  }
  replace(first, last, text);
  moveTo(first + text.size());
}
void Session::close() {
  if (document && !grouping_) {
    document->close(selection);
  }
}
void Session::begin() {
  close();
  ++grouping_;
}
void Session::end() {
  if (grouping_ > 0) {
    --grouping_;
  }
  close();
}
bool Session::undo() {
  if (!editable()) {
    return false;
  }
  auto restored = document->undo();
  if (!restored) {
    return false;
  }
  select(restored->anchor, restored->caret);
  return true;
}
bool Session::redo() {
  if (!editable()) {
    return false;
  }
  auto restored = document->redo();
  if (!restored) {
    return false;
  }
  select(restored->anchor, restored->caret);
  return true;
}
bool Session::editable() { return !options.readOnly; }

void Session::indent(size_t firstLine, size_t lastLine, long levels) {
  for (auto index = firstLine; index <= lastLine && index < lines(); ++index) {
    auto start = lineStart(index);
    auto end = firstNonBlank(index);
    // Blank lines stay empty when indenting.
    if (end == lineEnd(index) && levels > 0) {
      continue;
    }
    auto width = static_cast<long>(column(end));
    long step = std::max(1u, options.indentWidth);
    long wanted = levels > 0 ? (width / step + levels) * step
                             : std::max(0L, ((width + step - 1) / step + levels) * step);
    std::string made;
    if (!options.expandTabs) {
      made.append(static_cast<size_t>(wanted / std::max(1u, options.tabWidth)), '\t');
      wanted %= std::max(1u, options.tabWidth);
    }
    made.append(static_cast<size_t>(wanted), ' ');
    if (made != text(start, end)) {
      replace(start, end, made);
    }
  }
}
std::string Session::newLine(size_t index) {
  return options.autoIndent ? indentation(index) : std::string();
}

Match Session::selectedRange() {
  auto first = selection.first();
  auto last = selection.last();
  switch (span) {
  case Span::Inclusive:
    return {first, next(last)};
  case Span::Lines: {
    auto end = lineEnd(lineOf(last));
    return {lineStart(lineOf(first)), end < size() ? end + 1 : end};
  }
  default:
    return {first, last};
  }
}
std::string Session::selected() {
  if (span == Span::Block) {
    auto firstLine = lineOf(selection.first());
    auto lastLine = lineOf(selection.last());
    auto left = std::min(column(selection.caret), column(selection.anchor));
    auto right = std::max(column(selection.caret), column(selection.anchor));
    std::string result;
    for (auto index = firstLine; index <= lastLine; ++index) {
      auto from = atColumn(index, left);
      auto to = atColumn(index, right);
      if (to < lineEnd(index)) {
        to = next(to);
      }
      result += text(std::max(from, lineStart(index)), to);
      if (index < lastLine) {
        result += '\n';
      }
    }
    return result;
  }
  auto range = selectedRange();
  auto result = text(range.first, range.last);
  if (span == Span::Lines && (result.empty() || result.back() != '\n')) {
    result += '\n';
  }
  return result;
}

const std::regex *Session::compiled(const Pattern &pattern) {
  if (patternText_ != pattern.text || patternCase_ != pattern.ignoreCase || !regex_) {
    patternText_ = pattern.text;
    patternCase_ = pattern.ignoreCase;
    regexValid_ = false;
    try {
      auto flags = std::regex::ECMAScript;
      if (pattern.ignoreCase) {
        flags |= std::regex::icase;
      }
      regex_.emplace(pattern.text, flags);
      regexValid_ = true;
    } catch (const std::regex_error &) {
      regex_.emplace();
    }
  }
  return regexValid_ ? &*regex_ : nullptr;
}

std::optional<Match> Session::findIn(const Pattern &pattern, std::string_view line, size_t from,
                                     bool backward) {
  std::vector<Match> found;
  auto accept = [&](size_t first, size_t last) {
    return !pattern.word || wholeWord(line, first, last);
  };
  if (pattern.regex) {
    const auto *regex = compiled(pattern);
    if (!regex) {
      return std::nullopt;
    }
    auto begin = line.begin();
    std::match_results<std::string_view::const_iterator> match;
    auto flags = std::regex_constants::match_default;
    for (auto at = begin; at <= line.end();) {
      if (!std::regex_search(at, line.end(), match, *regex, flags)) {
        break;
      }
      auto first = static_cast<size_t>(match[0].first - begin);
      auto last = static_cast<size_t>(match[0].second - begin);
      if (accept(first, last)) {
        if (!backward && first >= from) {
          return Match{first, last};
        }
        if (backward && first < from) {
          found.push_back({first, last});
        }
      }
      if (backward && first >= from) {
        break;
      }
      // An empty match moves on a byte so the search ends.
      at = begin + static_cast<ptrdiff_t>(last > first ? last : first + 1);
      flags |= std::regex_constants::match_prev_avail;
      if (at > line.end()) {
        break;
      }
    }
  } else if (pattern.ignoreCase) {
    auto haystack = fold(line);
    auto needle = foldedCharacters(pattern.text);
    if (needle.empty()) {
      return std::nullopt;
    }
    for (size_t at = haystack.characters.find(needle); at != std::u32string::npos;
         at = haystack.characters.find(needle, at + 1)) {
      auto first = haystack.offsets[at];
      auto last = haystack.offsets[at + needle.size()];
      if (!accept(first, last)) {
        continue;
      }
      if (!backward && first >= from) {
        return Match{first, last};
      }
      if (backward) {
        if (first >= from) {
          break;
        }
        found.push_back({first, last});
      }
    }
  } else {
    for (size_t at = line.find(pattern.text); at != std::string_view::npos;
         at = line.find(pattern.text, at + 1)) {
      auto last = at + pattern.text.size();
      if (!accept(at, last)) {
        continue;
      }
      if (!backward && at >= from) {
        return Match{at, last};
      }
      if (backward) {
        if (at >= from) {
          break;
        }
        found.push_back({at, last});
      }
    }
  }
  if (backward && !found.empty()) {
    return found.back();
  }
  return std::nullopt;
}

std::optional<Match> Session::find(const Pattern &pattern, size_t from, bool backward, bool wrap) {
  if (pattern.empty()) {
    return std::nullopt;
  }
  auto contents = document->view();
  from = std::min(from, contents.size());
  // Text with a newline in it is looked for across lines, as itself.
  if (!pattern.regex && pattern.text.find('\n') != std::string::npos) {
    auto found = backward ? (from ? contents.rfind(pattern.text, from - 1) : std::string_view::npos)
                          : contents.find(pattern.text, from);
    if (found == std::string_view::npos && wrap) {
      found = backward ? contents.rfind(pattern.text) : contents.find(pattern.text);
    }
    if (found == std::string_view::npos) {
      return std::nullopt;
    }
    return Match{found, found + pattern.text.size()};
  }
  // Line by line from the one holding `from`, coming back to it last when wrapping for what lies
  // on its other side.
  auto count = lines();
  auto first = lineOf(from);
  auto within = from - lineStart(first);
  for (size_t step = 0; step <= count; ++step) {
    if (!wrap && (backward ? step > first : first + step >= count)) {
      break;
    }
    auto index = backward ? (first + count - step % count) % count : (first + step) % count;
    auto start = lineStart(index);
    auto line = contents.substr(start, lineEnd(index) - start);
    std::optional<Match> found;
    if (step == 0) {
      found = findIn(pattern, line, within, backward);
    } else {
      found = findIn(pattern, line, backward ? line.size() + 1 : 0, backward);
      // Back on the first line, only what the first look passed over.
      if (found && step == count && (backward ? found->first < within : found->first >= within)) {
        found.reset();
      }
    }
    if (found) {
      return Match{start + found->first, start + found->last};
    }
  }
  return std::nullopt;
}

std::vector<Match> Session::matches(const Pattern &pattern, size_t first, size_t last) {
  std::vector<Match> result;
  if (pattern.empty()) {
    return result;
  }
  auto contents = document->view();
  for (auto index = lineOf(first); index <= lineOf(last) && index < lines(); ++index) {
    auto start = lineStart(index);
    auto line = contents.substr(start, lineEnd(index) - start);
    for (size_t from = 0; from <= line.size();) {
      auto found = findIn(pattern, line, from, false);
      if (!found) {
        break;
      }
      result.push_back({start + found->first, start + found->last});
      from = found->last > found->first ? found->last : found->first + 1;
    }
  }
  return result;
}

size_t Session::substitute(const Pattern &pattern, std::string_view replacement, size_t firstLine,
                           size_t lastLine, bool global) {
  if (pattern.empty() || !editable()) {
    return 0;
  }
  const std::regex *regex = pattern.regex ? compiled(pattern) : nullptr;
  if (pattern.regex && !regex) {
    return 0;
  }
  size_t count = 0;
  close();
  lastLine = std::min(lastLine, lines() - 1);
  size_t caret = selection.caret;
  for (auto index = firstLine; index <= lastLine; ++index) {
    auto start = lineStart(index);
    auto line = text(start, lineEnd(index));
    std::string made;
    size_t copied = 0, from = 0;
    bool changed = false;
    while (from <= line.size()) {
      auto found = findIn(pattern, line, from, false);
      if (!found) {
        break;
      }
      made.append(line, copied, found->first - copied);
      if (regex) {
        std::match_results<std::string::const_iterator> match;
        auto begin = line.cbegin() + static_cast<ptrdiff_t>(found->first);
        std::regex_search(begin, line.cend(), match, *regex,
                          found->first ? std::regex_constants::match_prev_avail
                                       : std::regex_constants::match_default);
        made += match.format(std::string(replacement));
      } else {
        made.append(replacement);
      }
      copied = found->last;
      from = found->last > found->first ? found->last : found->first + 1;
      if (found->last == found->first && found->first < line.size()) {
        // An empty match keeps the character it stood before.
        made.append(line, found->first, 1);
        copied = found->first + 1;
      }
      ++count;
      changed = true;
      if (!global) {
        break;
      }
    }
    if (changed) {
      made.append(line, std::min(copied, line.size()), std::string::npos);
      replace(start, start + line.size(), made);
      caret = start;
    }
  }
  if (count) {
    moveTo(caret);
    close();
  }
  return count;
}

void Session::ask(Prompt opened) {
  opened.caret = opened.text.size();
  opened.fresh = !opened.text.empty();
  if (opened.history) {
    opened.recalled = opened.history->size();
  }
  prompt = std::move(opened);
  message.clear();
}

bool Session::promptKey(const KeyPress &press) {
  if (!prompt) {
    return false;
  }
  auto &line = *prompt;
  if (auto deletion = press.deletion()) {
    return promptKey({*deletion});
  }
  // Text the prompt opened with goes at the first change, and stays once the caret moves.
  if (std::exchange(line.fresh, false) &&
      (press.key == Key::Backspace || press.key == Key::Delete)) {
    line.text.clear();
    line.caret = 0;
    if (line.changed) {
      auto changed = line.changed;
      changed(*this);
    }
    return true;
  }
  auto edited = [&] {
    if (prompt && prompt->changed) {
      auto changed = prompt->changed;
      changed(*this);
    }
    return true;
  };
  auto character = [&](bool forward) {
    auto laid = layout.line(line.text, options.tabWidth);
    auto at = laid->index(line.caret);
    if (forward) {
      return at < laid->count() ? laid->bounds[at + 1] : laid->bounds[at];
    }
    return at > 0 && laid->bounds[at] == line.caret ? laid->bounds[at - 1] : laid->bounds[at];
  };
  if (press.control && !press.alt) {
    if (press.letter('g') || press.letter('c') || press.letter('[')) {
      auto canceled = std::move(line.canceled);
      prompt.reset();
      if (canceled) {
        canceled(*this);
      }
      return true;
    }
    if (auto motion = press.motion()) {
      return promptKey({*motion});
    }
    if (press.letter('u')) {
      line.text.erase(0, line.caret);
      line.caret = 0;
      return edited();
    }
    if (press.letter('k')) {
      line.text.erase(line.caret);
      return edited();
    }
    if (press.letter('w')) {
      return promptKey({.key = Key::Backspace, .alt = true});
    }
    if (press.key == Key::Character) {
      return true;
    }
  }
  if (press.byWord()) {
    switch (press.key) {
    case Key::Backspace: {
      auto start = line.caret;
      while (start > 0 && line.text[start - 1] == ' ') {
        --start;
      }
      while (start > 0 && line.text[start - 1] != ' ' && line.text[start - 1] != '/') {
        --start;
      }
      line.text.erase(start, line.caret - start);
      line.caret = start;
      return edited();
    }
    case Key::Delete:
      line.text.erase(line.caret, Segments(line.text).end(line.caret) - line.caret);
      return edited();
    case Key::Left:
      line.caret = Segments(line.text).left(line.caret);
      return true;
    default:
      line.caret = Segments(line.text).end(line.caret);
      return true;
    }
  }
  switch (press.key) {
  case Key::Escape: {
    auto canceled = std::move(line.canceled);
    prompt.reset();
    if (canceled) {
      canceled(*this);
    }
    return true;
  }
  case Key::Enter: {
    auto entered = std::move(line.entered);
    auto text = std::move(line.text);
    if (line.history && !text.empty() && (line.history->empty() || line.history->back() != text)) {
      line.history->push_back(text);
    }
    prompt.reset();
    if (entered) {
      entered(*this, std::move(text));
    }
    return true;
  }
  case Key::Left:
    line.caret = character(false);
    return true;
  case Key::Right:
    line.caret = character(true);
    return true;
  case Key::Home:
    line.caret = 0;
    return true;
  case Key::End:
    line.caret = line.text.size();
    return true;
  case Key::Backspace: {
    if (!line.caret) {
      // Backspace on an empty prompt leaves it, as vi's command line does.
      if (line.text.empty()) {
        return promptKey({Key::Escape});
      }
      return true;
    }
    auto start = character(false);
    line.text.erase(start, line.caret - start);
    line.caret = start;
    return edited();
  }
  case Key::Delete: {
    auto end = character(true);
    line.text.erase(line.caret, end - line.caret);
    return edited();
  }
  case Key::Up:
  case Key::Down: {
    if (!line.history || line.history->empty()) {
      return true;
    }
    if (press.key == Key::Up && line.recalled > 0) {
      --line.recalled;
    } else if (press.key == Key::Down && line.recalled < line.history->size()) {
      ++line.recalled;
    }
    line.text = line.recalled < line.history->size() ? (*line.history)[line.recalled] : "";
    line.caret = line.text.size();
    return edited();
  }
  case Key::Tab:
    return promptText("\t");
  case Key::Space:
    // Typed, as text, when nothing takes it.
    return press.control || press.alt;
  default:
    return press.key != Key::Character || press.control || press.alt;
  }
}
bool Session::promptText(std::string_view typed) {
  if (!prompt) {
    return false;
  }
  if (std::exchange(prompt->fresh, false)) {
    prompt->text.clear();
    prompt->caret = 0;
  }
  // A prompt holds one line.
  std::string value(typed.substr(0, typed.find_first_of("\r\n")));
  prompt->text.insert(prompt->caret, value);
  prompt->caret += value.size();
  if (prompt->changed) {
    auto changed = prompt->changed;
    changed(*this);
  }
  return true;
}

bool Session::scroll(long count) {
  auto before = top;
  if (count > 0) {
    top = std::min(down(top, static_cast<size_t>(count)), lastTop());
  } else {
    top = up(top, static_cast<size_t>(-count));
  }
  if (top == before) {
    return false;
  }
  keymap->scrolled(*this);
  return true;
}
void Session::align(Align where) {
  auto place = placeOf(selection.caret);
  auto rows = shownRows();
  switch (where) {
  case Align::Top:
    top = place;
    break;
  case Align::Center:
    top = up(place, rows / 2);
    break;
  case Align::Bottom:
    top = up(place, rows ? rows - 1 : 0);
    break;
  }
  reveal = false;
}

void Session::arrange(Rect bounds, Cell cell) {
  view.cell = cell;
  // A one-unit rule around everything; the status line along the bottom, inside it.
  Rect inner{bounds.x + 1, bounds.y + 1, std::max(0.0f, bounds.width - 2),
             std::max(0.0f, bounds.height - 2)};
  float status = options.statusLine ? cell.height + 4 : 0;
  view.status = {inner.x, inner.y + inner.height - status, inner.width, status};
  Rect body{inner.x, inner.y, inner.width, std::max(0.0f, inner.height - status)};
  float gutter = 0;
  if (options.numbers) {
    size_t digits = 1;
    for (auto count = lines(); count >= 10; count /= 10) {
      ++digits;
    }
    gutter = static_cast<float>(std::max<size_t>(digits, 3) + 1) * cell.width + 4;
  }
  view.gutter = {body.x, body.y, gutter, body.height};
  // The text starts three units in, so the caret at the start of a line shows; the scroll bar's
  // room is always kept, so the text does not move when it appears.
  float textX = body.x + gutter + 3;
  view.text = {textX, body.y, std::max(0.0f, body.x + body.width - ScrollBar::kWidth - textX),
               body.height};
  view.rows = std::max<size_t>(1, static_cast<size_t>(view.text.height / cell.height));
  view.columns = std::max<size_t>(1, static_cast<size_t>(view.text.width / cell.width));
  view.wrap = options.wrap ? static_cast<uint32_t>(view.columns) : 0;
  if (view.wrap) {
    left = 0;
  }
  // The top row stays a row of its line after the wrapping changes.
  top.line = std::min(top.line, lines() - 1);
  top.row = std::min(top.row, rows(top.line) - 1);
  if (std::exchange(center, false)) {
    align(Align::Center);
  } else if (reveal) {
    keepCaretShown();
  }
  // Whatever put the top here, the text may since have shrunk or the view grown.
  auto furthest = lastTop();
  top = std::min(top, furthest);
  // The scroll bar counts lines, which rows only estimate when wrapping. Its travel ends where the
  // view stops, and there is no bar when the view cannot move.
  auto offsetOf = [&](Place place) {
    float offset = static_cast<float>(place.line);
    if (view.wrap && place.row) {
      offset += static_cast<float>(place.row) / static_cast<float>(rows(place.line));
    }
    return offset * cell.height;
  };
  view.bar = ScrollBar::in(body, offsetOf(furthest) + body.height, offsetOf(top));
}

void Session::keepCaretShown() {
  reveal = false;
  auto place = placeOf(selection.caret);
  auto rows = shownRows();
  // Every line is at least a row, so a caret that many lines below is out of view without
  // counting the rows between.
  if (place < top) {
    top = place;
  } else if (place.line >= top.line + rows || distance(top, place) >= rows) {
    top = up(place, rows - 1);
  }
  if (!view.wrap) {
    auto caret = column(selection.caret);
    auto columns = static_cast<uint32_t>(view.columns);
    if (caret < left) {
      left = caret;
    } else if (caret >= left + columns) {
      left = caret - columns + 1;
    }
  }
}

std::pair<size_t, size_t> Session::place() {
  auto caret = selection.caret;
  auto index = lineOf(caret);
  auto laid = line(index);
  return {index + 1, laid->index(caret - lineStart(index)) + 1};
}

std::vector<uint32_t> widths(const Document &document, unsigned tabWidth) {
  std::vector<uint32_t> widths;
  widths.reserve(document.lines());
  auto text = document.view();
  Layout layout;
  for (size_t line = 0; line < document.lines(); ++line) {
    auto shown =
        text.substr(document.lineStart(line), document.lineEnd(line) - document.lineStart(line));
    // Printable ASCII takes a column a byte, which most lines are; anything else is laid out.
    auto plain = std::ranges::all_of(shown, [](char c) { return c >= 0x20 && c < 0x7f; });
    widths.push_back(plain ? static_cast<uint32_t>(shown.size())
                           : layout.line(shown, tabWidth)->width());
  }
  return widths;
}

Size room(size_t columns, size_t rows, size_t lines, const Options &options, Cell cell) {
  // As arrange() divides it: the rule, the gutter, the text's three units in, the scroll bar's
  // room, and the status line.
  float gutter = 0;
  if (options.numbers) {
    size_t digits = 1;
    for (auto count = lines; count >= 10; count /= 10) {
      ++digits;
    }
    gutter = static_cast<float>(std::max<size_t>(digits, 3) + 1) * cell.width + 4;
  }
  float status = options.statusLine ? cell.height + 4 : 0;
  return {2 + gutter + 3 + static_cast<float>(columns) * cell.width + ScrollBar::kWidth,
          2 + status + static_cast<float>(std::max<size_t>(rows, 1)) * cell.height};
}
} // namespace desktop::ui::editor
