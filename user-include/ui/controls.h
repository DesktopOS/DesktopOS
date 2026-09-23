#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::ui {
// State, bindings and callbacks belong to one UI thread.
template <typename T> class Binding {
public:
  Binding() = default;
  explicit Binding(std::weak_ptr<T> value) : value_(std::move(value)) {}
  bool valid() const { return !value_.expired(); }
  T get() const {
    auto value = value_.lock();
    return value ? *value : T{};
  }
  void set(T value) const {
    if (auto owned = value_.lock()) {
      *owned = std::move(value);
    }
  }

private:
  std::weak_ptr<T> value_;
};

template <typename T> class State {
public:
  explicit State(T value) : value_(std::make_shared<T>(std::move(value))) {}
  State(const State &) = delete;
  State &operator=(const State &) = delete;
  Binding<T> bind() const { return Binding<T>(value_); }
  const T &get() const { return *value_; }
  void set(T value) { *value_ = std::move(value); }

private:
  std::shared_ptr<T> value_;
};

// Invalidate before stopping/draining asynchronous work that references the view.
class Lifetime {
public:
  Lifetime() = default;
  ~Lifetime() { cancel(); }
  Lifetime(const Lifetime &) = delete;
  Lifetime &operator=(const Lifetime &) = delete;
  std::weak_ptr<bool> token() const { return alive_; }
  void cancel() { *alive_ = false; }

private:
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
struct Action {
  std::weak_ptr<bool> owner;
  std::function<void()> callback;
  bool valid() const {
    auto alive = owner.lock();
    return alive && *alive && bool(callback);
  }
  void invoke() const {
    if (valid()) {
      callback();
    }
  }
};

enum class Role { Row, Column, Scroll, Label, TextField, Button, Checkbox, Icon };

// Which picture an Icon draws. One role with a glyph rather than a role per picture: what the
// pictures share is a fixed square that is hit-tested, hovers and activates on a press, and writing
// that once is worth more than each of them having its own case in two files.
enum class Icon : uint8_t {
  None,

  // A battery, filled in proportion to `value` and with a bolt across it when `checked` is set.
  // A negative `value` draws an empty outline, which is a reading the firmware would not give
  // rather than a battery that is flat.
  Battery,

  // A ring with a gap at the top and a stem through it.
  Power,
};

using Id = std::string;
struct Element {
  Id id;
  Role role = Role::Label;
  std::string label;
  bool enabled = true;
  bool compact = false; // Text fields use the label as a hint instead of a caption.
  float height = 0;
  float width = 0; // Rows share remaining width among children whose width is zero.

  // Which picture an Icon draws, and how full it is: 0 to 1, or negative for no reading. Ignored by
  // every other role.
  Icon icon = Icon::None;
  float value = 0;

  Binding<std::string> text;
  Binding<bool> checked;
  Action action;
  std::vector<Element> children;
};
Export Element row(Id id, std::vector<Element> children);
Export Element column(Id id, std::vector<Element> children);
Export Element scroll(Id id, std::vector<Element> children, float height = 0);
Export Element label(Id id, std::string text);
Export Element field(Id id, std::string name, Binding<std::string> value, bool compact = false);
Export Element button(Id id, std::string name, Action action, bool enabled = true);
Export Element checkbox(Id id, std::string name, Binding<bool> value);

// A picture that can be pressed. `name` is what it is, and is not drawn -- an icon is a picture
// precisely because there is no room for the words. An Icon with no action is drawn and not
// pressed, which is what a reading rather than a control is.
Export Element icon(Id id, Icon glyph, std::string name, Action action = {}, float value = 0);

// Nothing, taking whatever width is left over.
//
// A row shares its remaining width among the children whose width is zero, so one of these between
// two groups is what puts the second group against the right edge. There is no alignment property
// and this is why there does not need to be one.
Export Element spacer(Id id);

struct Export Rect {
  float x = 0, y = 0, width = 0, height = 0;
  bool contains(float px, float py) const;
};
struct Node {
  Element element;
  Rect bounds, clip;
  size_t caret = 0;
  float offset = 0, contentHeight = 0;
  std::vector<Node> children;
};
enum class Key {
  Tab,
  Enter,
  Space,
  Backspace,
  Delete,
  Left,
  Right,
  Home,
  End,
  Up,
  Down,
  PageUp,
  PageDown
};

// Global IDs preserve caret, focus and scroll state only while the role also matches.
// Declarations own callbacks; bindings weakly reference application-owned state.
class Export Tree {
public:
  bool update(Element root);
  void layout(float width, float height, float padding = 16);
  bool key(Key key, bool reverse = false, bool repeat = false);
  bool text(std::string value);
  bool pointer(float x, float y);
  bool wheel(float x, float y, float distance);

  // Which enabled control the pointer is over, and whether that changed. Callers repaint on the
  // answer, so a report that crosses no boundary costs nothing. Hover is the pointer's and not the
  // keyboard's: it survives the window losing focus and is dropped only when the pointer leaves or
  // queued input was lost.
  bool hover(float x, float y);
  bool unhover();
  const Id &hovered() const { return hovered_; }

  // The cursor the control under the pointer wants, by its name in the Cursors icon set: the I-beam
  // over a text field and the arrow elsewhere. A caller hands it to window::Window::setCursor when
  // it changes.
  std::string_view cursor() const;

  void focusWindow(bool focused);
  const Id &focus() const { return focus_; }
  const Node &root() const { return root_; }
  const Node *find(const Id &id) const;
  bool active() const { return active_; }

private:
  Node *findMutable(const Id &id);
  void revealFocus();
  bool exchangeHover(Id id);
  Node root_;
  Id focus_;
  Id hovered_;
  float width_ = 0, height_ = 0, padding_ = 16;
  bool active_ = true;
};
Export bool enabled(const Element &element);
} // namespace desktop::ui
