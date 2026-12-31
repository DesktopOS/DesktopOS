#include <algorithm>
#include <cmath>
#include <ctime>
#include <keyboard.capnp.h>
#include <optional>
#include <pointer.capnp.h>
#include <ui/input.h>
#include <utility>

namespace desktop::ui {
namespace {
// How far a touchpad's fingers must scroll across for a swipe to go back or forward, in 120ths of a
// detent: three detents, about 9 mm of travel at the compositor's 3 mm a detent.
constexpr int32_t kSwipeDistance = 3 * 120;

// The keys that do not type, by their framework names.
std::optional<Key> keyOf(::Key physical) {
  switch (physical) {
  case ::Key::TAB:
    return Key::Tab;
  case ::Key::ENTER:
  case ::Key::KP_ENTER:
    return Key::Enter;
  case ::Key::SPACE:
    return Key::Space;
  case ::Key::BACKSPACE:
    return Key::Backspace;
  case ::Key::DELETE:
    return Key::Delete;
  case ::Key::INSERT:
    return Key::Insert;
  case ::Key::LEFT:
    return Key::Left;
  case ::Key::RIGHT:
    return Key::Right;
  case ::Key::HOME:
    return Key::Home;
  case ::Key::END:
    return Key::End;
  case ::Key::UP:
    return Key::Up;
  case ::Key::DOWN:
    return Key::Down;
  case ::Key::PAGE_UP:
    return Key::PageUp;
  case ::Key::PAGE_DOWN:
    return Key::PageDown;
  case ::Key::ESCAPE:
    return Key::Escape;
  case ::Key::F1:
    return Key::F1;
  case ::Key::F2:
    return Key::F2;
  case ::Key::F3:
    return Key::F3;
  case ::Key::F4:
    return Key::F4;
  case ::Key::F5:
    return Key::F5;
  case ::Key::F6:
    return Key::F6;
  case ::Key::F7:
    return Key::F7;
  case ::Key::F8:
    return Key::F8;
  case ::Key::F9:
    return Key::F9;
  case ::Key::F10:
    return Key::F10;
  case ::Key::F11:
    return Key::F11;
  case ::Key::F12:
    return Key::F12;
  default:
    return std::nullopt;
  }
}
// The key Super is pressed with for a standard request, as a command's chord names it.
char requestKey(window::Input kind) {
  switch (kind) {
  case window::Input::kCopy:
    return 'c';
  case window::Input::kCut:
    return 'x';
  case window::Input::kPaste:
    return 'v';
  case window::Input::kSelectAll:
    return 'a';
  case window::Input::kSettings:
    return ',';
  case window::Input::kPlumb:
    return 'o';
  default:
    return 0;
  }
}

// The chord an event gives for a key pressed with Super, which the compositor sends as a standard
// request or, for another key that types, as that key. None for any other event.
std::optional<ChordPress> superChord(const window::Event &event) {
  if (auto letter = requestKey(event.kind)) {
    auto chord = Chord::request(letter);
    chord.shift = event.kind == window::Input::kPlumb;
    return ChordPress{std::move(chord)};
  }
  if (event.kind != window::Input::kChord || event.text.empty() ||
      keyOf(static_cast<::Key>(event.key))) {
    return std::nullopt;
  }
  auto chord = Chord::of({.shift = event.shift, .text = event.text});
  chord.super = true;
  return ChordPress{std::move(chord), event.keyAction == static_cast<uint8_t>(::KeyAction::REPEAT)};
}

// Follows a modifier key going down or up. Whether the key was one.
bool followModifier(::Key physical, bool press, bool &leftShift, bool &rightShift,
                    bool &leftControl, bool &rightControl, bool &leftAlt, bool &rightAlt) {
  switch (physical) {
  case ::Key::LEFT_SHIFT:
    leftShift = press;
    return true;
  case ::Key::RIGHT_SHIFT:
    rightShift = press;
    return true;
  case ::Key::LEFT_CONTROL:
    leftControl = press;
    return true;
  case ::Key::RIGHT_CONTROL:
    rightControl = press;
    return true;
  case ::Key::LEFT_ALT:
    leftAlt = press;
    return true;
  case ::Key::RIGHT_ALT:
    rightAlt = press;
    return true;
  default:
    return false;
  }
}
} // namespace

std::optional<ChordPress> ChordReader::accept(const window::Event &event) {
  if (event.kind == window::Input::kReset || event.kind == window::Input::kUnfocused ||
      event.kind == window::Input::kFocused) {
    leftShift_ = rightShift_ = leftControl_ = rightControl_ = leftAlt_ = rightAlt_ = false;
    return std::nullopt;
  }
  if (auto pressed = superChord(event)) {
    return pressed;
  }
  if (event.kind != window::Input::kKey) {
    return std::nullopt;
  }
  bool press = event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE);
  auto physical = static_cast<::Key>(event.key);
  if (followModifier(physical, press, leftShift_, rightShift_, leftControl_, rightControl_,
                     leftAlt_, rightAlt_) ||
      !press) {
    return std::nullopt;
  }
  KeyPress chord;
  chord.shift = leftShift_ || rightShift_;
  chord.control = leftControl_ || rightControl_;
  chord.alt = leftAlt_ || rightAlt_;
  if (auto named = keyOf(physical)) {
    chord.key = *named;
  } else if (!event.text.empty()) {
    chord.text = event.text;
  } else {
    return std::nullopt;
  }
  return ChordPress{Chord::of(chord), event.keyAction == static_cast<uint8_t>(::KeyAction::REPEAT)};
}

std::vector<window::Command> CommandExport::described(const Commands &commands) {
  std::vector<window::Command> described;
  for (const auto &command : commands.all()) {
    if (described.size() == window::kMaximumCommands) {
      break;
    }
    auto &told = described.emplace_back();
    told.id = command.id;
    told.title = command.title;
    told.keywords.assign(
        command.keywords.begin(),
        command.keywords.begin() +
            static_cast<ptrdiff_t>(std::min(command.keywords.size(), window::kMaximumKeywords)));
    told.keys = commands.chord(command).text();
    told.enabled = command.enabled;
    told.checked = command.checked;
    told.destructive = command.destructive;
    told.menu = command.menu;
    told.separated = command.separated;
    told.radio = command.radio;
  }
  return described;
}

base::Async<bool> CommandExport::send(window::Window &window) {
  if (sending_) {
    co_return false;
  }
  sending_ = true;
  sent_ = commands_.generation();
  auto described = CommandExport::described(commands_);
  bool told = true;
  if (described != told_) {
    told = co_await window.setCommands(described);
    if (told) {
      told_ = std::move(described);
    }
  }
  sending_ = false;
  co_return told;
}

bool CommandExport::accept(const window::Event &event) {
  if (event.kind != window::Input::kCommand) {
    return false;
  }
  commands_.run(event.command);
  return true;
}

bool BackForward::side(const window::Event &event) {
  return event.kind == window::Input::kButton &&
         (event.button == static_cast<uint16_t>(::Button::BACK) ||
          event.button == static_cast<uint16_t>(::Button::FORWARD));
}

// The side buttons act as they come up, as browsers have them. A touchpad's fingers moving mostly
// across and far enough go back, to what is on the left, or forward, as they lift; coasting after
// them goes nowhere. Natural scrolling turns the direction around with everything else that
// scrolls.
std::string_view BackForward::accept(const window::Event &event) {
  if (side(event)) {
    if (event.buttonAction != static_cast<uint8_t>(::ButtonAction::RELEASE)) {
      return {};
    }
    return event.button == static_cast<uint16_t>(::Button::BACK) ? "back" : "forward";
  }
  if (event.kind == window::Input::kReset) {
    swipe_.reset();
    return {};
  }
  if (event.kind != window::Input::kScroll) {
    return {};
  }
  using window::ScrollPhase;
  if (event.scrollPhase == ScrollPhase::kBegan) {
    swipe_.emplace(0, 0);
  }
  if (swipe_ &&
      (event.scrollPhase == ScrollPhase::kBegan || event.scrollPhase == ScrollPhase::kChanged)) {
    swipe_->first += event.scrollHorizontal;
    swipe_->second += event.scrollVertical;
  }
  if (swipe_ && event.scrollPhase == ScrollPhase::kEnded) {
    auto [across, down] = *swipe_;
    swipe_.reset();
    if (std::abs(across) >= kSwipeDistance && std::abs(across) >= 2 * std::abs(down)) {
      return across < 0 ? "back" : "forward";
    }
  }
  return {};
}

bool Input::accept(Tree &tree, const window::Event &event, const Id &popupTrigger) {
  unclaimed_.reset();
  unclaimedCommand_ = {};
  if (event.kind == window::Input::kReset || event.kind == window::Input::kUnfocused ||
      event.kind == window::Input::kFocused) {
    // Losing the focus or the input ends clipboard work. Regaining the focus does not: a window
    // host's overlay popup hands it back just after its menu asks for an edit, and the host passes
    // on no loss while the popup has it.
    if (event.kind != window::Input::kFocused) {
      ++clipboardGeneration_;
      clipboard_.reset();
    }
    clicks_ = 0;
    leftShift_ = rightShift_ = false;
    leftControl_ = rightControl_ = leftAlt_ = rightAlt_ = false;
    tree.focusWindow(event.kind == window::Input::kFocused);
    // A held press ends with the window's focus, and with lost input, which may have held its
    // release.
    if (event.kind != window::Input::kFocused) {
      tree.cancel();
    }
    if (event.kind == window::Input::kReset) {
      tree.unhover();
      // Lost input may have held a drag's end, so a drag over the window or from it is over.
      offer_.reset();
      answer_.reset();
      dropping_.reset();
      tree.dragLeave();
      tree.dragEnded();
    }
    return true;
  }
  // A drag over the window, from another or from this one: the tree says what a drop would do,
  // which drag() tells the compositor, and a drop's items are read there too.
  if (event.kind == window::Input::kDragEnter) {
    offer_ = DragOffer{event.formats, event.dragActions, tree.dragging()};
    return dragOver(tree, static_cast<float>(event.x), static_cast<float>(event.y), true);
  }
  if (event.kind == window::Input::kDragMotion) {
    if (!offer_) {
      return false;
    }
    offer_->actions = event.dragActions;
    return dragOver(tree, static_cast<float>(event.x), static_cast<float>(event.y), false);
  }
  if (event.kind == window::Input::kDragLeave || event.kind == window::Input::kDrop) {
    if (event.kind == window::Input::kDrop && offer_) {
      dropping_ =
          Dropping{static_cast<float>(event.x), static_cast<float>(event.y), event.dragAction};
    }
    offer_.reset();
    answer_.reset();
    answered_ = window::kDragNone;
    return event.kind == window::Input::kDragLeave && tree.dragLeave();
  }
  if (event.kind == window::Input::kDragEnded) {
    return tree.dragEnded();
  }
  // A secret field's text is never sent anywhere. A request the tree has no use for is the
  // window's commands'.
  if (event.kind == window::Input::kPlumb) {
    if (auto target = tree.textTarget(); target && !target->secret && !target->plumbed.empty()) {
      plumb_ = std::move(target->plumbed);
    } else {
      unclaimed_ = superChord(event);
    }
    return false;
  }
  if (event.kind == window::Input::kSettings) {
    unclaimed_ = superChord(event);
    return false;
  }
  if (event.kind == window::Input::kSelectAll) {
    if (tree.selectAll()) {
      return true;
    }
    unclaimed_ = superChord(event);
    return false;
  }
  // Super+Z, F and G, and the same with Shift, are the focused control's where it has a use for
  // them, and the window's commands' where not, as every other key with Super is.
  if (event.kind == window::Input::kChord) {
    clicks_ = 0;
    auto pressed = superChord(event);
    if (!pressed) {
      return false;
    }
    const auto &chord = pressed->chord;
    using Search = Tree::Search;
    auto taken = chord.character == "z" ? tree.undo(chord.shift)
                 : chord.character == "g"
                     ? tree.search(chord.shift ? Search::Previous : Search::Next)
                 : chord.character == "f" && !pressed->repeat
                     ? tree.search(chord.shift ? Search::Replace : Search::Find)
                     : false;
    if (taken) {
      return true;
    }
    unclaimed_ = std::move(pressed);
    return false;
  }
  // Inserted text is typed, whatever is held on the keyboard.
  if (event.kind == window::Input::kText) {
    clicks_ = 0;
    return tree.text(event.text);
  }
  if (event.kind == window::Input::kCopy || event.kind == window::Input::kCut ||
      event.kind == window::Input::kPaste) {
    auto target = tree.textTarget();
    if (clipboard_ || !target ||
        (event.kind != window::Input::kPaste && target->selected.empty())) {
      if (!clipboard_) {
        unclaimed_ = superChord(event);
      }
      return false;
    }
    auto kind = event.kind == window::Input::kCopy  ? Tree::Edit::Copy
                : event.kind == window::Input::kCut ? Tree::Edit::Cut
                                                    : Tree::Edit::Paste;
    clipboard_ = ClipboardRequest{kind, std::move(*target)};
    return false;
  }
  // A crossing repaints and a report inside the same control does not, which is what the answer
  // from hover() says. Window focus is left alone: the pointer is over what it is over whether or
  // not this window is the one being typed at.
  if (event.kind == window::Input::kMotion || event.kind == window::Input::kEnter) {
    if (std::abs(event.x - clickX_) > 4 || std::abs(event.y - clickY_) > 4) {
      clicks_ = 0;
    }
    return tree.hover(event.x, event.y);
  }
  if (event.kind == window::Input::kLeave) {
    return tree.unhover();
  }
  // The side buttons and a swipe across go back and forward; nothing in the tree takes either.
  unclaimedCommand_ = going_.accept(event);
  if (event.kind == window::Input::kButton && BackForward::side(event)) {
    return false;
  }
  // The right button is a secondary press, as for a text field's context menu. It ends a run of
  // left clicks.
  if (event.kind == window::Input::kButton &&
      event.button == static_cast<uint16_t>(::Button::RIGHT)) {
    clicks_ = 0;
    return event.buttonAction == static_cast<uint8_t>(::ButtonAction::PRESS) &&
           tree.context(static_cast<float>(event.x), static_cast<float>(event.y));
  }
  if (event.kind == window::Input::kButton &&
      event.button == static_cast<uint16_t>(::Button::MIDDLE)) {
    clicks_ = 0;
    return event.buttonAction == static_cast<uint8_t>(::ButtonAction::PRESS) &&
           tree.aside(static_cast<float>(event.x), static_cast<float>(event.y));
  }
  if (event.kind == window::Input::kButton &&
      event.button == static_cast<uint16_t>(::Button::LEFT)) {
    if (event.buttonAction == static_cast<uint8_t>(::ButtonAction::PRESS)) {
      if (event.dismissedPopup && !popupTrigger.empty()) {
        if (const auto *trigger = tree.find(popupTrigger);
            trigger && trigger->bounds.contains(event.x, event.y)) {
          clicks_ = 0;
          tree.cancel();
          return true;
        }
      }
      timespec time{};
      bool timed = clock_gettime(CLOCK_MONOTONIC, &time) == 0;
      uint64_t now = uint64_t(time.tv_sec) * 1000000 + time.tv_nsec / 1000;
      bool control = leftControl_ || rightControl_;
      bool adjacent = !leftShift_ && !rightShift_ && !control && timed && clicks_ &&
                      now >= clickTime_ && now - clickTime_ <= 500000 &&
                      std::abs(event.x - clickX_) <= 4 && std::abs(event.y - clickY_) <= 4 &&
                      tree.focus() == clickField_;
      clicks_ = adjacent ? clicks_ % 3 + 1 : 1;
      clickTime_ = now;
      clickX_ = event.x;
      clickY_ = event.y;
      bool changed = tree.press(event.x, event.y, leftShift_ || rightShift_, clicks_, control);
      clickField_ = tree.focus();
      return changed;
    }
    if (event.buttonAction == static_cast<uint8_t>(::ButtonAction::RELEASE)) {
      return tree.release(event.x, event.y);
    }
  }
  // Scrolling arrives in 120ths of a detent; see window.capnp. Nothing in the tree scrolls across,
  // which leaves that to swipes.
  if (event.kind == window::Input::kScroll) {
    if (!event.scrollVertical) {
      return false;
    }
    return tree.wheel(event.x, event.y, -float(event.scrollVertical) * kWheelDetent / 120);
  }
  if (event.kind != window::Input::kKey) {
    return false;
  }
  bool press = event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE);
  bool repeat = event.keyAction == static_cast<uint8_t>(::KeyAction::REPEAT);
  auto physical = static_cast<::Key>(event.key);
  if (followModifier(physical, press, leftShift_, rightShift_, leftControl_, rightControl_,
                     leftAlt_, rightAlt_)) {
    return false;
  }
  // Space acts on its release, so its release is the one key-up the tree hears.
  if (physical == ::Key::SPACE && !press) {
    return tree.keyUp(Key::Space);
  }
  if (!press) {
    return false;
  }
  clicks_ = 0;
  KeyPress chord;
  chord.shift = leftShift_ || rightShift_;
  chord.control = leftControl_ || rightControl_;
  chord.alt = leftAlt_ || rightAlt_;
  chord.repeat = repeat;
  // A key no control took is the window's commands'.
  if (auto named = keyOf(physical)) {
    chord.key = *named;
    if (tree.key(chord)) {
      return true;
    }
    // A space no control took is typed.
    if (physical == ::Key::SPACE && !chord.control && !chord.alt && tree.text(" ")) {
      return true;
    }
    unclaimed_ = ChordPress{Chord::of(chord), repeat};
    if (chord.alt && !chord.control && !chord.shift) {
      unclaimedCommand_ = *named == Key::Left    ? "back"
                          : *named == Key::Right ? "forward"
                                                 : std::string_view();
    }
    return false;
  }
  // What the key types, from the compositor's keymap (window::Event::text): typed text without
  // Control or Alt, and the chord with either, or without them where no control types it.
  if (event.text.empty()) {
    return false;
  }
  if (!chord.control && !chord.alt && tree.text(event.text)) {
    return true;
  }
  chord.key = Key::Character;
  chord.text = event.text;
  if (tree.key(chord)) {
    return true;
  }
  unclaimed_ = ChordPress{Chord::of(chord), repeat};
  return false;
}

bool Input::dragOver(Tree &tree, float x, float y, bool entered) {
  dragX_ = x;
  dragY_ = y;
  offer_->own = tree.dragging();
  bool changed = false;
  auto action = tree.dragOver(x, y, *offer_, changed);
  // Every entry is answered, since the compositor forgets an answer as the drag leaves; after
  // that, only a change.
  if (entered || action != (answer_ ? *answer_ : answered_)) {
    answer_ = action;
  }
  return changed;
}

bool Input::redrag(Tree &tree) { return offer_ && dragOver(tree, dragX_, dragY_, false); }

base::Async<bool> Input::drag(Tree &tree, window::Window &window) {
  if (auto answer = std::exchange(answer_, std::nullopt)) {
    answered_ = *answer;
    (void)co_await window.acceptDrag(*answer);
  }
  auto dropping = std::exchange(dropping_, std::nullopt);
  if (!dropping) {
    co_return false;
  }
  std::vector<window::ClipboardItem> items;
  if (!co_await window.dropped(items)) {
    tree.dragLeave();
    co_return true;
  }
  co_return tree.drop(dropping->x, dropping->y, dropping->action, std::move(items));
}

void Input::copy(std::string text, window::ClipboardKeep keep) {
  // An edit already waiting goes first; this one is written after it.
  copies_.emplace_back(std::move(text), keep);
}

base::Async<bool> Input::clipboard(Tree &tree, window::Window &window) {
  auto generation = clipboardGeneration_;
  // Text a control asked to have copied is written as it asked, whatever has focus since.
  for (auto copies = std::exchange(copies_, {}); auto &[text, keep] : copies) {
    (void)co_await window.writeClipboard(text, {.keep = keep});
  }
  auto pending = std::exchange(clipboard_, {});
  if (!pending) {
    co_return false;
  }
  if (pending->kind != Tree::Edit::Paste) {
    bool copied = co_await window.writeClipboard(pending->target.selected);
    co_return copied &&generation == clipboardGeneration_ &&
        pending->kind == Tree::Edit::Cut &&tree.edit(pending->target, Tree::Edit::Cut);
  }
  // The control decides what of the text it takes: a field the first line. A clipboard without
  // text pastes nothing, which the control hears too, as an editor falls back on what it yanked.
  std::string text;
  bool read = co_await window.readClipboard(text);
  if (generation != clipboardGeneration_) {
    co_return false;
  }
  co_return tree.edit(pending->target, Tree::Edit::Paste,
                      read && !text.empty() ? std::optional<std::string>(std::move(text))
                                            : std::nullopt);
}
} // namespace desktop::ui
