#include "session.h"
#include <algorithm>
#include <cmath>
#include <drawing/pixels.h>
#include <drawing/text.h>
#include <icons/cursors.h>
#include <text/utf8.h>
#include <tuple>
#include <ui/fonts.h>

// The editor control: a Session drawn in cells, and the input that reaches it. See
// library/ui/editor.md.
namespace desktop::ui::editor {
namespace {
constexpr size_t kAccessibleText = 64 * 1024;

struct EditorState : ContextMenuState {
  explicit EditorState(const Options &options) : session(options) {}
  Session session;
  // The document shown and how many times it had been reset, so a new one starts at the top.
  uint64_t identity = 0, generation = 0;

  // A drag selecting text: by character, word or line from the range the press selected.
  bool selecting = false;
  unsigned clicks = 1;
  Match pressed;
  bool gutter = false;
  // What a press on the scroll bar holds.
  ScrollPart part = ScrollPart::None;
  float grab = 0;
  bool sunk = false;
  bool barPointed = false;

  Lifetime menuLifetime;
};

SkRect rect(Rect r) { return SkRect::MakeXYWH(r.x, r.y, r.width, r.height); }

class EditorControl : public ContextMenuControl {
public:
  EditorControl(std::weak_ptr<Document> document, Options options)
      : document_(std::move(document)), options_(std::move(options)) {}

  Role role() const override { return Role::TextField; }
  bool enabled(const Element &e) const override { return e.enabled && !document_.expired(); }

  std::unique_ptr<ControlState> created(const Node &) const override {
    return std::make_unique<EditorState>(options_);
  }
  // A declaration with other options brings in those it changed, keeping what a person set in the
  // editor otherwise, as vi's :set; other keys start them afresh.
  void updated(Tree &, Node &node, const Element &previous) const override {
    auto &state = *stateOf<EditorState>(node);
    auto &session = state.session;
    const auto &before = static_cast<const EditorControl &>(*previous.control).options_;
    auto &now = session.options;
    if (before.keys != options_.keys) {
      session.close();
      session.prompt.reset();
      session.span = Span::Characters;
      session.overwrite = false;
      now.keys = options_.keys;
      session.keymap = options_.keys == Keys::Vi      ? viKeys()
                       : options_.keys == Keys::Emacs ? emacsKeys()
                                                      : standardKeys();
    }
    auto follow = [](auto &value, const auto &was, const auto &is) {
      if (was != is) {
        value = is;
      }
    };
    follow(now.wrap, before.wrap, options_.wrap);
    follow(now.numbers, before.numbers, options_.numbers);
    follow(now.highlightLine, before.highlightLine, options_.highlightLine);
    follow(now.whitespace, before.whitespace, options_.whitespace);
    follow(now.tabWidth, before.tabWidth, options_.tabWidth);
    follow(now.indentWidth, before.indentWidth, options_.indentWidth);
    follow(now.expandTabs, before.expandTabs, options_.expandTabs);
    follow(now.autoIndent, before.autoIndent, options_.autoIndent);
    follow(now.statusLine, before.statusLine, options_.statusLine);
    follow(now.readOnly, before.readOnly, options_.readOnly);
    now.owner = options_.owner;
    now.requested = options_.requested;
  }

  Size measure(const Tree &tree, const Node &, Constraints) const override {
    return {0, tree.cell().height * 12};
  }
  void arranged(Tree &tree, Node &node) const override {
    auto document = document_.lock();
    if (!document) {
      return;
    }
    auto &state = bind(node, *document);
    state.session.arrange(node.bounds, tree.cell());
  }

  // Every key but Control+Tab, which moves focus out, as it does from a Windows edit control.
  bool claims(const Tree &, const Node &, const KeyPress &press) const override {
    return !(press.key == Key::Tab && press.control);
  }
  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    return run(tree, node, true,
               [&](Session &session) { return session.keymap->key(session, press); });
  }
  bool text(Tree &tree, Node &node, std::string_view value) const override {
    return run(tree, node, true,
               [&](Session &session) { return session.keymap->text(session, value); });
  }
  void interrupted(Tree &tree, Node &node) const override {
    if (tree.captured() == node.id) {
      tree.dropCapture();
    }
    run(tree, node, false, [&](Session &session) {
      session.keymap->interrupted(session);
      return false;
    });
  }

  // The selection for the clipboard, and for Super+Shift+O the selection or the word around the
  // caret, as a path and a line number are.
  std::optional<TextTarget> target(Tree &, Node &node) const override {
    auto document = document_.lock();
    if (!document) {
      return std::nullopt;
    }
    auto &session = bind(node, *document).session;
    TextTarget result{node.id, document->identity(), document->revision(), session.selection.caret,
                      session.selection.anchor};
    if (!session.selection.empty() || session.span != Span::Characters) {
      result.selected = session.selected();
    }
    result.plumbed = result.selected.empty() ? around(session) : result.selected;
    return result;
  }
  // The caret on its row, or in the status line while a prompt is open there.
  std::optional<Rect> caret(const Tree &tree, const Node &node) const override {
    auto document = document_.lock();
    if (!document) {
      return std::nullopt;
    }
    auto &session = bind(node, *document).session;
    const auto &view = session.view;
    if (session.prompt) {
      return promptPlace(session, tree.measureText(ruler(session))).caret;
    }
    auto wanted = session.placeOf(session.selection.caret);
    auto place = session.top;
    for (size_t row = 0; row < view.rows; ++row) {
      if (place == wanted) {
        auto laid = session.line(place.line);
        auto starts = laid->rows(view.wrap);
        auto first = starts[std::min(place.row, starts.size() - 1)];
        auto origin = view.wrap ? laid->columns[first] : session.left;
        auto column = laid->column(session.selection.caret - session.lineStart(place.line));
        auto x = view.text.x +
                 (static_cast<float>(column) - static_cast<float>(origin)) * view.cell.width;
        auto y = view.text.y + static_cast<float>(row) * view.cell.height;
        if (x < view.text.x || x > view.text.x + view.text.width) {
          return std::nullopt;
        }
        return Rect{x, y, 1, view.cell.height};
      }
      auto next = session.down(place, 1);
      if (next == place) {
        break;
      }
      place = next;
    }
    return std::nullopt;
  }
  // The status line's prompt has no selection, so Super+A does nothing while one is open.
  bool selectAll(Tree &tree, Node &node) const override {
    return run(tree, node, false, [](Session &session) {
      if (session.prompt) {
        return false;
      }
      selectEverything(session);
      return true;
    });
  }
  // Super+Z and Super+Shift+Z undo and redo whichever the keys. What the keys had under way ends
  // first, so it is undone too, and they then take the caret from where undoing left it.
  bool undo(Tree &tree, Node &node, bool redo) const override {
    return run(tree, node, true, [redo](Session &session) {
      if (session.prompt) {
        return false;
      }
      session.keymap->interrupted(session);
      if (!(redo ? session.redo() : session.undo())) {
        return false;
      }
      session.keymap->pointed(session, !session.selection.empty());
      return true;
    });
  }
  // A prompt already open keeps the keyboard, though a search going on in it goes to its next
  // match.
  bool search(Tree &tree, Node &node, Tree::Search search) const override {
    if (!document_.lock()) {
      return false;
    }
    run(tree, node, true, [search](Session &session) {
      auto &keys = *session.keymap;
      switch (search) {
      case Tree::Search::Next:
      case Tree::Search::Previous:
        return keys.findAgain(session, search == Tree::Search::Previous);
      case Tree::Search::Replace:
        return !session.prompt && keys.replace(session);
      case Tree::Search::Find:
        break;
      }
      return !session.prompt && keys.find(session);
    });
    return true;
  }
  bool edit(Tree &tree, Node &node, Tree::Edit edit,
            std::optional<std::string> text) const override {
    return run(tree, node, false, [&](Session &session) {
      if (edit == Tree::Edit::Cut) {
        return session.keymap->cut(session);
      }
      if (edit != Tree::Edit::Paste) {
        return false;
      }
      if (text) {
        // Line endings arrive as other programs wrote them; the document holds newlines alone.
        std::string normal;
        normal.reserve(text->size());
        for (size_t at = 0; at < text->size(); ++at) {
          if ((*text)[at] == '\r' && at + 1 < text->size() && (*text)[at + 1] == '\n') {
            continue;
          }
          normal += (*text)[at] == '\r' ? '\n' : (*text)[at];
        }
        text = std::move(normal);
      }
      if (session.prompt) {
        return text && session.promptText(*text);
      }
      return session.keymap->pasted(session, std::move(text));
    });
  }

  Grip press(Tree &tree, Node &node, const PointerPress &press) const override {
    auto document = document_.lock();
    if (!document) {
      return Grip::Taken;
    }
    auto &state = bind(node, *document);
    auto &session = state.session;
    const auto &view = session.view;
    state.part = ScrollPart::None;
    state.sunk = false;
    state.selecting = false;
    if (view.bar.shown && view.bar.bar.contains(press.x, press.y)) {
      state.part = view.bar.at(press.x, press.y);
      if (state.part == ScrollPart::Thumb) {
        state.grab = press.y - view.bar.thumb.y;
      } else {
        state.sunk = state.part == ScrollPart::Up || state.part == ScrollPart::Down;
        step(state);
      }
      return Grip::Capture;
    }
    if (press.y >= view.status.y && view.status.height > 0) {
      return Grip::Taken;
    }
    session.message.clear();
    state.gutter = press.x < view.text.x - 1 && view.gutter.width > 0;
    auto at = hit(session, press.x, press.y);
    state.clicks = state.gutter ? 3 : std::clamp(press.clicks, 1u, 3u);
    if (state.clicks == 1) {
      if (press.extend && press.focused) {
        session.moveTo(at, true);
      } else {
        session.moveTo(at);
      }
      state.pressed = {session.selection.first(), session.selection.last()};
    } else {
      state.pressed = unit(session, state.clicks, at);
      if (press.extend && press.focused) {
        auto anchor = session.selection.anchor;
        session.select(anchor, at < anchor ? state.pressed.first : state.pressed.last);
      } else {
        session.select(state.pressed.first, state.pressed.last);
      }
    }
    session.span = Span::Characters;
    state.selecting = true;
    session.keymap->pointed(session, !session.selection.empty());
    session.keepCaretShown();
    after(tree, node, state);
    return Grip::Capture;
  }
  bool drag(Tree &tree, Node &node, float x, float y) const override {
    auto document = document_.lock();
    if (!document) {
      return false;
    }
    auto &state = bind(node, *document);
    auto &session = state.session;
    const auto &view = session.view;
    if (state.part == ScrollPart::Thumb) {
      float travel = view.bar.channel.height - view.bar.thumb.height;
      if (travel > 0) {
        float along = std::clamp(y - state.grab - view.bar.channel.y, 0.0f, travel);
        // A top partway through a wrapped line rounds up to the next line, which the stop brings
        // back, so the end of the travel reaches the end of the text.
        auto furthest = session.lastTop();
        auto lines = furthest.line + (furthest.row ? 1 : 0);
        auto line = static_cast<size_t>(along / travel * static_cast<float>(lines) + 0.5f);
        session.top = std::min(Place{line, 0}, furthest);
        session.keymap->scrolled(session);
        session.arrange(node.bounds, tree.cell());
      }
      return true;
    }
    if (state.part != ScrollPart::None) {
      bool sunk = onArrow(tree, state);
      return std::exchange(state.sunk, sunk) != sunk;
    }
    if (!state.selecting) {
      return false;
    }
    auto before = session.selection;
    extend(state, hit(session, x, y));
    session.keymap->pointed(session, !session.selection.empty());
    session.keepCaretShown();
    return session.selection != before;
  }
  bool release(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<EditorState>(node);
    if (state.part != ScrollPart::None) {
      state.part = ScrollPart::None;
      state.sunk = false;
      return true;
    }
    bool changed = drag(tree, node, x, y);
    state.selecting = false;
    return changed;
  }
  bool moved(Tree &, Node &node, float x, float y) const override {
    auto &state = *stateOf<EditorState>(node);
    const auto &bar = state.session.view.bar;
    bool pointed = bar.shown && bar.bar.contains(x, y);
    return std::exchange(state.barPointed, pointed) != pointed;
  }
  // A held arrow or channel keeps scrolling, and a selection dragged above or below the text keeps
  // scrolling and extending.
  bool repeating(const Tree &tree, const Node &node) const override {
    if (ContextMenuControl::repeating(tree, node)) {
      return true;
    }
    const auto &state = *stateOf<EditorState>(node);
    if (state.selecting) {
      const auto &text = state.session.view.text;
      return tree.pointerY() < text.y || tree.pointerY() >= text.y + text.height;
    }
    return state.part != ScrollPart::None && state.part != ScrollPart::Thumb;
  }
  bool repeat(Tree &tree, Node &node) const override {
    if (menuOf(node)) {
      return ContextMenuControl::repeat(tree, node);
    }
    auto document = document_.lock();
    if (!document) {
      return false;
    }
    auto &state = bind(node, *document);
    auto &session = state.session;
    if (state.selecting) {
      const auto &text = session.view.text;
      bool above = tree.pointerY() < text.y;
      if (!session.scroll(above ? -1 : 1)) {
        return false;
      }
      extend(state, hit(session, tree.pointerX(), tree.pointerY()));
      session.keymap->pointed(session, !session.selection.empty());
      return true;
    }
    if (state.part == ScrollPart::Up || state.part == ScrollPart::Down) {
      return onArrow(tree, state) && step(state);
    }
    const auto &bar = session.view.bar;
    return bar.channel.contains(tree.pointerX(), tree.pointerY()) &&
           bar.at(tree.pointerX(), tree.pointerY()) == state.part && step(state);
  }
  std::optional<bool> wheel(Tree &tree, Node &node, float distance) const override {
    auto document = document_.lock();
    if (!document) {
      return false;
    }
    auto &state = bind(node, *document);
    auto rows = tree.wheelSteps(node.id, distance, std::max(1.0f, tree.cell().height));
    if (!rows) {
      return false;
    }
    auto &session = state.session;
    bool moved = session.scroll(rows);
    session.arrange(node.bounds, tree.cell());
    // The text scrolled under a drag's pointer is selected as if the pointer had moved over it.
    if (moved && state.selecting) {
      extend(state, hit(session, tree.pointerX(), tree.pointerY()));
      session.keymap->pointed(session, !session.selection.empty());
    }
    return moved;
  }
  std::string_view cursor(const Tree &tree, const Node &node) const override {
    const auto *state = stateOf<EditorState>(node);
    if (!state) {
      return icons::cursors::kArrow;
    }
    const auto &view = state->session.view;
    if (state->selecting) {
      return icons::cursors::kText;
    }
    return view.text.contains(tree.pointerX(), tree.pointerY()) ? icons::cursors::kText
                                                                : icons::cursors::kArrow;
  }

  // A secondary press keeps a selection it lands in, or places the caret, and opens Undo, Redo,
  // Cut, Copy, Paste, Delete and Select All. Both ends of the selection are in it, so a press below
  // the text keeps a selection that runs to the end of the document, as Select All's does.
  bool context(Tree &tree, Node &node, float x, float y) const override {
    auto document = document_.lock();
    if (!document) {
      return false;
    }
    auto &state = bind(node, *document);
    auto &session = state.session;
    const auto &view = session.view;
    if (!view.text.contains(x, y) && !view.gutter.contains(x, y)) {
      return false;
    }
    auto at = hit(session, x, y);
    auto range = session.selectedRange();
    if (session.selection.empty() || at < range.first || at > range.last) {
      session.moveTo(at);
      session.span = Span::Characters;
      session.keymap->pointed(session, false);
    }
    tree.hoverOn(node.id);
    // An item runs after the rebuilds made while the menu was open, each of which replaces this
    // control with its declaration's, so it finds the node again and uses the control it holds.
    auto act = [&tree, id = node.id](void (*use)(Session &)) {
      return [&tree, id, use] {
        auto *found = tree.node(id);
        const auto *control =
            found ? dynamic_cast<const EditorControl *>(found->element.control.get()) : nullptr;
        if (!control) {
          return;
        }
        control->withSession(*found, use);
        control->after(tree, *found, *stateOf<EditorState>(*found));
      };
    };
    auto token = state.menuLifetime.token();
    auto request = [&](Tree::Edit edit) {
      return Action{token, [&tree, edit] { tree.requestEdit(edit); }};
    };
    bool selected = !session.selection.empty() || session.span != Span::Characters;
    bool editable = session.editable();
    auto undo = Action{token, act([](Session &s) { s.undo(); })};
    auto redo = Action{token, act([](Session &s) { s.redo(); })};
    auto remove = Action{token, act([](Session &s) {
                           auto range = s.selectedRange();
                           s.close();
                           s.replace(range.first, range.last, {});
                           s.moveTo(range.first);
                           s.span = Span::Characters;
                           s.close();
                         })};
    auto all = Action{token, act(selectEverything)};
    openMenu(
        tree, node, x, y,
        {menuItem("undo", "Undo", undo, editable && document->canUndo(), MenuMark::None, "Super+Z"),
         menuItem("redo", "Redo", redo, editable && document->canRedo(), MenuMark::None,
                  "Super+Shift+Z"),
         separator("history"),
         menuItem("cut", "Cut", request(Tree::Edit::Cut), selected && editable, MenuMark::None,
                  "Super+X"),
         menuItem("copy", "Copy", request(Tree::Edit::Copy), selected, MenuMark::None, "Super+C"),
         menuItem("paste", "Paste", request(Tree::Edit::Paste), editable, MenuMark::None,
                  "Super+V"),
         menuItem("delete", "Delete", remove, selected && editable), separator("clipboard"),
         menuItem("select-all", "Select All", all, true, MenuMark::None, "Super+A")});
    return true;
  }

  // A multi-line text field to an accessibility provider: its text as its value, up to 64 KB, how
  // many lines it has, and as its range and reading, the one its caret is on.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    if (auto document = document_.lock()) {
      result.value = document->text(0, kAccessibleText);
      auto count = document->lines();
      result.lines = {.count = count, .first = 0, .lines = {}};
      result.maximum = static_cast<float>(count);
      result.current =
          static_cast<float>(document->lineOf(bind(node, *document).session.selection.caret));
    }
    if (result.focusable) {
      result.actions = {Act::Focus};
    }
    return result;
  }
  bool act(Tree &, Node &, Act) const override { return false; }
  std::vector<std::string> lines(const Tree &, const Node &, size_t first,
                                 size_t count) const override {
    std::vector<std::string> result;
    if (auto document = document_.lock()) {
      for (auto line = first; line < document->lines() && result.size() < count; ++line) {
        // No more than is sent of one, which may be the whole of a large file.
        auto start = document->lineStart(line);
        result.push_back(document->text(
            start, std::min(document->lineEnd(line), start + description::kMaximumValue + 1)));
      }
    }
    return result;
  }

  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override;

  // Selects the whole document, as the pointer would, so vi goes to visual mode and Emacs activates
  // its mark.
  static void selectEverything(Session &s) {
    s.span = Span::Characters;
    s.select(0, s.size());
    s.keymap->pointed(s, true);
  }

  // Calls `use` with the node's session bound to its document, if the document is live.
  template <typename Use> void withSession(Node &node, Use use) const {
    auto document = document_.lock();
    if (!document) {
      return;
    }
    use(bind(node, *document).session);
  }

private:
  // The node's state, with its session pointed at the document, starting again at the top of a
  // document it has not shown.
  EditorState &bind(const Node &node, Document &document) const {
    auto &state = const_cast<EditorState &>(*stateOf<EditorState>(node));
    auto &session = state.session;
    session.document = &document;
    if (state.identity != document.identity() || state.generation != document.generation()) {
      state.identity = document.identity();
      state.generation = document.generation();
      session.selection = {};
      session.top = {};
      session.left = 0;
      session.marks.clear();
      session.prompt.reset();
      session.span = Span::Characters;
      session.reveal = true;
    }
    auto size = document.size();
    session.selection.caret = std::min(session.selection.caret, size);
    session.selection.anchor = std::min(session.selection.anchor, size);
    return state;
  }

  // Runs input through the session and carries out what it asked for once it is done: text to
  // copy, a paste to ask for, and requests for the application, which may replace the tree.
  template <typename Input> bool run(Tree &tree, Node &node, bool keyed, Input input) const {
    auto document = document_.lock();
    if (!document) {
      return false;
    }
    auto &state = bind(node, *document);
    auto &session = state.session;
    if (tree.captured() == node.id) {
      tree.dropCapture();
      state.selecting = false;
    }
    auto before = std::make_tuple(session.selection, document->revision(), session.top,
                                  session.left, session.message, session.prompt.has_value(),
                                  session.span, session.keymap->mode(session));
    // A key clears what the status line said, unless the keys have no use for it, as a chord for
    // one of the window's commands (library/ui/commands.md#keys), which then reaches the window.
    auto said = session.message;
    if (keyed) {
      session.message.clear();
    }
    bool changed = input(session);
    if (keyed && !changed && session.message.empty()) {
      session.message = std::move(said);
    }
    if (session.reveal) {
      session.keepCaretShown();
    }
    changed = changed ||
              before != std::make_tuple(session.selection, document->revision(), session.top,
                                        session.left, session.message, session.prompt.has_value(),
                                        session.span, session.keymap->mode(session));
    after(tree, node, state);
    return changed;
  }
  void after(Tree &tree, Node &, EditorState &state) const {
    auto &session = state.session;
    if (session.copied) {
      tree.requestCopy(std::move(*session.copied), session.copiedKeep);
      session.copied.reset();
    }
    if (std::exchange(session.pasting, false)) {
      tree.requestEdit(Tree::Edit::Paste);
    }
    auto requests = std::exchange(session.requests, {});
    auto owner = session.options.owner.lock();
    auto requested = session.options.requested;
    if (!owner || !*owner || !requested) {
      return;
    }
    for (const auto &request : requests) {
      requested(request);
    }
  }

  // The offset a point is at: the boundary nearest it on the row under it, or the first or last row
  // shown above or below the text.
  static size_t hit(Session &session, float x, float y) {
    const auto &view = session.view;
    long row = static_cast<long>(std::floor((y - view.text.y) / view.cell.height));
    row = std::clamp(row, 0L, static_cast<long>(view.rows) - 1);
    auto place = session.down(session.top, static_cast<size_t>(row));
    float across = (x - view.text.x) / view.cell.width;
    auto column = static_cast<uint32_t>(std::max(0.0f, std::round(across)));
    if (!view.wrap) {
      column += session.left;
    }
    return session.atAcross(place, column);
  }
  // What a press selects by its clicks: a character, a word, or a line with its newline.
  static Match unit(Session &session, unsigned clicks, size_t at) {
    if (clicks == 2) {
      return session.wordAt(at);
    }
    if (clicks == 3) {
      auto line = session.lineOf(at);
      auto end = session.lineEnd(line);
      return {session.lineStart(line), end < session.size() ? end + 1 : end};
    }
    return {at, at};
  }
  // A drag extends from what the press selected, by the same unit.
  static void extend(EditorState &state, size_t at) {
    auto &session = state.session;
    if (state.clicks == 1) {
      session.moveTo(at, true);
      return;
    }
    auto range = unit(session, state.clicks, at);
    if (at < state.pressed.first) {
      session.select(state.pressed.last, range.first);
    } else {
      session.select(state.pressed.first, std::max(state.pressed.last, range.last));
    }
  }
  // The run of characters that are not white space around the caret, what Super+Shift+O sends with
  // nothing selected, as a path:line is.
  static std::string around(Session &session) {
    auto caret = session.selection.caret;
    auto line = session.lineOf(caret);
    auto start = session.lineStart(line);
    auto end = session.lineEnd(line);
    auto first = caret, last = caret;
    auto space = [&](size_t at) { return session.at(at) == ' ' || session.at(at) == '\t'; };
    while (first > start && !space(first - 1)) {
      --first;
    }
    while (last < end && !space(last)) {
      ++last;
    }
    return session.text(first, last);
  }
  // Moves a row for a held arrow, or a page for the channel. False at either end.
  bool step(EditorState &state) const {
    auto &session = state.session;
    bool up = state.part == ScrollPart::Up || state.part == ScrollPart::PageUp;
    bool page = state.part == ScrollPart::PageUp || state.part == ScrollPart::PageDown;
    long rows = page ? static_cast<long>(std::max<size_t>(1, session.shownRows() - 1)) : 1;
    return session.scroll(up ? -rows : rows);
  }
  static bool onArrow(const Tree &tree, const EditorState &state) {
    if (state.part != ScrollPart::Up && state.part != ScrollPart::Down) {
      return false;
    }
    const auto &bar = state.session.view.bar;
    return (state.part == ScrollPart::Up ? bar.up : bar.down)
        .contains(tree.pointerX(), tree.pointerY());
  }

  // What the end of the status line says of where the caret is, and where that starts, given its
  // width.
  static std::string ruler(Session &session) {
    auto [line, column] = session.place();
    return "Ln " + std::to_string(line) + ", Col " + std::to_string(column);
  }
  static float rulerLeft(const View &view, float width) {
    return view.status.x + view.status.width - 4 - ScrollBar::kWidth - width;
  }

  // Where the open prompt is in the status line, given the ruler's width: where what is typed
  // starts, how many of its columns are scrolled off the left to keep the caret in view, and the
  // caret.
  struct PromptPlace {
    float text = 0;
    uint32_t shift = 0;
    Rect caret;
  };
  static PromptPlace promptPlace(Session &session, float rulerWidth) {
    const auto &view = session.view;
    const auto &prompt = *session.prompt;
    const float cw = view.cell.width;
    auto label = session.layout.line(prompt.label, session.options.tabWidth);
    auto typed = session.layout.line(prompt.text, session.options.tabWidth);
    PromptPlace placed;
    placed.text = view.status.x + 4 + static_cast<float>(label->width()) * cw;
    auto column = typed->column(prompt.caret);
    auto room =
        static_cast<uint32_t>(std::max(1.0f, (rulerLeft(view, rulerWidth) - placed.text) / cw - 2));
    placed.shift = column > room ? column - room : 0;
    placed.caret = {placed.text + static_cast<float>(column - placed.shift) * cw, view.status.y + 2,
                    1, view.cell.height};
    return placed;
  }

  void paintRows(Painter &p, Session &session, const EditorState &state, bool focused,
                 bool active) const;
  void paintStatus(Painter &p, Session &session, bool focused) const;

  std::weak_ptr<Document> document_;
  Options options_;
};

// Draws text in a fixed-width face in pixels, at cell positions given in logical units.
struct Cells {
  SkCanvas &canvas;
  drawing::Text &face;
  float scale;
  Cell cell;

  int32_t pixel(float logical) const { return static_cast<int32_t>(std::lround(logical * scale)); }
  int32_t baseline(float top) const {
    const auto &metrics = face.metrics();
    float ink = static_cast<float>(metrics.ascent + metrics.descent) / scale;
    return pixel(top + (cell.height - ink) / 2 + static_cast<float>(metrics.ascent) / scale);
  }
  void draw(std::string_view text, float x, float top, uint32_t color) {
    SkAutoCanvasRestore restore(&canvas, true);
    canvas.scale(1 / scale, 1 / scale);
    face.draw(canvas, text, pixel(x), baseline(top), drawing::opaque(color));
  }
};

void EditorControl::paint(Painter &p, const Tree &tree, const Node &node,
                          const Shown &shown) const {
  const auto &colors = p.colors;
  auto bounds = node.bounds;
  p.ring(bounds, colors.shadow, colors.shadow);
  Rect inner{bounds.x + 1, bounds.y + 1, std::max(0.0f, bounds.width - 2),
             std::max(0.0f, bounds.height - 2)};
  p.box(inner, shown.available ? colors.window : colors.face);
  auto document = document_.lock();
  if (!document) {
    return;
  }
  auto &state = bind(node, *document);
  auto &session = state.session;
  bool focused = shown.focused && tree.focus() == node.id;
  {
    SkAutoCanvasRestore restore(&p.canvas, true);
    p.canvas.clipRect(rect(inner));
    paintRows(p, session, state, focused, shown.available);
    if (session.view.bar.shown) {
      p.scrollBar(session.view.bar, state.barPointed, state.part, state.sunk);
    }
    if (session.options.statusLine) {
      paintStatus(p, session, focused);
    }
  }
}

void EditorControl::paintRows(Painter &p, Session &session, const EditorState &, bool focused,
                              bool active) const {
  const auto &colors = p.colors;
  const auto &view = session.view;
  auto *face = p.faces.monospace() ? p.faces.monospace() : &p.faces.text();
  Cells cells{p.canvas, *face, p.scale(), view.cell};
  const float cw = view.cell.width, ch = view.cell.height;
  auto caret = session.selection.caret;
  auto caretLine = session.lineOf(caret);

  // What is selected, as a range of each line's columns or offsets.
  auto range = session.selectedRange();
  bool anything = !session.selection.empty() || session.span != Span::Characters;
  auto firstLine = session.lineOf(session.selection.first());
  auto lastLine = session.lineOf(session.selection.last());
  uint32_t blockLeft = 0, blockRight = 0;
  if (session.span == Span::Block) {
    auto a = session.column(session.selection.caret), b = session.column(session.selection.anchor);
    blockLeft = std::min(a, b);
    blockRight = std::max(a, b);
  }
  uint32_t selectionColor = focused ? colors.selection : colors.inactiveSelectionRow;
  uint32_t selectionText = focused ? colors.selectionText : colors.text;

  // Search matches in view are tinted, as is the caret's line when nothing is selected.
  auto lastShown = session.down(session.top, view.rows - 1);
  std::vector<Match> found;
  if (!session.highlight.empty()) {
    found = session.matches(session.highlight, session.lineStart(session.top.line),
                            session.lineEnd(lastShown.line));
  }

  SkAutoCanvasRestore restore(&p.canvas, true);
  p.canvas.clipRect(SkRect::MakeLTRB(view.gutter.x, view.text.y, view.text.x + view.text.width,
                                     view.text.y + view.text.height));
  if (view.gutter.width > 0) {
    p.box(view.gutter, colors.face);
    p.box({view.gutter.x + view.gutter.width - 1, view.gutter.y, 1, view.gutter.height},
          colors.shadow);
  }
  auto place = session.top;
  for (size_t row = 0; row < view.rows; ++row) {
    auto laid = session.line(place.line);
    auto start = session.lineStart(place.line);
    auto starts = laid->rows(view.wrap);
    size_t first = starts[std::min(place.row, starts.size() - 1)];
    size_t last = place.row + 1 < starts.size() ? starts[place.row + 1] : laid->count();
    bool lastRow = place.row + 1 >= starts.size();
    // The column at the row's left edge.
    uint32_t origin = view.wrap ? laid->columns[first] : session.left;
    float top = view.text.y + static_cast<float>(row) * ch;
    auto x = [&](uint32_t column) {
      return view.text.x + (static_cast<float>(column) - static_cast<float>(origin)) * cw;
    };
    auto xOf = [&](size_t offset) { return x(laid->column(offset - start)); };

    if (view.gutter.width > 0 && place.row == 0) {
      auto number = std::to_string(place.line + 1);
      float right = view.gutter.x + view.gutter.width - 4 - cw / 2;
      cells.draw(number, right - static_cast<float>(number.size()) * cw, top,
                 place.line == caretLine ? colors.text : colors.secondaryText);
    }
    if (session.options.highlightLine && !anything && place.line == caretLine && active) {
      p.box({view.text.x - 3, top, view.text.width + 3, ch}, colors.latched);
    }
    for (const auto &match : found) {
      auto lineOfMatch = session.lineOf(match.first);
      if (lineOfMatch != place.line) {
        continue;
      }
      float left = xOf(match.first), right = xOf(std::max(match.last, match.first));
      if (right == left) {
        right += cw;
      }
      p.box({left, top, right - left, ch}, colors.selectionRow);
    }

    // The selected part of this row, in columns.
    std::vector<Rect> selected;
    if (anything && place.line >= firstLine && place.line <= lastLine) {
      float rowLeft = x(laid->columns[first]);
      float rowRight = x(laid->columns[last]);
      if (session.span == Span::Lines) {
        selected.push_back({rowLeft, top, std::max(rowRight - rowLeft, 0.0f) + cw, ch});
      } else if (session.span == Span::Block) {
        float left = x(blockLeft), right = x(blockRight) + cw;
        selected.push_back({left, top, right - left, ch});
      } else {
        auto lineEnd = start + laid->text.size();
        auto from = std::max(range.first, start + laid->bounds[first]);
        auto to = std::min(range.last, start + laid->bounds[last]);
        if (from < to || (range.last > lineEnd && lastRow && from <= lineEnd)) {
          float left = xOf(from);
          float right = xOf(to);
          // A selection running on past the line's end takes its newline, shown as a cell.
          if (range.last > lineEnd && lastRow) {
            right = x(laid->width()) + cw;
          }
          selected.push_back({left, top, right - left, ch});
        }
      }
      for (const auto &box : selected) {
        p.box(box, selectionColor);
      }
    }

    // The row's characters: printable ASCII in runs, anything else alone, tabs as space and control
    // characters as ^X.
    auto drawRow = [&](uint32_t textColor, uint32_t quiet) {
      std::string run;
      uint32_t runColumn = 0;
      auto flush = [&] {
        if (!run.empty()) {
          cells.draw(run, x(runColumn), top, textColor);
          run.clear();
        }
      };
      auto rightEdge = origin + static_cast<uint32_t>(view.columns) + 2;
      for (auto index = first; index < last; ++index) {
        auto column = laid->columns[index];
        if (column + 2 < origin) {
          continue;
        }
        if (column > rightEdge) {
          break;
        }
        auto kind = laid->kinds[index];
        auto cluster =
            std::string_view(laid->text)
                .substr(laid->bounds[index], laid->bounds[index + 1] - laid->bounds[index]);
        if (kind == Line::Kind::Plain && column >= origin) {
          if (run.empty()) {
            runColumn = column;
          }
          if (session.options.whitespace && cluster == " ") {
            flush();
            cells.draw("\xc2\xb7", x(column), top, quiet);
            continue;
          }
          run += cluster;
          continue;
        }
        flush();
        switch (kind) {
        case Line::Kind::Tab:
          if (session.options.whitespace) {
            cells.draw("\xe2\x86\x92", x(column), top, quiet);
          }
          break;
        case Line::Kind::Control: {
          size_t offset = 0;
          auto character = text::next(cluster, offset);
          std::string shown = "^";
          shown += character == 0x7f ? '?' : static_cast<char>((character & 0x1f) + '@');
          cells.draw(shown, x(column), top, quiet);
          break;
        }
        case Line::Kind::Malformed:
          cells.draw("\xef\xbf\xbd", x(column), top, quiet);
          break;
        default:
          cells.draw(cluster, x(column), top, textColor);
          break;
        }
      }
      flush();
    };
    drawRow(active ? colors.text : colors.grayText, colors.grayText);
    if (focused) {
      for (const auto &box : selected) {
        SkAutoCanvasRestore clip(&p.canvas, true);
        p.canvas.clipRect(rect(box));
        drawRow(selectionText, selectionText);
      }
    }

    // The caret, on its row.
    auto caretPlace = session.placeOf(caret);
    if (caretPlace == place && active && !session.prompt) {
      auto shape = session.keymap->shape(session);
      float cx = xOf(caret);
      drawing::PixelGrid grid(p.canvas);
      if (shape == Shape::Bar) {
        if (focused) {
          p.box({grid.x(cx), top, std::max(grid.width(), 1.0f), ch}, colors.text);
        }
      } else {
        auto index = laid->index(caret - start);
        float width = index < laid->count()
                          ? std::max(1.0f, static_cast<float>(laid->columns[index + 1] -
                                                              laid->columns[index]))
                          : 1.0f;
        // On a tab, the box covers its last cell, as vi draws it.
        if (index < laid->count() && laid->kinds[index] == Line::Kind::Tab && width > 1) {
          cx = x(laid->columns[index + 1] - 1);
          width = 1;
        }
        Rect box{grid.x(cx), top, width * cw, ch};
        if (shape == Shape::Underline) {
          p.box({box.x, top + ch - 2, box.width, 2}, colors.text);
        } else if (focused) {
          p.box(box, colors.text);
          SkAutoCanvasRestore clip(&p.canvas, true);
          p.canvas.clipRect(rect(box));
          drawRow(colors.window, colors.window);
        } else {
          p.ring(box, colors.text, colors.text);
        }
      }
    }

    auto next = session.down(place, 1);
    if (next == place) {
      break;
    }
    place = next;
  }
}

void EditorControl::paintStatus(Painter &p, Session &session, bool focused) const {
  const auto &colors = p.colors;
  const auto &view = session.view;
  auto bar = view.status;
  p.box(bar, colors.face);
  p.box({bar.x, bar.y, bar.width, 1}, colors.shadow);
  // A prompt is typed in the document's cells, as the text it searches or commands is; what the
  // line says and where the caret is are in the UI font, as the window's other labels are.
  auto *face = p.faces.monospace() ? p.faces.monospace() : &p.faces.text();
  Cells cells{p.canvas, *face, p.scale(), view.cell};
  float top = bar.y + 2;
  float x = bar.x + 4;
  const float cw = view.cell.width;
  auto ruler = this->ruler(session);
  float rulerX = rulerLeft(view, p.width(ruler));
  SkAutoCanvasRestore restore(&p.canvas, true);
  p.canvas.clipRect(rect({bar.x, bar.y, bar.width, bar.height}));
  if (session.prompt) {
    const auto &prompt = *session.prompt;
    auto typed = session.layout.line(prompt.text, session.options.tabWidth);
    auto placed = promptPlace(session, p.width(ruler));
    cells.draw(prompt.label, x, top, colors.text);
    {
      SkAutoCanvasRestore clip(&p.canvas, true);
      p.canvas.clipRect(
          rect({placed.text, bar.y, std::max(0.0f, rulerX - placed.text - cw), bar.height}));
      cells.draw(prompt.text.substr(typed->at(placed.shift)), placed.text, top, colors.text);
    }
    if (focused) {
      drawing::PixelGrid grid(p.canvas);
      p.box({grid.x(placed.caret.x), top, std::max(grid.width(), 1.0f), view.cell.height},
            colors.text);
    }
  } else {
    auto said = !session.message.empty() ? session.message : session.keymap->mode(session);
    if (!said.empty()) {
      p.text(said, x, top, view.cell.height, colors.text);
    }
  }
  p.text(ruler, rulerX, top, view.cell.height, colors.secondaryText);
}
} // namespace

Element view(std::string key, std::weak_ptr<Document> document, Options options) {
  Element result;
  result.key = std::move(key);
  result.control = std::make_shared<const EditorControl>(std::move(document), std::move(options));
  result.width = fill();
  result.height = fill();
  return result;
}

namespace {
Session *sessionOf(const Node &node) {
  auto *state = stateOf<EditorState>(node);
  return state ? &const_cast<EditorState *>(state)->session : nullptr;
}
} // namespace

Selection Editor::selection(const Node &node) {
  auto *session = sessionOf(node);
  return session ? session->selection : Selection{};
}
std::string Editor::mode(const Node &node) {
  auto *session = sessionOf(node);
  return session && session->document ? session->keymap->mode(*session) : std::string();
}
std::string Editor::status(const Node &node) {
  auto *session = sessionOf(node);
  if (!session) {
    return {};
  }
  if (session->prompt) {
    return session->prompt->label + session->prompt->text;
  }
  return session->message.empty() && session->document ? session->keymap->mode(*session)
                                                       : session->message;
}
Options Editor::options(const Node &node) {
  auto *session = sessionOf(node);
  return session ? session->options : Options{};
}
std::pair<size_t, size_t> Editor::place(const Node &node) {
  auto *session = sessionOf(node);
  return session && session->document ? session->place() : std::pair<size_t, size_t>{1, 1};
}
size_t Editor::top(const Node &node) {
  auto *session = sessionOf(node);
  return session ? session->top.line : 0;
}
void Editor::moveTo(Tree &tree, std::string_view path, size_t line, size_t column) {
  const auto *found = tree.find(path);
  auto *node = found ? tree.node(found->id) : nullptr;
  if (!node || !node->element.control) {
    return;
  }
  const auto &control = dynamic_cast<const EditorControl &>(*node->element.control);
  control.withSession(*node, [&](Session &session) {
    auto index = std::min(line ? line - 1 : 0, session.lines() - 1);
    auto laid = session.line(index);
    auto character = std::min(column ? column - 1 : 0, laid->count());
    session.moveTo(session.lineStart(index) + laid->bounds[character]);
    session.center = true;
  });
}
void Editor::say(Tree &tree, std::string_view path, std::string message) {
  const auto *found = tree.find(path);
  auto *node = found ? tree.node(found->id) : nullptr;
  if (auto *session = node ? sessionOf(*node) : nullptr) {
    session->message = std::move(message);
  }
}
} // namespace desktop::ui::editor
