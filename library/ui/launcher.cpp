#include <algorithm>
#include <base/log.h>
#include <ctime>
#include <keyboard.capnp.h>
#include <limits>
#include <optional>
#include <settings/state.h>
#include <sys/stat.h>
#include <ui/input.h>
#include <ui/launcher/panel.h>
#include <utility>

namespace desktop::ui::launcher {
namespace {

// The compact field's height before the text grows, the space between it and the rows, and between
// the rows and their scroll bar.
constexpr float kFieldHeight = 22;
constexpr float kGap = 6;
constexpr float kBarGap = 4;

int64_t seconds() { return static_cast<int64_t>(std::time(nullptr)); }

} // namespace

Panel::Panel(Options options, Hooks hooks)
    : options_(std::move(options)), hooks_(std::move(hooks)) {
  model_.setCommands(options_.commands);
}

void Panel::reset() {
  loadHistory();
  model_.reset(seconds());
  query_.set("");
  offset_ = 0;
}

void Panel::reset(std::string_view identity) {
  reset();
  (void)model_.openMenu(identity, seconds());
}

void Panel::type(std::string text) { query_.set(std::move(text)); }

Element Panel::content(float granted) {
  granted_ = granted;
  auto now = seconds();
  if (model_.type(query_.get(), now)) {
    offset_ = 0;
  }
  const auto &rows = model_.rows();
  auto selected = model_.selected();
  auto room = this->room();
  auto total = topOf(rows.size());
  auto scrolls = total > room;
  if (scrolls) {
    reveal();
  }
  offset_ = scrolls ? std::clamp(offset_, 0.0f, total - room) : 0;

  auto path = model_.path();
  auto hint = options_.hint;
  if (!path.empty()) {
    hint = path.front();
    for (size_t index = 1; index < path.size(); ++index) {
      hint += " › " + path[index];
    }
  }
  auto field = ui::field("search", hint, query_.bind(), {.compact = true, .maxLength = 256});
  field.width = fill();
  // Inside a menu, the back button before the field. The field is in the same row either way, so
  // it keeps its focus as the button comes and goes.
  std::vector<Element> above;
  if (!path.empty()) {
    above.push_back(
        launcher::back("back", kFieldHeight + growth_, {lifetime_.token(), [this] { back(); }}));
  }
  above.push_back(std::move(field));
  auto heading = ui::row("top", std::move(above), {.gap = kBarGap});

  std::vector<Element> children;
  auto wheel = [this, token = lifetime_.token()](float distance) {
    auto live = token.lock();
    return live && *live && scrollTo(offset_ + distance);
  };
  // Every row with any of it in the room, and how much of the first is above it.
  float hidden = 0;
  for (auto [index, top] = std::pair(size_t(0), -offset_); index < rows.size() && top < room;
       ++index) {
    auto from = std::exchange(top, top + rowHeight(index));
    if (top <= 0) {
      continue;
    }
    if (children.empty()) {
      hidden = -from;
    }
    const auto &row = rows[index];
    auto key = "row-" + std::to_string(index);
    if (row.kind == Row::Kind::kSeparator) {
      children.push_back(launcher::separator(std::move(key)));
      continue;
    }
    Look look;
    look.name = row.name;
    // Where a search result lives; browsing, the keys that choose it.
    look.detail = row.path.empty() ? row.shortcut : row.path;
    look.menu = row.kind == Row::Kind::kMenu;
    look.selected = index == selected;
    look.confirming = look.selected && model_.confirming() == row.identity;
    look.disabled = !row.enabled;
    look.checked = row.checked;
    look.radio = row.radio;
    if (hooks_.look) {
      hooks_.look(row, look);
    }
    children.push_back(launcher::row(
        std::move(key), std::move(look),
        {lifetime_.token(), [this, index] { apply(model_.choose(index, seconds()), true); }},
        kRowHeight + growth_));
  }
  if (rows.empty()) {
    total = kRowHeight + growth_;
    auto empty = label("empty", "Nothing here", LabelStyle::Secondary);
    empty.height = total;
    children.push_back(std::move(empty));
  }

  // The rows, beside their scroll bar when they do not fit.
  auto list = launcher::list("rows", std::move(children), scrolls ? room : total, hidden, wheel);
  if (scrolls) {
    auto to = [this, token = lifetime_.token()](float wanted) {
      if (auto live = token.lock(); live && *live) {
        scrollTo(wanted);
      }
    };
    auto bar = launcher::scrollBar("scroll", {.content = total, .shown = room, .offset = offset_},
                                   std::move(to), wheel);
    list = ui::row("list", {std::move(list), std::move(bar)}, {.gap = kBarGap});
    list.height = room;
  }
  return column("launcher", {std::move(heading), std::move(list)}, {.gap = kGap});
}

float Panel::height() const {
  const auto &rows = model_.rows();
  return 2 * options_.padding + kFieldHeight + growth_ + kGap +
         (rows.empty() ? kRowHeight + growth_ : topOf(rows.size()));
}

float Panel::rowHeight(size_t index) const {
  const auto &rows = model_.rows();
  return index < rows.size() && rows[index].kind == Row::Kind::kSeparator ? kSeparatorHeight
                                                                          : kRowHeight + growth_;
}

float Panel::topOf(size_t index) const {
  float top = 0;
  for (size_t before = 0; before < index; ++before) {
    top += rowHeight(before);
  }
  return top;
}

float Panel::room() const {
  if (granted_ <= 0) {
    return std::numeric_limits<float>::infinity();
  }
  return std::max(kRowHeight + growth_,
                  granted_ - 2 * options_.padding - kFieldHeight - growth_ - kGap);
}

void Panel::reveal() {
  auto selected = model_.selected();
  auto top = topOf(selected);
  offset_ = std::min(std::max(offset_, top + rowHeight(selected) - room()), top);
}

bool Panel::scrollTo(float offset) {
  const auto &rows = model_.rows();
  auto room = this->room();
  offset = std::clamp(offset, 0.0f, std::max(0.0f, topOf(rows.size()) - room));
  if (offset == offset_) {
    return false;
  }
  offset_ = offset;
  // The selection stays whole in view, so scrolling past it moves it to the nearest row that is.
  std::optional<size_t> first, last;
  float top = 0;
  for (size_t index = 0; index < rows.size(); ++index) {
    auto from = std::exchange(top, top + rowHeight(index));
    if (from >= offset_ && top <= offset_ + room && rows[index].kind != Row::Kind::kSeparator) {
      first = first.value_or(index);
      last = index;
    }
  }
  if (first) {
    model_.selectIndex(std::clamp(model_.selected(), *first, *last));
  }
  if (hooks_.invalidate) {
    hooks_.invalidate();
  }
  return true;
}

// Carries out what the model asked for after a key or a click. The hooks may close the surface, so
// what the outcome names is copied out first.
void Panel::apply(const Outcome &outcome, bool chose) {
  auto run = outcome.action ? outcome.action->run : outcome.then;
  auto command = outcome.command;
  if (outcome.query) {
    query_.set(*outcome.query);
    offset_ = 0;
  }
  if (chose) {
    saveHistory();
  }
  if (outcome.close && hooks_.close) {
    hooks_.close();
  }
  if (run) {
    run();
  }
  if (!command.empty() && hooks_.command) {
    hooks_.command(std::move(command));
  }
  if (hooks_.invalidate) {
    hooks_.invalidate();
  }
}

void Panel::back() {
  auto now = seconds();
  model_.type(query_.get(), now);
  apply(model_.key(Key::kBack, now), false);
}

// Left, Right and Backspace are the field's unless nothing is typed. A side button or swipe back
// goes up a level as the back button does; forward has nowhere to go.
bool Panel::accept(const window::Event &event) {
  if (going_.accept(event) == "back") {
    back();
    return true;
  }
  if (BackForward::side(event)) {
    return true;
  }
  // Followed through every event, releases and focus too, for the modifiers held.
  auto chord = chords_.accept(event);
  if (event.kind != window::Input::kKey ||
      event.keyAction == static_cast<uint8_t>(::KeyAction::RELEASE)) {
    return false;
  }
  Key key;
  // The motions Control makes with a letter are the arrow keys', and so the list's where those are,
  // and Control+H is Backspace.
  auto physical = static_cast<::Key>(event.key);
  if (chord && chord->chord.control && !chord->chord.alt && !chord->chord.shift &&
      chord->chord.character.size() == 1) {
    switch (motionOf(chord->chord.character[0]).value_or(ui::Key::Character)) {
    case ui::Key::Up:
      physical = ::Key::UP;
      break;
    case ui::Key::Down:
      physical = ::Key::DOWN;
      break;
    case ui::Key::Left:
      physical = ::Key::LEFT;
      break;
    case ui::Key::Right:
      physical = ::Key::RIGHT;
      break;
    default:
      if (chord->chord.character == "h") {
        physical = ::Key::BACKSPACE;
      }
      break;
    }
  }
  // Ctrl+Shift+P and Shift+Delete act on the selected row where it takes them, and are the field's
  // otherwise.
  if (chord &&
      (chord->chord ==
       Chord{.key = ui::Key::Character, .character = "p", .control = true, .shift = true})) {
    key = Key::kPin;
  } else if (chord && (chord->chord == Chord{.key = ui::Key::Delete, .shift = true})) {
    key = Key::kForget;
  } else {
    switch (physical) {
    case ::Key::UP:
      key = Key::kUp;
      break;
    case ::Key::DOWN:
      key = Key::kDown;
      break;
    case ::Key::ENTER:
    case ::Key::KP_ENTER:
      key = Key::kEnter;
      break;
    case ::Key::LEFT:
      key = Key::kLeft;
      break;
    case ::Key::RIGHT:
      key = Key::kRight;
      break;
    case ::Key::BACKSPACE:
      key = Key::kBackspace;
      break;
    case ::Key::ESCAPE:
      key = Key::kEscape;
      break;
    default:
      return false;
    }
  }
  auto now = seconds();
  model_.type(query_.get(), now);
  auto outcome = model_.key(key, now);
  auto taken = key == Key::kUp || key == Key::kDown || key == Key::kEnter || key == Key::kEscape ||
               outcome.changed || outcome.close;
  apply(outcome, key == Key::kEnter);
  return taken;
}

// History is kept in the owner's state on the user volume, which may attach after the owner
// starts; until it has been read, nothing is written over it.
void Panel::loadHistory() {
  if (historyRead_ || options_.history.empty()) {
    return;
  }
  struct stat user{};
  if (::stat("/User", &user) != 0 || !S_ISDIR(user.st_mode)) {
    return;
  }
  historyRead_ = true;
  settings::Value value;
  settings::Diagnostic error;
  bool missing = false;
  if (!settings::state::read(options_.history, value, missing, error)) {
    if (!missing) {
      base::logWarning("The launcher's history could not be read (%s); it is started again.",
                       error.format().c_str());
    }
    return;
  }
  const auto *uses = value.find("uses");
  if (!uses || !uses->isObject()) {
    base::logWarning("%s is not a launcher's history; it is started again.",
                     options_.history.c_str());
    return;
  }
  std::map<std::string, History::Use> restored;
  for (const auto &[identity, use] : uses->asObject()) {
    const auto *count = use.find("count");
    const auto *last = use.find("last");
    if (count && count->isInteger() && count->asInteger() > 0 && last && last->isInteger()) {
      restored[identity] = {static_cast<uint32_t>(count->asInteger()), last->asInteger()};
    }
  }
  model_.history().restore(std::move(restored));
}

void Panel::saveHistory() {
  if (!historyRead_) {
    return;
  }
  settings::Value::Object uses;
  for (const auto &[identity, use] : model_.history().uses()) {
    uses.emplace_back(identity, settings::Value(settings::Value::Object{
                                    {"count", settings::Value(static_cast<int64_t>(use.count))},
                                    {"last", settings::Value(use.last)}}));
  }
  settings::Diagnostic error;
  if (!settings::state::write(
          options_.history,
          settings::Value(settings::Value::Object{{"uses", settings::Value(std::move(uses))}}),
          error)) {
    base::logWarning("Could not keep the launcher's history: %s.", error.format().c_str());
  }
}

} // namespace desktop::ui::launcher
