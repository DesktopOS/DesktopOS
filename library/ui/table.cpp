#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkSamplingOptions.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <drawing/text.h>
#include <drawing/transition.h>
#include <filesystem/name.h>
#include <functional>
#include <icons/cursors.h>
#include <set>
#include <string>
#include <ui/control.h>
#include <ui/image.h>
#include <ui/paint.h>
#include <utility>

// The table: a list view of rows in columns under a header that sorts them. See
// library/ui/README.md#tables.
namespace desktop::ui {
namespace {
// How far text and pictures sit from a cell's edges, and how big a row's picture is.
constexpr float kInset = 4;
constexpr float kPicture = 16;

// How big the larger pictures of the icons that have one are (Pictures::large).
constexpr float kLargePicture = 32;

// Between a header's title and its sort arrow, which is 7 wide.
constexpr float kArrowGap = 6;
constexpr float kArrow = 7;

// How tall a cell's meter is, or less in a shorter row, and the longest text there is room for
// after one that is cut no shorter than the rest.
constexpr float kMeter = 10;
constexpr std::string_view kWhole = "100.0%";

// The room at a row's right edge for the triangle of one that leads somewhere (TableRow::leads).
constexpr float kLeads = 12;

// A tile, before the text grows: the room above its picture, between that and its name, and either
// side of its name, how tall each of the name's lines is and how many there may be, and how far
// inside its place a tile is pointed at, so that there is some background between tiles to press.
// Those above, between and of the lines, with as much beneath as above, are kTileAround.
constexpr float kTileTop = 6;
constexpr float kTileGap = 4;
constexpr float kTileInset = 6;
constexpr float kTileLine = 16;
constexpr size_t kTileLines = 2;
constexpr float kTileMargin = 3;
static_assert(2 * kTileTop + kTileGap + kTileLine * kTileLines == TableGeometry::kTileAround);

// How far a field's text is from its edge, so one in place of a name (Table::edit) has its text
// where the name's was, and how far what refused it is beneath it.
constexpr float kFieldText = 4;
constexpr float kRefusedGap = 2;

// How long after a letter the next one adds to what typing looks for, rather than starting again.
constexpr auto kTypeahead = std::chrono::milliseconds(1000);

// How long rows take to close the gap a deleted one leaves (Table::deleted), in microseconds.
constexpr uint64_t kClosing = 120'000;

// What the pointer is over, for drawing what is under it: a header's index, or one of these.
constexpr long kNothing = -1;
constexpr long kBar = -2;
constexpr long kDivider = -3;

Rect inset(Rect r, float by) {
  return {r.x + by, r.y + by, std::max(0.0f, r.width - 2 * by), std::max(0.0f, r.height - 2 * by)};
}

description::Picture pictureOf(Icon icon) {
  switch (icon) {
  case Icon::Folder:
    return description::Picture::Folder;
  case Icon::File:
    return description::Picture::File;
  default:
    return description::Picture::None;
  }
}

using Measure = std::function<float(std::string_view)>;

// The most whole characters of `text`, at least one, that fit `width` with `after` drawn after
// them.
size_t fitting(std::string_view text, float width, std::string_view after, const Measure &measure) {
  const auto characters = drawing::breaks(text).graphemes;
  size_t first = 1, last = characters.size() - 1;
  while (first < last) {
    auto middle = first + (last - first + 1) / 2;
    if (measure(std::string(text.substr(0, characters[middle])) + std::string(after)) <= width) {
      first = middle;
    } else {
      last = middle - 1;
    }
  }
  return characters[std::min(first, characters.size() - 1)];
}

// A tile's name as it is drawn: its lines, the widest one's width, and whether it was cut short.
struct TileName {
  std::vector<std::string> lines;
  float width = 0;
  bool cut = false;
};

// Broken as a paragraph is. What does not fit the last line is cut off there with an ellipsis.
TileName tileName(std::string_view text, float width, const Measure &measure) {
  TileName result;
  while (!text.empty()) {
    if (measure(text) <= width) {
      result.lines.emplace_back(text);
      break;
    }
    if (result.lines.size() + 1 == kTileLines) {
      auto cut = text.substr(0, fitting(text, width, "\u2026", measure));
      while (cut.ends_with(' ')) {
        cut.remove_suffix(1);
      }
      result.lines.push_back(std::string(cut) + "\u2026");
      result.cut = true;
      break;
    }
    auto line = wrapLines(text, width, measure).front();
    result.lines.emplace_back(line);
    text.remove_prefix(line.size());
    while (text.starts_with(' ') || text.starts_with('\n')) {
      text.remove_prefix(1);
    }
  }
  for (const auto &line : result.lines) {
    result.width = std::max(result.width, measure(line));
  }
  return result;
}

struct TableState : ContextMenuState {
  float offset = 0; // how far the rows are scrolled
  float growth = 0; // the tree's text growth at the last layout, which the rows and header add

  // The contents, selection, selected row's identity and sort the declaration last gave, so a
  // change can scroll to the top or reveal the selection once the table is laid out.
  std::string contents;
  std::optional<size_t> selected;
  std::string identity;
  TableSort sort;
  bool reveal = true;

  // The tiles in view as they were last laid out, from the first to the one after the last, and the
  // one to scroll to the top once they are laid out again in another size.
  std::pair<size_t, size_t> laid;
  std::optional<size_t> top;

  // What a press on the scroll bar holds, how far along the thumb it took hold, and whether a held
  // arrow is under the pointer, as a scroll region's state has.
  ScrollPart part = ScrollPart::None;
  float grab = 0;
  bool sunk = false;

  // The header a press holds, and whether the pointer is still on it.
  std::optional<size_t> header;
  bool headerSunk = false;

  // The column whose divider a press holds, how far right of the divider it took hold, and whether
  // dragging it has changed the column's width.
  std::optional<size_t> divider;
  float dividerGrab = 0;
  bool resized = false;

  // What the pointer was over when it last moved.
  long pointed = kNothing;

  // What typing has looked for, and when the last letter was typed.
  std::string typed;
  std::chrono::steady_clock::time_point typedAt;

  // A press on a row that becomes a drag once the pointer goes far enough from it: the row, where
  // the press was, and whether the drag has been asked for.
  std::optional<size_t> dragFrom;
  float pressX = 0, pressY = 0;
  bool dragged = false;

  // In a table that hears presses first (Table::pressed): the row the last press was on, and
  // whether the press or secondary press being taken has been heard.
  std::optional<size_t> pressedRow;
  bool heard = false;

  // In a table that selects more than one row: the row Shift selects from, the last one pressed or
  // moved to without Shift; and what the release of a press on a row already selected does unless
  // the press became a drag, which is to select that row alone, or with Control, to take it out.
  // In a table whose rows one press opens, the release opens the row.
  std::optional<size_t> anchor;
  enum class Then : uint8_t { Nothing, Only, Drop, Open } then = Then::Nothing;

  // In a table that selects more than one row: a press beside a row's name or on no row, which a
  // drag makes a box selecting every row it touches. Where the press was, across and down the rows
  // as they scroll; what was selected that stays so; and whether the box is drawn.
  struct Box {
    float x = 0, y = 0;
    std::set<size_t> kept;
    bool drawn = false;
  };
  std::optional<Box> box;

  // In a table whose rows close over deleted ones (Table::deleted): how the rows in view were last
  // drawn, each with its identity, index and place; and while they close, how far each is from its
  // place where it started, by identity, and how much of that is left, from 1 to 0.
  struct Drawn {
    struct Row {
      std::string identity;
      size_t index = 0;
      Rect at;
    };
    std::vector<Row> rows;
    std::string contents;
    std::optional<uint64_t> deleted;
    size_t count = 0, across = 0;
    float rowHeight = 0, offset = 0;
    Rect body;
  } drawn;
  std::map<std::string, std::pair<float, float>, std::less<>> away;
  drawing::Transition left;

  // How far from its place a row is drawn.
  std::pair<float, float> shift(std::string_view identity) const {
    auto found = left.moving() ? away.find(identity) : away.end();
    return found == away.end()
               ? std::pair{0.0f, 0.0f}
               : std::pair{found->second.first * left.value, found->second.second * left.value};
  }

  // The row an open context menu is for, where the press that opened it did not select the row.
  std::optional<size_t> menuRow;

  // A drag over the rows: whether a drop there would land, the row or the gap between rows drawn
  // as where it goes, and where the drag is, which held near the top or bottom of the rows scrolls
  // them.
  bool dropping = false;
  std::optional<size_t> dropRow, dropGap;
  float dragY = 0;
};

class TableControl : public ContextMenuControl {
public:
  explicit TableControl(Table table) : table_(std::move(table)) {}

  const Table &table() const { return table_; }

  Role role() const override { return Role::Table; }

  // Only the field in place of a name.
  bool accepts(const Element &child) const override {
    return table_.edit && child.role() == Role::TextField;
  }
  bool enabled(const Element &e) const override { return e.enabled && table_.selected.valid(); }

  // At least one column, each with its own key, and a way to make rows when there are any.
  bool valid(const Element &, std::span<const Element *const>) const override {
    if (table_.columns.empty() || (table_.count && !table_.row)) {
      return false;
    }
    std::set<std::string_view> keys;
    for (const auto &column : table_.columns) {
      if (!keys.insert(column.key).second) {
        return false;
      }
    }
    return true;
  }

  std::unique_ptr<ControlState> created(const Node &) const override {
    auto state = std::make_unique<TableState>();
    state->contents = table_.contents;
    state->selected = table_.selected.get();
    state->anchor = state->selected;
    state->identity = identityOf(state->selected);
    state->sort = table_.sort.get();
    return state;
  }
  // New contents start at the top. A selection the application changed is shown once laid out, as
  // is the selection after the order changes; a selected row that only moved, because rows were
  // shown or hidden above it, leaves the rows where they are.
  void updated(Tree &tree, Node &node, const Element &previous) const override {
    auto &state = *stateOf<TableState>(node);
    const auto &before = static_cast<const TableControl &>(*previous.control).table_;
    // The keyboard goes to a field that appears in place of a name, with its row in view, and comes
    // back once it goes, unless a person has moved it elsewhere.
    if (table_.edit && !before.edit && !node.children.empty()) {
      state.reveal = true;
      tree.focusOn(node.children.front().id);
    } else if (!table_.edit && before.edit && tree.focus().empty()) {
      tree.focusOn(node.id);
    }
    // Tiles of another size keep the first in view at the top, and the selected one in view if it
    // was.
    if (before.tiles && table_.tiles && before.tilePicture != table_.tilePicture) {
      auto [first, last] = state.laid;
      state.top = first;
      auto selected = table_.selected.get();
      state.reveal = state.reveal || (selected && *selected >= first && *selected < last);
    }
    // Rows shown as tiles, or tiles as rows, are laid out anew around the selected one.
    if (before.tiles != table_.tiles) {
      state.offset = 0;
      state.reveal = true;
      state.typed.clear();
      state.header.reset();
      state.divider.reset();
    }
    if (auto sort = table_.sort.get(); sort != state.sort) {
      state.sort = std::move(sort);
      state.reveal = true;
    }
    if (state.contents != table_.contents) {
      // A menu opened on the rows before is no longer about the rows shown.
      if (tree.overlay() == node.id) {
        tree.closeOverlay();
      }
      state.contents = table_.contents;
      state.offset = 0;
      state.reveal = false;
      state.typed.clear();
      // What is selected among them is shown, though it was among those before.
      state.selected.reset();
      state.identity.clear();
    }
    auto selected = table_.selected.get();
    auto identity = identityOf(selected);
    bool same = selected && state.selected && !identity.empty() && identity == state.identity;
    if (!same && (selected != state.selected || identity != state.identity)) {
      state.reveal = true;
      state.anchor = selected;
    } else if (same && state.anchor) {
      // The rows moved with the selected one, and the row Shift selects from moves with them.
      auto moved = static_cast<long long>(*state.anchor) + static_cast<long long>(*selected) -
                   static_cast<long long>(*state.selected);
      state.anchor = moved >= 0 && static_cast<size_t>(moved) < table_.count
                         ? std::optional(static_cast<size_t>(moved))
                         : selected;
    }
    state.selected = selected;
    state.identity = std::move(identity);
    // The rows a box keeps selected are by index, so it ends where the rows change.
    if (before.count != table_.count || before.contents != table_.contents) {
      state.box.reset();
    }
    if (state.header && *state.header >= table_.columns.size()) {
      state.header.reset();
    }
    if (state.divider && *state.divider >= table_.columns.size()) {
      state.divider.reset();
    }
  }

  // Its own, or the one it shares with the tables beside it.
  Id tabStop(Tree &, Node &node) const override {
    if (table_.tabStop.empty()) {
      return node.id;
    }
    auto parent = node.id.rfind('/');
    return parent == Id::npos ? node.id : node.id.substr(0, parent + 1) + table_.tabStop;
  }

  // A header's columns decide how wide it is. Without one, it is as wide as its widest first cell,
  // with the cell's insets, its rule and room for its bar. That asks for every row and measures its
  // text, so it is done only for a table whose width is its content's: one given a width, or a
  // share of its row's, asks only for the rows it shows. Tiles take the width they are given.
  Size measure(const Tree &tree, const Node &node, Constraints) const override {
    float widest = 0;
    if (!table_.header && !table_.tiles && table_.count && tree.measurer() &&
        node.element.width.kind == Length::Kind::Content) {
      for (size_t index = 0; index < table_.count; ++index) {
        auto row = table_.row(index);
        widest = std::max(widest, row.cells.empty() ? 0.0f : tree.measureText(row.cells.front()));
      }
      widest = std::ceil(widest) + 2 * kInset + ScrollBar::kWidth + 2;
    }
    return {widest, 240};
  }

  void arrange(Tree &tree, Node &node) const override {
    auto &state = *stateOf<TableState>(node);
    state.growth = tree.textGrowth();
    auto geometry = geometryOf(node, state.offset);
    if (auto top = std::exchange(state.top, std::nullopt)) {
      geometry = geometryOf(node, static_cast<float>(*top / geometry.across) * geometry.rowHeight);
    }
    state.offset = geometry.offset;
    if (std::exchange(state.reveal, false)) {
      auto wanted = table_.edit ? std::optional(table_.edit->row) : table_.selected.get();
      if (wanted && *wanted < table_.count) {
        show(state, geometry, *wanted);
      }
    }
    if (table_.tiles) {
      state.laid = geometryOf(node, state.offset).shown();
    }
    if (table_.deleted) {
      close(tree, state, geometryOf(node, state.offset));
    }
    if (!table_.edit || node.children.empty()) {
      return;
    }
    auto &field = node.children.front();
    Rect at;
    if (table_.edit->row < table_.count) {
      auto now = geometryOf(node, state.offset);
      at = fieldAt(now, table_.edit->row, tree.preferred(field, now.body.width).height);
    }
    tree.place(field, at, within(node.clip, geometry.body));
  }

  // A cell whose text is cut off, by its column's edge or the rows' right edge, shows it whole in
  // place, from where it starts, in the face it is drawn in. A tile's name that is shows it beneath
  // the tile.
  std::optional<Tip> tip(const Tree &tree, const Node &node, float x, float y) const override {
    const auto &state = *stateOf<TableState>(node);
    auto geometry = geometryOf(node, state.offset);
    if (!geometry.body.contains(x, y) || (geometry.bar.shown && geometry.bar.bar.contains(x, y))) {
      return std::nullopt;
    }
    auto index = geometry.rowAt(x, y);
    if (!index) {
      return std::nullopt;
    }
    if (table_.tiles) {
      auto row = table_.row(*index);
      auto tile = geometry.row(*index);
      auto measure = [&](std::string_view text) { return tree.measureText(text); };
      if (row.cells.empty() ||
          !tileName(row.cells.front(), tile.width - 2 * kTileInset, measure).cut) {
        return std::nullopt;
      }
      auto identity = row.identity.empty() ? std::to_string(*index) : row.identity;
      return Tip{.target = node.id + "#" + identity, .text = row.cells.front(), .anchor = tile};
    }
    std::optional<size_t> c;
    for (size_t each = 0; each < geometry.columns.size() && each < table_.columns.size(); ++each) {
      const auto &span = geometry.columns[each];
      if (x >= span.x && x < span.x + span.width) {
        c = each;
        break;
      }
    }
    if (!c) {
      return std::nullopt;
    }
    auto row = table_.row(*index);
    if (*c >= row.cells.size() || row.cells[*c].empty()) {
      return std::nullopt;
    }
    const auto &column = table_.columns[*c];
    auto r = geometry.row(*index);
    auto cell = cellOf(geometry, r, *c, row);
    auto style = column.numeric ? LabelStyle::Tabular : LabelStyle::Normal;
    auto width = tree.measureStyled(style, row.cells[*c]);
    auto start = textLeft(geometry, *index, *c, row);
    if (column.alignEnd || column.meter) {
      start = cell.x + cell.width - kInset - width;
    }
    auto shownLeft = std::max(cell.x, geometry.body.x);
    auto shownRight = std::min(cell.x + cell.width, geometry.body.x + geometry.body.width);
    if (start >= shownLeft && start + width <= shownRight) {
      return std::nullopt;
    }
    auto identity = row.identity.empty() ? std::to_string(*index) : row.identity;
    return Tip{.target = node.id + "#" + identity + "/" + column.key,
               .text = row.cells[*c],
               .anchor = {start, r.y, std::max(0.0f, shownRight - start), r.height},
               .inPlace = true,
               .style = style};
  }

  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    const auto &colors = p.colors;
    const auto &state = *stateOf<TableState>(node);
    auto geometry = geometryOf(node, state.offset);
    p.box(node.bounds, colors.window);
    auto pointed = shown.pointed ? at(geometry, tree.pointerX(), tree.pointerY()) : kNothing;
    if (headed()) {
      paintHeader(p, state, geometry, shown, pointed);
    }
    paintRows(p, state, geometry, shown, heldRow(tree, node, state, geometry));
    paintField(p, tree, node, geometry);
    if (tree.captured() == node.id && state.box && state.box->drawn) {
      paintBox(p, tree, *state.box, geometry);
    }
    p.scrollBar(geometry.bar, pointed == kBar, state.part, state.sunk);
    // The rule goes over what is inside it, which starts a unit in: at a fractional scale that
    // unit and the rule's whole device pixels round differently, and a selected row would cover
    // part of a rule drawn first.
    p.ring(node.bounds, colors.shadow, colors.shadow);
  }

  // A press on a row selects it, and a second press on the selected row in quick succession opens
  // it. A press on a divider takes hold of it until the release. A press on a header holds it until
  // the release, which sorts by its column if the pointer is still on it. A press on the bar works
  // as a scroll region's does.
  Grip press(Tree &tree, Node &node, const PointerPress &press) const override {
    auto &state = *stateOf<TableState>(node);
    auto geometry = geometryOf(node, state.offset);
    state.part = ScrollPart::None;
    state.sunk = false;
    state.header.reset();
    state.divider.reset();
    state.dragFrom.reset();
    state.box.reset();
    const bool heard = std::exchange(state.heard, false);
    if (geometry.bar.shown && geometry.bar.bar.contains(press.x, press.y)) {
      state.part = geometry.bar.at(press.x, press.y);
      if (state.part == ScrollPart::Thumb) {
        state.grab = press.y - geometry.bar.thumb.y;
      } else {
        state.sunk = state.part == ScrollPart::Up || state.part == ScrollPart::Down;
        step(tree, node);
      }
      return Grip::Capture;
    }
    if (auto column = resizable() ? geometry.dividerAt(press.x, press.y) : std::nullopt) {
      const auto &span = geometry.columns[*column];
      state.divider = column;
      state.dividerGrab = press.x - (span.x + span.width);
      state.resized = false;
      return Grip::Capture;
    }
    if (auto column = geometry.headerAt(press.x, press.y)) {
      state.header = column;
      state.headerSunk = true;
      return Grip::Capture;
    }
    if (!geometry.body.contains(press.x, press.y)) {
      return Grip::Taken;
    }
    auto index = geometry.rowAt(press.x, press.y);
    if (table_.pressed.valid() && !heard) {
      auto last = std::exchange(state.pressedRow, index);
      if (press.clicks == 2 && (!press.focused || last != index)) {
        return Grip::Taken;
      }
      auto *now = hear(tree, node);
      return now ? now->element.control->press(tree, *now, press) : Grip::Taken;
    }
    // A press on a triangle opens or closes its row, and leaves the selection alone.
    if (index && table_.outline) {
      auto row = table_.row(*index);
      if (row.disclosure != Disclosure::None &&
          geometry.disclosure(*index, row.depth).contains(press.x, press.y)) {
        disclose(*index, row.disclosure == Disclosure::Closed);
        return Grip::Taken;
      }
    }
    if ((!index && table_.keepSelection) || heading(index)) {
      return Grip::Taken;
    }
    bool again = index && press.clicks == 2 && table_.selected.get() == index;
    state.then = TableState::Then::Nothing;
    // A row one press opens is held until the release, which opens it unless it was dragged.
    if (table_.openOnPress) {
      if (!index) {
        return Grip::Taken;
      }
      state.then = TableState::Then::Open;
      state.dragFrom = index;
      state.pressX = press.x;
      state.pressY = press.y;
      state.dragged = false;
      return Grip::Capture;
    }
    // Beside and below the rows, a drag from the press makes a box, and the press alone selects
    // nothing unless it adds to what is selected.
    if (multiple() && !index) {
      bool adds = press.extend || press.toggle;
      auto kept = adds ? table_.selection.get() : std::set<size_t>();
      if (!adds) {
        select(tree, node, index);
      }
      state.box = boxAt(geometry, press, std::move(kept));
      return Grip::Capture;
    }
    if (multiple() && index && !again) {
      return pressMany(tree, node, press, *index, !named(tree, geometry, *index, press.x));
    }
    // A row that can be dragged holds the pointer until the release, in case it moves far enough.
    if (index && !again && table_.drag) {
      state.dragFrom = index;
      state.pressX = press.x;
      state.pressY = press.y;
      state.dragged = false;
      select(tree, node, index);
      return Grip::Capture;
    }
    auto opened = again ? node.element.action : Action{};
    select(tree, node, index);
    opened.invoke();
    return Grip::Taken;
  }
  bool drag(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<TableState>(node);
    auto geometry = geometryOf(node, state.offset);
    if (state.box) {
      return stretch(state, geometry, x, y);
    }
    if (state.dragFrom) {
      if (!state.dragged && (std::abs(x - state.pressX) >= Tree::kDragThreshold ||
                             std::abs(y - state.pressY) >= Tree::kDragThreshold)) {
        state.dragged = true;
        if (*state.dragFrom < table_.count && table_.drag) {
          if (auto out = table_.drag(*state.dragFrom)) {
            // The icon keeps where the press was on the row's picture. A tile's picture is larger
            // than the icon, which is held by its middle.
            if (table_.tiles) {
              out->hotspotX = out->hotspotY = kPicture / 2;
            } else {
              auto r = geometry.row(*state.dragFrom);
              out->hotspotX = state.pressX - pictureLeft(geometry, *state.dragFrom);
              out->hotspotY = state.pressY - r.y;
            }
            tree.requestDrag(std::move(*out));
            // Whatever the release was to do to the row is not to happen once it is dragged.
            return std::exchange(state.then, TableState::Then::Nothing) == TableState::Then::Open;
          }
        }
      }
      // A row that opens on the release shows whether the pointer is still on it.
      return state.then == TableState::Then::Open;
    }
    if (state.divider) {
      return resize(tree, node, state, geometry, x);
    }
    if (state.header) {
      bool sunk = geometry.headerAt(x, y) == state.header;
      return std::exchange(state.headerSunk, sunk) != sunk;
    }
    if (state.part == ScrollPart::Thumb) {
      float travel = geometry.bar.channel.height - geometry.bar.thumb.height;
      if (travel > 0) {
        float along = std::clamp(y - state.grab - geometry.bar.channel.y, 0.0f, travel);
        state.offset = along / travel * (geometry.content() - geometry.body.height);
        tree.relayout();
      }
      return true;
    }
    bool sunk = onArrow(tree, state, geometry);
    return std::exchange(state.sunk, sunk) != sunk;
  }
  bool release(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<TableState>(node);
    state.part = ScrollPart::None;
    state.sunk = false;
    // What a box selected is told once it is let go.
    if (auto box = std::exchange(state.box, std::nullopt); box && box->drawn) {
      state.anchor = table_.selected.get();
      auto changed = table_.selectionChanged;
      changed.invoke();
      return true;
    }
    if (auto row = std::exchange(state.dragFrom, std::nullopt)) {
      auto then = std::exchange(state.then, TableState::Then::Nothing);
      bool dragged = std::exchange(state.dragged, false);
      if (then == TableState::Then::Open) {
        // selectionChanged may rebuild the tree, which replaces this control and its node.
        if (geometryOf(node, state.offset).rowAt(x, y) == row) {
          auto opened = node.element.action;
          select(tree, node, *row);
          opened.invoke();
        }
        return true;
      }
      if (dragged || *row >= table_.count) {
        return false;
      }
      if (then == TableState::Then::Only) {
        return select(tree, node, *row);
      }
      if (then == TableState::Then::Drop) {
        return unselect(tree, node, *row);
      }
      return false;
    }
    if (state.divider) {
      state.divider.reset();
      if (std::exchange(state.resized, false)) {
        auto resized = table_.resized;
        resized.invoke();
      }
      return true;
    }
    auto header = std::exchange(state.header, std::nullopt);
    if (!header || geometryOf(node, state.offset).headerAt(x, y) != header) {
      return true;
    }
    // Pressing the column it is sorted by turns the order around; another sorts by that column,
    // ascending, or descending if its cells are numbers.
    const auto &column = table_.columns[*header];
    auto now = table_.sort.get();
    sort(tree, node, {column.key, now.column == column.key ? !now.descending : column.numeric});
    return true;
  }
  bool sort(Tree &, Node &, const description::Order &order) const override {
    if (std::ranges::find(table_.columns, order.column, &TableColumn::key) ==
        table_.columns.end()) {
      return false;
    }
    table_.sort.set({order.column, order.descending});
    auto sorted = table_.sorted;
    sorted.invoke();
    return true;
  }
  bool moved(Tree &, Node &node, float x, float y) const override {
    auto &state = *stateOf<TableState>(node);
    auto pointed = at(geometryOf(node, state.offset), x, y);
    return std::exchange(state.pointed, pointed) != pointed;
  }
  bool repeating(const Tree &tree, const Node &node) const override {
    if (ContextMenuControl::repeating(tree, node)) {
      return true;
    }
    const auto &state = *stateOf<TableState>(node);
    if (edge(tree, node, state, geometryOf(node, state.offset)) != 0) {
      return true;
    }
    auto part = state.part;
    return part != ScrollPart::None && part != ScrollPart::Thumb;
  }
  bool repeat(Tree &tree, Node &node) const override {
    if (menuOf(node)) {
      return ContextMenuControl::repeat(tree, node);
    }
    auto &state = *stateOf<TableState>(node);
    auto geometry = geometryOf(node, state.offset);
    if (auto direction = edge(tree, node, state, geometry)) {
      bool scrolled = by(tree, node, static_cast<float>(direction) * lineOf(geometry));
      if (state.box) {
        stretch(state, geometryOf(node, state.offset), tree.pointerX(), tree.pointerY());
      }
      return scrolled;
    }
    if (state.part == ScrollPart::Up || state.part == ScrollPart::Down) {
      return onArrow(tree, state, geometry) && step(tree, node);
    }
    return geometry.bar.channel.contains(tree.pointerX(), tree.pointerY()) &&
           geometry.bar.at(tree.pointerX(), tree.pointerY()) == state.part && step(tree, node);
  }

  // A two-headed arrow over a divider and while one is held.
  std::string_view cursor(const Tree &tree, const Node &node) const override {
    const auto *state = stateOf<TableState>(node);
    if (!state || !resizable()) {
      return icons::cursors::kArrow;
    }
    bool over = state->divider ||
                geometryOf(node, state->offset).dividerAt(tree.pointerX(), tree.pointerY());
    return over ? icons::cursors::kResizeEw : icons::cursors::kArrow;
  }

  // A secondary press on the rows selects the row under it, or none below them, and opens the
  // declared menu at the pointer. On a row already among several selected, it keeps them, and where
  // one press opens a row it selects nothing, and the row is drawn chosen while the menu is open.
  // selectionChanged may rebuild the tree, which replaces this control and its node, so the menu is
  // opened on the node there afterward.
  bool context(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<TableState>(node);
    auto geometry = geometryOf(node, state.offset);
    const bool heard = std::exchange(state.heard, false);
    if (!table_.menu || !geometry.body.contains(x, y) ||
        (geometry.bar.shown && geometry.bar.bar.contains(x, y))) {
      return false;
    }
    if (table_.pressed.valid() && !heard) {
      auto *now = hear(tree, node);
      return now && now->element.control->context(tree, *now, x, y);
    }
    auto row = geometry.rowAt(x, y);
    auto id = node.id;
    auto menu = table_.menu;
    state.menuRow.reset();
    if (table_.openOnPress) {
      state.menuRow = heading(row) ? std::nullopt : row;
    } else if (row && multiple() && isSelected(*row)) {
      choose(tree, node, row, table_.selection.get());
    } else if (!heading(row)) {
      select(tree, node, row);
    }
    auto items = menu(row);
    if (auto *now = tree.node(id); now && !items.empty()) {
      openMenu(tree, *now, x, y, std::move(items));
    }
    return true;
  }

  // A middle press on a row asks to open it aside.
  bool aside(Tree &, Node &node, float x, float y) const override {
    auto row = geometryOf(node, stateOf<TableState>(node)->offset).rowAt(x, y);
    if (!table_.aside || !row || heading(row)) {
      return false;
    }
    auto aside = table_.aside;
    aside(*row);
    return true;
  }

  static TableSpot spotAt(const TableGeometry &geometry, float x, float y) {
    auto row = geometry.rowAt(x, y);
    auto rows = (y - geometry.body.y + geometry.offset) / geometry.rowHeight;
    bool near = std::abs(rows - std::round(rows)) < 0.25f;
    return {.row = row, .gap = geometry.gapAt(y), .between = !row || near};
  }

  // A drag over the rows asks the declaration what a drop there would do, and draws the row or the
  // gap it names as where the drop goes. The header and the bar take no drops.
  uint8_t dragOver(Tree &, Node &node, float x, float y, const DragOffer &offer,
                   bool &changed) const override {
    auto &state = *stateOf<TableState>(node);
    auto geometry = geometryOf(node, state.offset);
    TableDrop answer;
    if (table_.dropping && geometry.body.contains(x, y) &&
        !(geometry.bar.shown && geometry.bar.bar.contains(x, y))) {
      answer = table_.dropping(spotAt(geometry, x, y), offer);
      if (!window::singleDrag(answer.action) || !(answer.action & offer.actions)) {
        answer = {};
      }
    }
    bool dropping = answer.action != window::kDragNone;
    auto row = dropping && answer.row && *answer.row < table_.count ? answer.row : std::nullopt;
    auto gap = dropping && answer.gap && *answer.gap <= table_.count ? answer.gap : std::nullopt;
    changed = state.dropping != dropping || state.dropRow != row || state.dropGap != gap;
    state.dropping = dropping;
    state.dropRow = row;
    state.dropGap = gap;
    state.dragY = y;
    return answer.action;
  }
  bool dragLeave(Tree &, Node &node) const override {
    auto &state = *stateOf<TableState>(node);
    state.dropRow.reset();
    state.dropGap.reset();
    return std::exchange(state.dropping, false);
  }
  bool drop(Tree &, Node &node, float x, float y, uint8_t action,
            std::vector<window::ClipboardItem> items) const override {
    auto &state = *stateOf<TableState>(node);
    auto geometry = geometryOf(node, state.offset);
    auto at = spotAt(geometry, x, y);
    state.dropping = false;
    state.dropRow.reset();
    state.dropGap.reset();
    if (table_.dropped) {
      auto dropped = table_.dropped;
      dropped(at, action, std::move(items));
    }
    return true;
  }

  // The arrows, the page keys, Home and End move the selection, starting from the first row when
  // there is none, and end what typing was looking for; with Shift, in a table that selects more
  // than one row, they select the rows from the anchor to the one they reach. In an outline, Right
  // shows the rows beneath the selected one, or moves into them when they are shown, and Left hides
  // them, or moves out to the row it is beneath. Among tiles, Up, Down and the page keys keep to
  // the tile's column, and Left and Right move by a tile.
  //
  // While a name is edited, what the field has no use for goes nowhere else, but Escape, which ends
  // that, and a space, which is typed in it once nothing has taken its key.
  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    if (table_.edit) {
      if (press.key == Key::Escape) {
        auto canceled = table_.edit->canceled;
        canceled.invoke();
      }
      return press.key != Key::Space || press.control;
    }
    if (press.control || table_.count == 0) {
      return false;
    }
    auto &state = *stateOf<TableState>(node);
    state.typed.clear();
    if (table_.outline && (press.key == Key::Right || press.key == Key::Left)) {
      return outlineKey(tree, node, press.key == Key::Right);
    }
    auto geometry = geometryOf(node, state.offset);
    const auto across = geometry.across;
    auto page = std::max<size_t>(1, static_cast<size_t>(geometry.body.height / geometry.rowHeight));
    page = (page > 1 ? page - 1 : 1) * across;
    auto current = table_.selected.get();
    bool none = !current || *current >= table_.count;
    auto from = none ? 0 : *current;
    size_t last = table_.count - 1;
    size_t target = 0;
    switch (press.key) {
    case Key::Up:
      target = from >= across ? from - across : from;
      break;
    case Key::Down:
      // To the last of a last row that is not full.
      target = from / across == last / across ? from : std::min(last, from + across);
      break;
    case Key::PageUp:
      target = from >= page ? from - page : from % across;
      break;
    case Key::PageDown:
      target = std::min(last, from + page);
      break;
    case Key::Home:
      target = 0;
      break;
    case Key::End:
      target = last;
      break;
    case Key::Left:
    case Key::Right:
      if (!table_.tiles) {
        return false;
      }
      target =
          press.key == Key::Right ? std::min(last, from + 1) : from - std::min<size_t>(from, 1);
      break;
    default:
      return false;
    }
    // With nothing selected, the arrows and page keys start from the first.
    if (none && press.key != Key::End) {
      target = 0;
    }
    if (multiple() && press.shift) {
      extend(tree, node, target, false);
      return true;
    }
    bool forward = press.key == Key::Down || press.key == Key::PageDown || press.key == Key::Home ||
                   press.key == Key::Right || none;
    if (auto row = choosable(target, forward)) {
      select(tree, node, *row);
    }
    return true;
  }

  // Super+A selects every row, in a table that selects more than one.
  bool selectAll(Tree &tree, Node &node) const override {
    if (!multiple() || table_.count == 0) {
      return false;
    }
    std::set<size_t> rows;
    for (size_t index = 0; index < table_.count; ++index) {
      rows.insert(rows.end(), index);
    }
    auto current = table_.selected.get();
    choose(tree, node, current && *current < table_.count ? *current : 0, std::move(rows));
    return true;
  }

  // Typing selects the next row whose first cell begins with what was typed, or if none does, the
  // next that holds it, ignoring case. Letters typed within a second of each other add up to one
  // name; the same letter again moves to the next row found by it.
  bool text(Tree &tree, Node &node, std::string_view value) const override {
    auto &state = *stateOf<TableState>(node);
    if (table_.count == 0) {
      return false;
    }
    auto now = std::chrono::steady_clock::now();
    if (now - state.typedAt > kTypeahead) {
      state.typed.clear();
    }
    state.typedAt = now;
    if (state.typed.empty() && value == " ") {
      return false;
    }
    state.typed += value;
    bool repeated = state.typed.size() % value.size() == 0;
    for (size_t at = 0; repeated && at < state.typed.size(); at += value.size()) {
      repeated =
          filesystem::sameName(std::string_view(state.typed).substr(at, value.size()), value);
    }
    auto sought = repeated ? std::string(value) : state.typed;
    auto current = table_.selected.get();
    bool none = !current || *current >= table_.count;
    // A new search may stay on the selected row; one letter, or the same one again, moves on.
    size_t start = none ? 0 : (repeated ? *current + 1 : *current);
    std::optional<size_t> holding;
    for (size_t k = 0; k < table_.count; ++k) {
      auto index = (start + k) % table_.count;
      auto row = table_.row(index);
      if (row.heading || row.cells.empty()) {
        continue;
      }
      if (filesystem::nameBegins(row.cells.front(), sought)) {
        return select(tree, node, index);
      }
      if (!holding && filesystem::nameHolds(row.cells.front(), sought)) {
        holding = index;
      }
    }
    return holding && select(tree, node, *holding);
  }
  void interrupted(Tree &, Node &node) const override { stateOf<TableState>(node)->typed.clear(); }

  std::optional<bool> wheel(Tree &tree, Node &node, float distance) const override {
    return table_.scrolls ? std::optional(by(tree, node, distance)) : std::nullopt;
  }

  // Enter opens the selected row.
  bool enters(const Element &e, bool focused) const override { return focused && e.action.valid(); }
  void activate(Tree &, Node &node) const override {
    if (auto selected = table_.selected.get(); selected && *selected < table_.count) {
      auto opened = node.element.action;
      opened.invoke();
    }
  }

  // Its name is its label, its value the selected row's first cell, and its range the rows, which
  // `rows` gives under the columns and order here.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    auto selected = table_.selected.get();
    if (selected && *selected < table_.count) {
      auto row = table_.row(*selected);
      result.value = row.cells.empty() ? std::string() : row.cells.front();
      result.current = static_cast<float>(*selected);
    }
    result.maximum = static_cast<float>(table_.count);
    result.settable = result.enabled;
    if (result.focusable) {
      result.actions = {Act::Focus, Act::Activate, Act::Increment, Act::Decrement};
      if (table_.outline) {
        result.actions.insert(result.actions.end(), {Act::Expand, Act::Collapse});
      }
    }
    auto &described = result.table.emplace();
    for (const auto &column : table_.columns) {
      described.columns.push_back({.key = column.key,
                                   .title = column.title,
                                   .alignEnd = column.alignEnd,
                                   .numeric = column.numeric,
                                   .meter = column.meter});
    }
    auto sort = table_.sort.get();
    described.order = {sort.column, sort.descending};
    described.sorts = result.enabled && headed() && table_.sort.valid();
    described.count = table_.count;
    return result;
  }

  std::vector<description::Row> rows(const Tree &, const Node &, size_t first,
                                     size_t count) const override {
    std::vector<description::Row> result;
    auto selected = table_.selected.get();
    auto selection = table_.selection.get();
    for (auto index = first; index < table_.count && result.size() < count; ++index) {
      auto row = table_.row(index);
      row.cells.resize(table_.columns.size());
      result.push_back({.cells = std::move(row.cells),
                        .values = std::move(row.values),
                        .identity = std::move(row.identity),
                        .picture = pictureOf(row.icon),
                        .depth = row.depth,
                        .disclosure = row.disclosure,
                        .selected = selected == index || selection.contains(index)});
    }
    return result;
  }
  // Selects the first row whose first cell is `value`, as its value reports it, and shows it.
  bool set(Tree &tree, Node &node, std::string_view value) const override {
    for (size_t index = 0; index < table_.count; ++index) {
      auto row = table_.row(index);
      if (!row.heading && !row.cells.empty() && row.cells.front() == value) {
        select(tree, node, index);
        return true;
      }
    }
    return false;
  }
  bool act(Tree &tree, Node &node, Act act) const override {
    if (!enabled(node.element)) {
      return false;
    }
    switch (act) {
    case Act::Activate:
      activate(tree, node);
      return true;
    case Act::Increment:
      return key(tree, node, {table_.tiles ? Key::Right : Key::Down});
    case Act::Decrement:
      return key(tree, node, {table_.tiles ? Key::Left : Key::Up});
    case Act::Expand:
    case Act::Collapse: {
      // The rows beneath the selected one, where they are hidden or shown.
      auto open = act == Act::Expand;
      auto selected = table_.selected.get();
      if (!table_.outline || !selected || *selected >= table_.count ||
          table_.row(*selected).disclosure != (open ? Disclosure::Closed : Disclosure::Open)) {
        return false;
      }
      disclose(*selected, open);
      return true;
    }
    default:
      return false;
    }
  }

  // The rows and header grow with the text the tree was last laid out with.
  TableGeometry geometryOf(const Node &node, float offset) const {
    TableGeometry result;
    const auto *state = stateOf<TableState>(node);
    float growth = state ? state->growth : 0;
    result.rowHeight = table_.rowHeight > 0 ? table_.rowHeight : TableGeometry::kRow + growth;
    auto inner = inset(node.bounds, 1);
    float header = table_.rowHeight > 0 ? table_.rowHeight : TableGeometry::kHeader + growth;
    header = headed() ? std::min(header, inner.height) : 0;
    result.header = {inner.x, inner.y, inner.width, header};
    result.body = {inner.x, inner.y + header, inner.width, inner.height - header};
    result.count = table_.count;
    if (table_.tiles) {
      // As many across as fit beside the bar, sharing what is left over. Their number does not
      // depend on whether the bar is shown, which depends on it.
      float room = std::max(1.0f, inner.width - (table_.scrolls ? ScrollBar::kWidth : 0));
      result.tilePicture = table_.tilePicture;
      result.rowHeight =
          TableGeometry::kTileAround + table_.tilePicture + static_cast<float>(kTileLines) * growth;
      float least = std::max(TableGeometry::kTileWidth + 6 * growth,
                             table_.tilePicture + 2 * TableGeometry::kTileBeside);
      result.across = std::max<size_t>(1, static_cast<size_t>(room / least));
      result.tileWidth = std::max(1.0f, std::floor(room / static_cast<float>(result.across)));
    }
    float content = result.content();
    if (table_.scrolls) {
      result.offset = std::clamp(offset, 0.0f, std::max(0.0f, content - result.body.height));
      result.bar = ScrollBar::in(result.body, content, result.offset);
    }

    // The fixed columns first, then what is left shared among the fills by weight. Fixed columns
    // that overflow what the fills' least widths leave are shrunk in proportion.
    float available = std::max(0.0f, inner.width - (scrollRoom(result) ? ScrollBar::kWidth : 0));
    float fixed = 0, weights = 0, least = 0;
    auto lengths = this->lengths();
    for (const auto &column : lengths) {
      if (column.width.kind == Length::Kind::Fixed) {
        fixed += column.width.clamp(column.width.value);
      } else {
        weights += column.width.kind == Length::Kind::Fill ? std::max(0.0f, column.width.value) : 1;
        least += column.width.minimum;
      }
    }
    float room = std::max(0.0f, available - least);
    float squeeze = fixed > room ? room / fixed : 1;
    float share = weights > 0 ? std::max(0.0f, available - fixed * squeeze) / weights : 0;
    float x = inner.x;
    for (const auto &column : lengths) {
      float width = 0;
      if (column.width.kind == Length::Kind::Fixed) {
        width = column.width.clamp(column.width.value) * squeeze;
      } else {
        float weight =
            column.width.kind == Length::Kind::Fill ? std::max(0.0f, column.width.value) : 1;
        width = std::min(column.width.clamp(share * weight), available);
      }
      result.columns.push_back({x, inner.y, width, inner.height});
      x += width;
    }
    return result;
  }

private:
  // For a frame about to be drawn: starts the rows left closing the gap where some were deleted
  // since the last one, moves those already closing on, and keeps how they are to be drawn.
  // Scrolled, or in another size, they are in their places.
  void close(Tree &tree, TableState &state, const TableGeometry &geometry) const {
    if (!tree.now()) {
      return;
    }
    const auto time = *tree.now();
    auto was = std::move(state.drawn);
    auto &now = state.drawn = {{},
                               table_.contents,
                               table_.deleted,
                               table_.count,
                               geometry.across,
                               geometry.rowHeight,
                               geometry.offset,
                               geometry.body};
    auto [first, last] = geometry.shown();
    for (auto index = first; index < last; ++index) {
      now.rows.push_back({table_.row(index).identity, index, geometry.row(index)});
    }

    bool alike = time != 0 && now.contents == was.contents && now.body == was.body &&
                 now.across == was.across && now.rowHeight == was.rowHeight && !table_.edit;
    if (alike && now.deleted != was.deleted && now.count < was.count) {
      state.away = apart(was, now, geometry);
      state.left.set(state.away.empty() ? 0 : 1);
      state.left.to(0, time, kClosing);
    } else if (!alike || now.count != was.count || now.offset != was.offset) {
      state.left.set(0);
    }
    state.left.sample(time);
    if (!state.left.moving()) {
      state.away.clear();
      return;
    }
    for (auto &row : now.rows) {
      auto [x, y] = state.shift(row.identity);
      row.at.x += x;
      row.at.y += y;
    }
    tree.animate();
  }

  // How far each row in view was drawn from where it is now. One that was not in view came from
  // after the last that was, or if it is above any of those, moves as the row before it does. None
  // if none of them were in view.
  static std::map<std::string, std::pair<float, float>, std::less<>>
  apart(const TableState::Drawn &was, const TableState::Drawn &now, const TableGeometry &geometry) {
    std::map<std::string_view, const TableState::Drawn::Row *> before;
    for (const auto &row : was.rows) {
      before.emplace(row.identity, &row);
    }
    auto found = [&before](const TableState::Drawn::Row &row) {
      auto at = row.identity.empty() ? before.end() : before.find(row.identity);
      return at == before.end() ? nullptr : at->second;
    };
    std::map<std::string, std::pair<float, float>, std::less<>> away;
    std::optional<size_t> known;
    for (const auto &row : now.rows) {
      known = found(row) ? std::optional(row.index) : known;
    }
    if (!known) {
      return away;
    }
    size_t skipped = 0;
    for (const auto &row : now.rows) {
      Rect from;
      if (const auto *drawn = found(row)) {
        from = drawn->at;
        skipped = drawn->index - std::min(drawn->index, row.index);
      } else {
        if (row.index > *known) {
          skipped = std::max(skipped, was.rows.back().index + 1 -
                                          std::min(was.rows.back().index + 1, row.index));
        }
        from = geometry.row(row.index + skipped);
        from.y += geometry.offset - was.offset;
      }
      if (from.x != row.at.x || from.y != row.at.y) {
        away[row.identity] = {from.x - row.at.x, from.y - row.at.y};
      }
    }
    return away;
  }

  // Tells the application a press has begun, before it selects anything. That may rebuild the tree,
  // which replaces this control, so the press goes on with the table there afterward, or none.
  Node *hear(Tree &tree, Node &node) const {
    auto id = node.id;
    auto pressed = table_.pressed;
    stateOf<TableState>(node)->heard = true;
    pressed.invoke();
    return tree.node(id);
  }

  // Tiles have no header.
  bool headed() const { return table_.header && !table_.tiles; }

  // A header's columns keep their place whether or not the bar is shown. A list box's one column
  // takes the whole width while it has no bar.
  bool scrollRoom(const TableGeometry &geometry) const {
    return table_.scrolls && (headed() || geometry.bar.shown);
  }

  bool resizable() const { return table_.widths.valid() && !table_.tiles; }

  // Whether more than one row may be selected, and whether a row is.
  bool multiple() const { return table_.selection.valid(); }
  bool isSelected(size_t index) const {
    return table_.selected.get() == index || (multiple() && table_.selection.get().contains(index));
  }
  // Whether the row at an index is a title over those after it.
  bool heading(std::optional<size_t> index) const {
    return index && *index < table_.count && table_.row(*index).heading;
  }
  // The row at `index`, or for a heading, the nearest row a person can select on the way the
  // selection is moving, or else the other way.
  std::optional<size_t> choosable(size_t index, bool forward) const {
    for (bool onward : {forward, !forward}) {
      for (auto at = index; at < table_.count; onward ? ++at : --at) {
        if (!heading(at)) {
          return at;
        }
      }
    }
    return std::nullopt;
  }
  size_t selectedCount() const {
    auto rows = table_.selection.get();
    if (auto current = table_.selected.get()) {
      rows.insert(*current);
    }
    return rows.size();
  }

  // A press on a row of a table that selects more than one: Shift selects from the anchor to it,
  // Control adds it, and on a row already selected, the release decides, so that what is selected
  // can be dragged. The anchor moves to a row pressed without Shift. A press is held until its
  // release when the rows can be dragged, or `beside` the row's name, where a drag makes a box, or
  // the release has something to do. selectionChanged may rebuild the tree, which keeps the state
  // but replaces this control.
  Grip pressMany(Tree &tree, Node &node, const PointerPress &press, size_t index,
                 bool beside) const {
    auto &state = *stateOf<TableState>(node);
    using Then = TableState::Then;
    bool draggable = beside || table_.drag;
    if (beside) {
      state.box = boxAt(geometryOf(node, state.offset), press,
                        press.toggle ? table_.selection.get() : std::set<size_t>());
    }
    if (press.extend) {
      extend(tree, node, index, press.toggle);
      if (beside) {
        state.box->kept = table_.selection.get();
      }
    } else if (isSelected(index) && (press.toggle || selectedCount() > 1)) {
      state.then = press.toggle ? Then::Drop : Then::Only;
      state.anchor = index;
      choose(tree, node, index, table_.selection.get());
    } else if (press.toggle) {
      auto rows = table_.selection.get();
      rows.insert(index);
      state.anchor = index;
      choose(tree, node, index, std::move(rows));
    } else {
      select(tree, node, index);
    }
    if (!draggable && state.then == Then::Nothing) {
      return Grip::Taken;
    }
    state.dragFrom = index;
    state.pressX = press.x;
    state.pressY = press.y;
    state.dragged = false;
    return Grip::Capture;
  }

  // Whether a point across row `index` is on its picture or name, rather than beside them. A tile
  // is pointed at only within itself.
  bool named(const Tree &tree, const TableGeometry &geometry, size_t index, float x) const {
    if (table_.tiles || geometry.columns.empty()) {
      return true;
    }
    auto row = table_.row(index);
    auto name = textLeft(geometry, index, 0, row);
    auto width = row.cells.empty() ? 0 : tree.measureText(row.cells.front());
    const auto &column = geometry.columns.front();
    return x >= pictureLeft(geometry, index) &&
           x < std::min(name + width + kInset, column.x + column.width);
  }

  // A box from a press, across and down the rows as they scroll.
  static TableState::Box boxAt(const TableGeometry &geometry, const PointerPress &press,
                               std::set<size_t> kept) {
    return {.x = press.x - geometry.body.x,
            .y = press.y - geometry.body.y + geometry.offset,
            .kept = std::move(kept)};
  }

  // The rows a box drawn to a point touches, from its press.
  std::set<size_t> touched(const TableState::Box &box, const TableGeometry &geometry, float x,
                           float y) const {
    const auto &body = geometry.body;
    const float top = std::max(0.0f, std::min(box.y, y - body.y + geometry.offset));
    const float bottom = std::max(box.y, y - body.y + geometry.offset);
    const float left = std::min(box.x, x - body.x), right = std::max(box.x, x - body.x);
    std::set<size_t> rows;
    auto first = static_cast<size_t>(top / geometry.rowHeight) * geometry.across;
    for (auto index = first; index < table_.count; ++index) {
      auto r = geometry.row(index);
      if (table_.tiles) {
        r = inset(r, kTileMargin);
      }
      const float rowTop = r.y - body.y + geometry.offset, rowLeft = r.x - body.x;
      if (rowTop > bottom) {
        break;
      }
      if (rowTop + r.height > top && rowLeft <= right && rowLeft + r.width > left) {
        rows.insert(rows.end(), index);
      }
    }
    return rows;
  }

  // Draws a box to a point, once that is far enough from its press, selecting what it touches along
  // with what it keeps, and with the keyboard on the row it touched last. The rows stay where they
  // are, and the application is told once it is let go.
  bool stretch(TableState &state, const TableGeometry &geometry, float x, float y) const {
    auto &box = *state.box;
    const float down = y - geometry.body.y + geometry.offset;
    if (!box.drawn && std::abs(x - geometry.body.x - box.x) < Tree::kDragThreshold &&
        std::abs(down - box.y) < Tree::kDragThreshold) {
      return false;
    }
    box.drawn = true;
    state.dragFrom.reset();
    state.then = TableState::Then::Nothing;
    auto rows = touched(box, geometry, x, y);
    std::optional<size_t> current;
    if (!rows.empty()) {
      current = down < box.y ? *rows.begin() : *rows.rbegin();
    } else if (!box.kept.empty()) {
      current = *box.kept.begin();
    }
    rows.insert(box.kept.begin(), box.kept.end());
    table_.selection.set(std::move(rows));
    table_.selected.set(current);
    state.selected = current;
    state.identity = identityOf(current);
    return true;
  }

  // Selects the rows from the anchor to `index`, alongside those selected when `keep`, with
  // `index` the row the keyboard is on.
  void extend(Tree &tree, Node &node, size_t index, bool keep) const {
    auto &state = *stateOf<TableState>(node);
    if (!state.anchor || *state.anchor >= table_.count) {
      auto current = table_.selected.get();
      state.anchor = current && *current < table_.count ? *current : index;
    }
    auto rows = keep ? table_.selection.get() : std::set<size_t>();
    for (auto row = std::min(index, *state.anchor); row <= std::max(index, *state.anchor); ++row) {
      rows.insert(row);
    }
    choose(tree, node, index, std::move(rows));
  }

  // Takes a row out of the selection; the keyboard moves to the selected row after it, or else
  // before it, or to none.
  bool unselect(Tree &tree, Node &node, size_t index) const {
    auto rows = table_.selection.get();
    rows.erase(index);
    std::optional<size_t> current;
    if (auto after = rows.lower_bound(index); after != rows.end()) {
      current = *after;
    } else if (!rows.empty()) {
      current = *rows.rbegin();
    }
    return choose(tree, node, current, std::move(rows));
  }

  std::string identityOf(std::optional<size_t> index) const {
    return index && *index < table_.count ? table_.row(*index).identity : std::string();
  }

  // Asks the application to show or hide the rows beneath a row.
  void disclose(size_t index, bool open) const {
    if (table_.disclose && table_.selected.valid()) {
      auto disclose = table_.disclose;
      disclose(index, open);
    }
  }

  bool outlineKey(Tree &tree, Node &node, bool right) const {
    auto current = table_.selected.get();
    if (!current || *current >= table_.count) {
      return false;
    }
    auto index = *current;
    auto row = table_.row(index);
    if (right) {
      if (row.disclosure == Disclosure::Closed) {
        disclose(index, true);
        return true;
      }
      if (row.disclosure == Disclosure::Open && index + 1 < table_.count &&
          table_.row(index + 1).depth > row.depth) {
        return select(tree, node, index + 1);
      }
      return false;
    }
    if (row.disclosure == Disclosure::Open) {
      disclose(index, false);
      return true;
    }
    for (auto above = index; row.depth > 0 && above-- > 0;) {
      if (table_.row(above).depth < row.depth) {
        return select(tree, node, above);
      }
    }
    return false;
  }

  // The columns with the widths dragging has given them in place of those declared: fixed, and no
  // narrower than kNarrowest.
  std::vector<TableColumn> lengths() const {
    auto result = table_.columns;
    auto widths = table_.widths.get();
    for (auto &column : result) {
      if (auto found = widths.find(column.key); found != widths.end()) {
        column.width = fixed(std::max(TableGeometry::kNarrowest, found->second));
      }
    }
    return result;
  }

  // Gives the held divider's column the width that puts the divider under the pointer, leaving
  // every other column at least kNarrowest or its own width, so the columns still fit. Fixed
  // columns shrunk to fit are given the widths they are shown at first, which the drag starts from.
  bool resize(Tree &tree, Node &node, TableState &state, const TableGeometry &geometry,
              float x) const {
    auto index = *state.divider;
    const auto &column = table_.columns[index];
    auto lengths = this->lengths();
    auto before = table_.widths.get();
    auto widths = before;
    float others = 0;
    for (size_t i = 0; i < lengths.size(); ++i) {
      if (i == index) {
        continue;
      }
      const auto &width = lengths[i].width;
      if (width.kind != Length::Kind::Fixed) {
        others += std::max(width.minimum, TableGeometry::kNarrowest);
        continue;
      }
      auto own = width.clamp(width.value);
      if (auto shown = std::floor(geometry.columns[i].width); shown < std::floor(own)) {
        own = std::max(TableGeometry::kNarrowest, shown);
        widths[table_.columns[i].key] = own;
      }
      others += own;
    }
    float available = std::max(0.0f, geometry.header.width - ScrollBar::kWidth);
    float widest = std::max(TableGeometry::kNarrowest, available - others);
    float width = std::round(std::clamp(x - state.dividerGrab - geometry.columns[index].x,
                                        TableGeometry::kNarrowest, widest));
    widths[column.key] = width;
    if (widths == before) {
      return false;
    }
    table_.widths.set(std::move(widths));
    state.resized = true;
    tree.relayout();
    return true;
  }

  // Where a row's first cell draws its picture, past its indent and triangle in an outline.
  float pictureLeft(const TableGeometry &geometry, size_t index) const {
    float x = geometry.columns.empty() ? geometry.body.x : geometry.columns.front().x + kInset;
    if (table_.outline) {
      auto triangle = geometry.disclosure(index, table_.row(index).depth);
      x = triangle.x + triangle.width;
    }
    return x;
  }

  // How far an arrow of the bar, or a drag held near an edge, scrolls: a row, or part of a tile.
  static float lineOf(const TableGeometry &geometry) {
    return geometry.tileWidth > 0 ? geometry.rowHeight / 3 : geometry.rowHeight;
  }

  // Which way a drag held within a line of the top or bottom of the rows, or a box drawn past them,
  // scrolls them, -1 up, 1 down, or 0 for neither, as when they are already there.
  static int edge(const Tree &tree, const Node &node, const TableState &state,
                  const TableGeometry &geometry) {
    const bool boxed = state.box && state.box->drawn && tree.captured() == node.id;
    if ((!state.dropping && !boxed) || state.part != ScrollPart::None) {
      return 0;
    }
    const auto &body = geometry.body;
    const float line = boxed ? 0 : lineOf(geometry);
    const float y = boxed ? tree.pointerY() : state.dragY;
    float scrollable = std::max(0.0f, geometry.content() - body.height);
    if (y < body.y + line && geometry.offset > 0) {
      return -1;
    }
    if (y >= body.y + body.height - line && geometry.offset < scrollable) {
      return 1;
    }
    return 0;
  }

  long at(const TableGeometry &geometry, float x, float y) const {
    if (geometry.bar.shown && geometry.bar.bar.contains(x, y)) {
      return kBar;
    }
    if (resizable() && geometry.dividerAt(x, y)) {
      return kDivider;
    }
    auto header = geometry.headerAt(x, y);
    return header ? static_cast<long>(*header) : kNothing;
  }

  // Scrolls the least that shows row `index` in the body, or its top in a body shorter than a row,
  // as a window's first layout can be before it takes its size.
  static void show(TableState &state, const TableGeometry &geometry, size_t index) {
    const float row = geometry.rowHeight;
    float top = static_cast<float>(index / geometry.across) * row;
    if (top < state.offset) {
      state.offset = top;
    } else if (top + row > state.offset + geometry.body.height) {
      state.offset = std::clamp(top + row - geometry.body.height, 0.0f, top);
    }
  }

  // Selects a row alone, or none, making it the anchor. Whether that changed the selection.
  bool select(Tree &tree, Node &node, std::optional<size_t> index) const {
    stateOf<TableState>(node)->anchor = index;
    std::set<size_t> rows;
    if (index) {
      rows.insert(*index);
    }
    return choose(tree, node, index, std::move(rows));
  }

  // Makes a row, or none, the one the keyboard is on, showing it, with `rows` selected in a table
  // that selects more than one, and runs selectionChanged if that changed the selection. Whether it
  // did.
  bool choose(Tree &tree, Node &node, std::optional<size_t> index, std::set<size_t> rows) const {
    auto &state = *stateOf<TableState>(node);
    if (index) {
      show(state, geometryOf(node, state.offset), *index);
      tree.relayout();
    }
    bool same = table_.selected.get() == index;
    if (multiple() && table_.selection.get() != rows) {
      table_.selection.set(std::move(rows));
      same = false;
    }
    if (same) {
      return false;
    }
    table_.selected.set(index);
    state.selected = index;
    state.identity = identityOf(index);
    auto changed = table_.selectionChanged;
    changed.invoke();
    return true;
  }

  bool by(Tree &tree, Node &node, float distance) const {
    auto &state = *stateOf<TableState>(node);
    float before = state.offset;
    state.offset = geometryOf(node, state.offset + distance).offset;
    tree.relayout();
    return state.offset != before;
  }
  // Moves a row for a held arrow, or a page for the channel. False at either end.
  bool step(Tree &tree, Node &node) const {
    auto &state = *stateOf<TableState>(node);
    bool up = state.part == ScrollPart::Up || state.part == ScrollPart::PageUp;
    bool page = state.part == ScrollPart::PageUp || state.part == ScrollPart::PageDown;
    auto geometry = geometryOf(node, state.offset);
    const float line = lineOf(geometry);
    float height = geometry.body.height;
    float distance = page ? std::max(line, height - geometry.rowHeight) : line;
    return by(tree, node, up ? -distance : distance);
  }
  static bool onArrow(const Tree &tree, const TableState &state, const TableGeometry &geometry) {
    if (state.part != ScrollPart::Up && state.part != ScrollPart::Down) {
      return false;
    }
    return (state.part == ScrollPart::Up ? geometry.bar.up : geometry.bar.down)
        .contains(tree.pointerX(), tree.pointerY());
  }

  // The header: its items flat on the face with a rule between them, raised under the pointer and
  // sunk while a press holds them there, each with its title and the arrow of the sort.
  void paintHeader(Painter &p, const TableState &state, const TableGeometry &geometry,
                   const Shown &shown, long pointed) const {
    const auto &colors = p.colors;
    const auto &header = geometry.header;
    p.box(header, colors.face);
    p.box({header.x, header.y + header.height - 1, header.width, 1}, colors.shadow);
    auto sort = table_.sort.get();
    for (size_t i = 0; i < table_.columns.size(); ++i) {
      const auto &column = table_.columns[i];
      Rect item{geometry.columns[i].x, header.y, geometry.columns[i].width, header.height};
      if (item.width <= 0) {
        continue;
      }
      bool held = state.header == i && state.headerSunk;
      if (held) {
        p.sink(item);
      } else if (shown.available && !state.header && !state.divider &&
                 pointed == static_cast<long>(i)) {
        p.raise(item);
      } else {
        p.box({item.x + item.width - 1, item.y + 3, 1, item.height - 6}, colors.shadow);
      }
      SkAutoCanvasRestore clipped(&p.canvas, true);
      p.canvas.clipRect(SkRect::MakeXYWH(item.x, item.y, item.width, item.height));
      float shift = held ? 1 : 0;
      float title = p.width(column.title);
      bool sorted = sort.column == column.key;
      float arrow = sorted ? kArrowGap + kArrow : 0;
      float x = column.alignEnd ? item.x + item.width - kInset - title : item.x + kInset;
      if (column.alignEnd) {
        x -= arrow;
      }
      p.label(column.title, x + shift, item.y + shift, item.height, shown.available);
      if (sorted) {
        float arrowX = x + title + kArrowGap + shift;
        float arrowY = item.y + std::floor((item.height - 4) / 2) + shift;
        auto ink = shown.available ? colors.text : colors.grayText;
        sort.descending ? p.dropArrow(arrowX, arrowY, ink) : p.riseArrow(arrowX, arrowY, ink);
      }
    }
  }

  // Row `r`'s cell in column `c`: the last column's gives up room to the row's triangle.
  static Rect cellOf(const TableGeometry &geometry, Rect r, size_t c, const TableRow &row) {
    const auto &column = geometry.columns[c];
    float room = row.leads && c + 1 == geometry.columns.size() ? kLeads : 0;
    return {column.x, r.y, std::max(0.0f, column.width - room), r.height};
  }

  // Where row `index`'s text in column `c` starts, unless its column aligns it to its end: after
  // the cell's inset, and in the first column after an outline's triangle and the row's picture.
  float textLeft(const TableGeometry &geometry, size_t index, size_t c, const TableRow &row) const {
    float x = geometry.columns[c].x + kInset;
    if (c == 0 && table_.outline) {
      auto triangle = geometry.disclosure(index, row.depth);
      x = triangle.x + triangle.width;
    }
    if (c == 0 && row.icon != Icon::None) {
      x += kPicture + kInset;
    }
    return x;
  }

  // Where the field in place of row `index`'s name goes, `tall` as it is: over the name to the end
  // of its cell, or the width of its tile, and below the header.
  Rect fieldAt(const TableGeometry &geometry, size_t index, float tall) const {
    auto r = geometry.row(index);
    if (table_.tiles) {
      float top = r.y + kTileTop + geometry.tilePicture + kTileGap;
      float line = tileLine(geometry);
      return {r.x + kTileMargin, top - std::floor((tall - line) / 2), r.width - 2 * kTileMargin,
              tall};
    }
    if (geometry.columns.empty()) {
      return {};
    }
    auto row = table_.row(index);
    auto cell = cellOf(geometry, r, 0, row);
    float left = textLeft(geometry, index, 0, row) - kFieldText;
    float top = r.y - std::floor((tall - r.height) / 2);
    return {left, r.y >= geometry.body.y ? std::max(top, geometry.body.y) : top,
            std::max(0.0f, cell.x + cell.width - left), tall};
  }

  // That field, and beneath it, or above it where there is no room, why what was typed was refused.
  void paintField(Painter &p, const Tree &tree, const Node &node,
                  const TableGeometry &geometry) const {
    if (!table_.edit || node.children.empty()) {
      return;
    }
    const auto &field = node.children.front();
    p.node(tree, field);
    const auto &why = table_.edit->refused;
    const auto &body = geometry.body;
    if (why.empty() || body.width <= 0) {
      return;
    }
    SkAutoCanvasRestore clipped(&p.canvas, true);
    p.canvas.clipRect(SkRect::MakeXYWH(body.x, body.y, body.width, body.height));
    float width = std::min(std::ceil(p.width(why)) + 2 * kInset, body.width);
    float height = 18 + tree.textGrowth();
    float below = field.bounds.y + field.bounds.height + kRefusedGap;
    Rect said{std::clamp(field.bounds.x, body.x, body.x + body.width - width),
              below + height <= body.y + body.height ? below
                                                     : field.bounds.y - kRefusedGap - height,
              width, height};
    p.box(said, p.colors.face);
    p.ring(said, p.colors.shadow, p.colors.shadow);
    p.canvas.clipRect(SkRect::MakeXYWH(said.x, said.y, said.width, said.height));
    p.text(why, said.x + kInset, said.y, said.height, p.colors.text);
  }

  // A box being drawn, over the rows it is within: tinted as a selection, inside a rule.
  static void paintBox(Painter &p, const Tree &tree, const TableState::Box &box,
                       const TableGeometry &geometry) {
    const auto &body = geometry.body;
    SkAutoCanvasRestore clipped(&p.canvas, true);
    p.canvas.clipRect(SkRect::MakeXYWH(body.x, body.y, body.width, body.height));
    const float x = body.x + box.x, y = body.y + box.y - geometry.offset;
    const Rect drawn{std::floor(std::min(x, tree.pointerX())),
                     std::floor(std::min(y, tree.pointerY())),
                     std::floor(std::abs(tree.pointerX() - x)) + 1,
                     std::floor(std::abs(tree.pointerY() - y)) + 1};
    {
      auto area = SkRect::MakeXYWH(drawn.x, drawn.y, drawn.width, drawn.height);
      SkAutoCanvasRestore tinted(&p.canvas, true);
      p.canvas.saveLayerAlpha(&area, 0x30);
      p.box(drawn, p.colors.selection);
    }
    p.ring(drawn, p.colors.selection, p.colors.selection);
  }

  // The part of `a` in `b`.
  static Rect within(Rect a, Rect b) {
    float left = std::max(a.x, b.x), top = std::max(a.y, b.y);
    return {left, top, std::max(0.0f, std::min(a.x + a.width, b.x + b.width) - left),
            std::max(0.0f, std::min(a.y + a.height, b.y + b.height) - top)};
  }

  // The row a press holds and its release would open, while the pointer is still on it.
  static std::optional<size_t> heldRow(const Tree &tree, const Node &node, const TableState &state,
                                       const TableGeometry &geometry) {
    if (tree.captured() != node.id || state.then != TableState::Then::Open) {
      return std::nullopt;
    }
    auto pointed = geometry.rowAt(tree.pointerX(), tree.pointerY());
    return pointed == state.dragFrom ? pointed : std::nullopt;
  }

  // How a row is drawn: selected or the target of something, in the colors of focus, and with the
  // keyboard on it.
  struct Marked {
    bool chosen = false, focused = false, current = false;
  };

  // How tall each line of a tile's name is.
  static float tileLine(const TableGeometry &geometry) {
    return kTileLine +
           (geometry.rowHeight - TableGeometry::kTileAround - geometry.tilePicture) / kTileLines;
  }

  // A thumbnail in a tile's picture: centered, with an edge around one that has no transparency of
  // its own to end in, so that a white page stands out from the rows.
  static void paintThumbnail(Painter &p, const SkImage &image, Rect area) {
    const float scale = p.scale();
    const bool edged = image.isOpaque();
    auto room = edged ? inset(area, 1) : area;
    auto width = static_cast<float>(image.width()), height = static_cast<float>(image.height());
    auto shrink = std::min({room.width / width, room.height / height, 1.0f});
    // On whole device pixels, and at least one of them.
    auto device = [&](float value) { return std::max(1.0f, std::round(value * scale)) / scale; };
    width = device(width * shrink);
    height = device(height * shrink);
    auto x = std::round((room.x + (room.width - width) / 2) * scale) / scale;
    auto y = std::round((room.y + (room.height - height) / 2) * scale) / scale;
    if (edged) {
      p.box({x - 1, y - 1, width + 2, height + 2}, p.colors.shadow);
    }
    p.canvas.drawImageRect(&image, SkRect::MakeXYWH(x, y, width, height),
                           SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
  }

  // A tile: the row's picture, and its first cell's text centered beneath on up to two lines. One
  // that is selected is tinted as a row is, with its name on the selection.
  void paintTile(Painter &p, const TableGeometry &geometry, Rect tile, const TableRow &row,
                 const Shown &shown, Marked marked, bool edited) const {
    const auto &colors = p.colors;
    if (marked.chosen) {
      p.box(inset(tile, kTileMargin),
            marked.focused ? colors.selectionRow : colors.inactiveSelectionRow);
    }
    const float side = geometry.tilePicture;
    const float middle = tile.x + std::floor(tile.width / 2);
    const Rect picture{middle - side / 2, tile.y + kTileTop, side, side};
    auto ink = shown.available ? colors.text : colors.grayText;
    {
      SkAutoCanvasRestore ghost(&p.canvas, true);
      if (row.dimmed) {
        auto area = SkRect::MakeXYWH(picture.x, picture.y, picture.width, picture.height);
        p.canvas.saveLayerAlpha(&area, 0x60);
      }
      if (row.thumbnail && row.thumbnail->picture) {
        paintThumbnail(p, *row.thumbnail->picture, picture);
      } else {
        // Drawn at its own size on a larger canvas, whose scale its lines are fitted to.
        const auto *large = p.pictures.large(row.icon);
        const auto *icon = large ? large : p.pictures.of(row.icon);
        const float cell = large ? kLargePicture : kPicture;
        if (icon) {
          p.canvas.translate(picture.x, picture.y);
          p.canvas.scale(side / cell, side / cell);
          p.picture(*icon, {0, 0, cell, cell}, ink);
        }
      }
    }
    if (row.cells.empty() || edited) {
      return;
    }
    auto name = tileName(row.cells.front(), tile.width - 2 * kTileInset,
                         [&](std::string_view text) { return p.width(text); });
    const float line = tileLine(geometry);
    float top = picture.y + side + kTileGap;
    const float wide = std::ceil(name.width) + 4;
    const Rect label{middle - std::floor(wide / 2), top, wide,
                     static_cast<float>(name.lines.size()) * line};
    if (marked.chosen) {
      p.box(label, marked.focused ? colors.selection : colors.face);
    }
    for (const auto &text : name.lines) {
      float x = middle - std::floor(p.width(text) / 2);
      if (marked.chosen) {
        p.text(text, x, top, line, marked.focused ? colors.selectionText : colors.text);
      } else {
        p.label(text, x, top, line, shown.available);
      }
      top += line;
    }
    if (marked.current) {
      p.focus(label);
    }
  }

  // The rows in view. Each selected row is tinted, and its first cell's text is on the selection
  // while the table has focus in a focused window, and on the face otherwise, with focus
  // around the one the keyboard is on. The row a drag would drop on is drawn as a selection with
  // focus, and the gap one would drop in as a line across the rows.
  void paintRows(Painter &p, const TableState &state, const TableGeometry &geometry,
                 const Shown &shown, std::optional<size_t> held) const {
    const auto &colors = p.colors;
    if (table_.count == 0 || geometry.body.height <= 0) {
      return;
    }
    SkAutoCanvasRestore clipped(&p.canvas, true);
    const auto &body = geometry.body;
    p.canvas.clipRect(SkRect::MakeXYWH(body.x, body.y, body.width, body.height));
    auto selected = table_.selected.get();
    auto selection = multiple() ? table_.selection.get() : std::set<size_t>();
    // With nothing selected, focus is shown around the rows, so the arrows have somewhere to start.
    if (shown.focused && !(selected && *selected < table_.count)) {
      p.focus(inset(geometry.row(choosable(0, true).value_or(0)), 1));
    }
    auto [first, last] = geometry.shown();
    // Of those, only the ones being drawn: a table that does not scroll may have many beyond.
    auto drawn = p.canvas.getLocalClipBounds();
    auto rowsTo = [&](float y) {
      return std::max(0.0f, (y - body.y + geometry.offset) / geometry.rowHeight);
    };
    if (!state.left.moving()) {
      first = std::max(first, static_cast<size_t>(rowsTo(drawn.fTop)) * geometry.across);
      last =
          std::min(last, static_cast<size_t>(std::ceil(rowsTo(drawn.fBottom))) * geometry.across);
    }
    float right = geometry.columns.empty()
                      ? body.x
                      : geometry.columns.back().x + geometry.columns.back().width;
    // While a press or a menu is on a row it did not select, only that row is drawn with focus.
    bool another = held || (state.menu && state.menuRow);
    for (auto index = first; index < last; ++index) {
      auto row = table_.row(index);
      auto r = geometry.row(index);
      SkAutoCanvasRestore moved(&p.canvas, true);
      if (auto [x, y] = state.shift(row.identity); x != 0 || y != 0) {
        // By whole pixels, which keep its text sharp.
        p.canvas.translate(std::round(x * p.scale()) / p.scale(),
                           std::round(y * p.scale()) / p.scale());
      }
      if (row.heading) {
        if (!row.cells.empty()) {
          p.text(row.cells.front(), r.x + kInset, r.y, r.height,
                 shown.available ? colors.text : colors.grayText, LabelStyle::Heading);
        }
        continue;
      }
      // The row a drop goes into, one held that its release opens, and the one an open menu is for.
      bool target = (state.dropping && state.dropRow == index) || held == index ||
                    (state.menu && state.menuRow == index);
      bool chosen = selected == index || selection.contains(index) || target;
      bool focused = (shown.focused && !another) || target;
      bool current = focused && !target && selected == index;
      // The name a field is in place of is not drawn behind it.
      bool edited = table_.edit && table_.edit->row == index;
      if (table_.tiles) {
        paintTile(p, geometry, r, row, shown, {chosen, focused, current}, edited);
        continue;
      }
      if (chosen) {
        p.box({r.x, r.y, right - r.x, r.height},
              focused ? colors.selectionRow : colors.inactiveSelectionRow);
      }
      if (row.leads) {
        p.sideArrow(right - kLeads + 2, r.y + std::floor((r.height - 7) / 2),
                    shown.available ? colors.text : colors.grayText);
      }
      for (size_t c = 0; c < table_.columns.size(); ++c) {
        const auto &column = table_.columns[c];
        auto cell = cellOf(geometry, r, c, row);
        if (cell.width <= 0) {
          continue;
        }
        SkAutoCanvasRestore cellClip(&p.canvas, true);
        p.canvas.clipRect(SkRect::MakeXYWH(cell.x, cell.y, cell.width, cell.height));
        float x = cell.x + kInset;
        if (c == 0 && table_.outline) {
          auto triangle = geometry.disclosure(index, row.depth);
          auto ink = shown.available ? colors.text : colors.grayText;
          if (row.disclosure == Disclosure::Closed) {
            p.sideArrow(std::floor(triangle.x + (triangle.width - 4) / 2),
                        std::floor(triangle.y + (triangle.height - 7) / 2), ink);
          } else if (row.disclosure == Disclosure::Open) {
            p.dropArrow(std::floor(triangle.x + (triangle.width - 7) / 2),
                        std::floor(triangle.y + (triangle.height - 4) / 2), ink);
          }
          x = triangle.x + triangle.width;
        }
        if (c == 0 && row.icon != Icon::None) {
          x = textLeft(geometry, index, c, row) - kPicture - kInset;
          if (const auto *picture = p.pictures.of(row.icon)) {
            // Centered in the row, a unit from its top before the text grows.
            float top = cell.y + std::floor((cell.height - kPicture) / 2);
            // A dimmed row's picture is drawn half transparent, a ghost of itself.
            SkAutoCanvasRestore ghost(&p.canvas, true);
            if (row.dimmed) {
              auto area = SkRect::MakeXYWH(x, top, kPicture, kPicture);
              p.canvas.saveLayerAlpha(&area, 0x60);
            }
            p.picture(*picture, {x, top, kPicture, kPicture},
                      shown.available ? colors.text : colors.grayText);
          }
        }
        if (c == 0 && edited) {
          continue;
        }
        x = textLeft(geometry, index, c, row);
        const auto text = c < row.cells.size() ? std::string_view(row.cells[c]) : "";
        auto style = column.numeric ? LabelStyle::Tabular : LabelStyle::Normal;
        float width = p.width(text, style);
        if (column.alignEnd || column.meter) {
          x = cell.x + cell.width - kInset - width;
        }
        if (column.meter && c < row.values.size() && row.values[c]) {
          // Each as long as the next, whatever is written after it.
          float left = cell.x + kInset;
          float end = cell.x + cell.width - kInset - std::max(width, p.width(kWhole, style));
          float height = std::min(kMeter, cell.height - 4);
          p.meter({left, cell.y + std::floor((cell.height - height) / 2),
                   std::max(0.0f, end - kInset - left), height},
                  static_cast<float>(*row.values[c]));
        }
        if (c == 0 && chosen) {
          Rect label{x - 2, cell.y + 1, width + 4, cell.height - 2};
          p.box(label, focused ? colors.selection : colors.face);
          p.text(text, x, cell.y, cell.height, focused ? colors.selectionText : colors.text, style);
          if (current) {
            p.focus(label);
          }
        } else {
          p.label(text, x, cell.y, cell.height, shown.available, style);
        }
      }
    }
    if (state.dropping && state.dropGap) {
      auto y = geometry.row(*state.dropGap).y - 1;
      p.box({body.x, std::clamp(y, body.y, body.y + body.height - 2), right - body.x, 2},
            colors.selection);
    }
  }

  Table table_;
};
} // namespace

float TableGeometry::content() const {
  return static_cast<float>((count + across - 1) / across) * rowHeight;
}
Rect TableGeometry::row(size_t index) const {
  if (tileWidth > 0) {
    return {body.x + static_cast<float>(index % across) * tileWidth,
            body.y - offset + static_cast<float>(index / across) * rowHeight, tileWidth, rowHeight};
  }
  float right = columns.empty() ? body.x : columns.back().x + columns.back().width;
  return {body.x, body.y - offset + static_cast<float>(index) * rowHeight, right - body.x,
          rowHeight};
}
std::pair<size_t, size_t> TableGeometry::shown() const {
  if (rowHeight <= 0 || body.height <= 0) {
    return {0, 0};
  }
  auto first = static_cast<size_t>(offset / rowHeight) * across;
  auto last = static_cast<size_t>(std::ceil((offset + body.height) / rowHeight)) * across;
  return {std::min(first, count), std::min(last, count)};
}
std::optional<size_t> TableGeometry::rowAt(float x, float y) const {
  if (!body.contains(x, y) || (bar.shown && bar.bar.contains(x, y))) {
    return {};
  }
  auto index = static_cast<size_t>((y - body.y + offset) / rowHeight);
  if (tileWidth > 0) {
    auto along = static_cast<size_t>((x - body.x) / tileWidth);
    index = index * across + along;
    return along < across && index < count && inset(row(index), kTileMargin).contains(x, y)
               ? std::optional(index)
               : std::nullopt;
  }
  return index < count ? std::optional(index) : std::nullopt;
}
size_t TableGeometry::gapAt(float y) const {
  auto rows = std::round((y - body.y + offset) / rowHeight) * static_cast<float>(across);
  return static_cast<size_t>(std::clamp(rows, 0.0f, static_cast<float>(count)));
}
Rect TableGeometry::disclosure(size_t index, unsigned depth) const {
  float left = columns.empty() ? body.x : columns.front().x;
  return {left + kInset + static_cast<float>(depth) * kIndent, row(index).y, kDisclosure,
          rowHeight};
}
std::optional<size_t> TableGeometry::dividerAt(float x, float y) const {
  if (!header.contains(x, y)) {
    return {};
  }
  for (size_t i = 0; i < columns.size(); ++i) {
    if (std::abs(x - (columns[i].x + columns[i].width)) <= kDividerReach) {
      return i;
    }
  }
  return {};
}
std::optional<size_t> TableGeometry::headerAt(float x, float y) const {
  if (!header.contains(x, y)) {
    return {};
  }
  for (size_t i = 0; i < columns.size(); ++i) {
    if (x >= columns[i].x && x < columns[i].x + columns[i].width) {
      return i;
    }
  }
  return {};
}
TableGeometry TableGeometry::of(const Node &table) {
  const auto *control = dynamic_cast<const TableControl *>(table.element.control.get());
  const auto *state = stateOf<TableState>(table);
  if (!control) {
    return {};
  }
  return control->geometryOf(table, state ? state->offset : 0);
}

Element table(std::string key, Table table, Action opened) {
  Element result;
  result.key = std::move(key);
  if (table.edit) {
    result.children.push_back(table.edit->field);
  }
  result.control = std::make_shared<const TableControl>(std::move(table));
  result.action = std::move(opened);
  return result;
}

Element listBox(std::string key, std::vector<std::string> items,
                Binding<std::optional<size_t>> selected, Action changed) {
  Table list;
  list.columns = {{"item", {}, fill()}};
  list.count = items.size();
  list.row = [items = std::move(items)](size_t index) { return TableRow{.cells = {items[index]}}; };
  list.selected = std::move(selected);
  list.selectionChanged = std::move(changed);
  list.header = false;
  list.keepSelection = true;
  return table(std::move(key), std::move(list));
}
} // namespace desktop::ui
