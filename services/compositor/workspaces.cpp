/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Task contexts, one shown at a time
 *   Desktop Core Program
 **********************************************************/
#include "workspaces.h"
#include <algorithm>
#include <limits>
#include <utility>

namespace desktop::compositor {
namespace {

using settings::Value;

// Bumped when the saved form changes in a way an older reader would misread.
constexpr int64_t kSavedVersion = 1;

Value rectangleValue(const Rectangle &area) {
  return Value(Value::Array{
      Value(static_cast<int64_t>(area.x)), Value(static_cast<int64_t>(area.y)),
      Value(static_cast<int64_t>(area.width)), Value(static_cast<int64_t>(area.height))});
}

// A whole number between `low` and `high`, or none.
std::optional<uint32_t> unsignedOf(const Value *value, uint32_t low = 0,
                                   uint32_t high = std::numeric_limits<uint32_t>::max()) {
  if (value == nullptr || !value->isInteger() || value->asInteger() < low ||
      value->asInteger() > high) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(value->asInteger());
}

std::optional<Rectangle> rectangleOf(const Value *value) {
  if (value == nullptr || !value->isArray() || value->asArray().size() != 4) {
    return std::nullopt;
  }
  const auto &parts = value->asArray();
  auto x = unsignedOf(&parts[0]);
  auto y = unsignedOf(&parts[1]);
  auto width = unsignedOf(&parts[2], 1);
  auto height = unsignedOf(&parts[3], 1);
  if (!x || !y || !width || !height) {
    return std::nullopt;
  }
  return Rectangle{*x, *y, *width, *height};
}

Value shapeValue(const Layout::Shape &shape) {
  Value::Object object;
  if (shape.leaf()) {
    object.emplace_back("stack", Value(static_cast<int64_t>(shape.stack)));
  } else {
    object.emplace_back("split",
                        Value(shape.split == Split::kVertical ? "vertical" : "horizontal"));
    object.emplace_back("ratio", Value(static_cast<int64_t>(shape.ratio)));
    object.emplace_back("first", shapeValue(*shape.first));
    object.emplace_back("second", shapeValue(*shape.second));
  }
  return Value(std::move(object));
}

// The shape a value describes, or null. Layout::restore checks what is left: identifiers, ratios
// and whole splits. Bounded in depth, since a file could nest without end.
std::unique_ptr<Layout::Shape> shapeOf(const Value &value, size_t depth = 0) {
  constexpr size_t kMaximumDepth = 64;
  if (!value.isObject() || depth > kMaximumDepth) {
    return nullptr;
  }

  auto shape = std::make_unique<Layout::Shape>();
  if (const auto *stack = value.find("stack")) {
    auto identifier = unsignedOf(stack, 1);
    if (!identifier) {
      return nullptr;
    }
    shape->stack = *identifier;
    return shape;
  }

  const auto *split = value.find("split");
  auto ratio = unsignedOf(value.find("ratio"));
  const auto *first = value.find("first");
  const auto *second = value.find("second");
  if (split == nullptr || !split->isString() || !ratio || first == nullptr || second == nullptr) {
    return nullptr;
  }
  if (split->asString() == "vertical") {
    shape->split = Split::kVertical;
  } else if (split->asString() == "horizontal") {
    shape->split = Split::kHorizontal;
  } else {
    return nullptr;
  }
  shape->ratio = *ratio;
  shape->first = shapeOf(*first, depth + 1);
  shape->second = shapeOf(*second, depth + 1);
  if (shape->first == nullptr || shape->second == nullptr) {
    return nullptr;
  }
  return shape;
}

} // namespace

Workspaces::Workspaces() {
  create();
  generation_ = 1;
}

void Workspaces::resize(uint32_t width, uint32_t height) {
  width_ = width;
  height_ = height;
  for (auto &workspace : workspaces_) {
    workspace.layout.resize(width, height);
    workspace.floating.resize(width, height);
  }
}

size_t Workspaces::find(uint32_t identifier) const {
  auto found = std::ranges::find(workspaces_, identifier, &Workspace::identifier);
  return static_cast<size_t>(found - workspaces_.begin());
}

Workspace *Workspaces::holding(uint32_t window) {
  return const_cast<Workspace *>(std::as_const(*this).holding(window));
}

const Workspace *Workspaces::holding(uint32_t window) const {
  if (window == 0) {
    return nullptr;
  }
  for (const auto &workspace : workspaces_) {
    if (workspace.holds(window)) {
      return &workspace;
    }
  }
  return nullptr;
}

bool Workspaces::visible(uint32_t window) const {
  const auto &here = shown();
  return here.floating.holds(window) || here.layout.shown(window);
}

std::string Workspaces::defaultName() const {
  for (size_t number = 1;; ++number) {
    auto name = "Workspace " + std::to_string(number);
    if (std::ranges::find(workspaces_, name, &Workspace::name) == workspaces_.end()) {
      return name;
    }
  }
}

size_t Workspaces::create(std::string_view name) {
  if (workspaces_.size() >= kMaximumCount || name.size() > kMaximumName) {
    return workspaces_.size();
  }

  Workspace workspace;
  workspace.identifier = nextIdentifier_++;
  workspace.name = name.empty() ? defaultName() : std::string(name);
  workspace.layout.resize(width_, height_);
  workspace.floating.resize(width_, height_);
  workspaces_.push_back(std::move(workspace));
  ++generation_;
  return workspaces_.size() - 1;
}

bool Workspaces::rename(size_t position, std::string_view name) {
  if (position >= workspaces_.size() || !acceptable(name)) {
    return false;
  }
  if (workspaces_[position].name != name) {
    workspaces_[position].name = name;
    ++generation_;
  }
  return true;
}

bool Workspaces::show(size_t position) {
  if (position >= workspaces_.size()) {
    return false;
  }
  if (position != shown_) {
    shown_ = position;
    ++generation_;
  }
  return true;
}

void Workspaces::receive(Workspace &to, uint32_t window, bool floating, const Rectangle &area) {
  if (floating) {
    to.floating.add(window, area);
  } else {
    to.layout.add(window, to.focus);
  }
}

bool Workspaces::erase(size_t position) {
  if (position >= workspaces_.size() || workspaces_.size() == 1) {
    return false;
  }

  auto &going = workspaces_[position];
  auto &to = workspaces_[position ? position - 1 : position + 1];
  for (auto window : going.layout.windows()) {
    receive(to, window, false, {});
  }
  // Bottom to top, so they keep their order above the others.
  for (auto window : going.floating.order()) {
    receive(to, window, true, going.floating.areaOf(window));
  }

  workspaces_.erase(workspaces_.begin() + static_cast<ptrdiff_t>(position));
  if (shown_ > position || (shown_ == position && position > 0)) {
    --shown_;
  }
  ++generation_;
  return true;
}

bool Workspaces::send(uint32_t window, size_t position, uint32_t &successor) {
  successor = 0;
  auto *from = holding(window);
  if (from == nullptr || position >= workspaces_.size() || from == &workspaces_[position]) {
    return false;
  }

  auto &to = workspaces_[position];
  auto floating = from->floating.holds(window);
  auto area = from->floating.areaOf(window);
  if (floating) {
    from->floating.remove(window);
  } else {
    successor = from->layout.remove(window);
  }
  if (from->fullscreen == window) {
    from->fullScreen(0);
  }
  receive(to, window, floating, area);
  to.focus = window;
  return true;
}

const WorkspaceTarget *Workspaces::targetAt(std::span<const WorkspaceTarget> targets,
                                            uint32_t window, int32_t x, int32_t y) const {
  const auto *from = holding(window);
  if (from == nullptr || x < 0 || y < 0) {
    return nullptr;
  }
  Rectangle point{static_cast<uint32_t>(x), static_cast<uint32_t>(y), 1, 1};
  for (const auto &target : targets) {
    if (target.area.holds(point) && target.workspace != from->identifier &&
        find(target.workspace) < workspaces_.size()) {
      return &target;
    }
  }
  return nullptr;
}

Workspaces::Opened Workspaces::open(uint32_t window, std::string_view application, uint32_t beside,
                                    const Rectangle &floating, Request request) {
  if (request == Request::kFloating) {
    // Not recorded as the application's, so it counts for nothing remembered about it.
    shown().floating.add(window, floating);
    return Opened::kFloating;
  }
  auto fullscreen = request == Request::kFullscreen;
  auto opened = place(window, application, beside, floating, fullscreen);
  if (fullscreen) {
    shown().fullScreen(window);
  }
  return opened;
}

Workspaces::Opened Workspaces::place(uint32_t window, std::string_view application, uint32_t beside,
                                     const Rectangle &floating, bool &fullscreen) {
  auto &here = shown();
  if (application.empty()) {
    here.layout.add(window, beside);
    return Opened::kTiled;
  }
  applications_[window] = std::string(application);

  auto choice = choiceFor(application);
  auto another = std::ranges::any_of(applications_, [&](const auto &entry) {
    return entry.first != window && filesystem::sameName(entry.second, application) &&
           here.holds(entry.first);
  });
  if (auto found = here.remembered.find(application); !another && found != here.remembered.end()) {
    // What a person left the application's last window as outweighs what its client asks for.
    const auto &place = found->second;
    fullscreen = place.fullscreen;
    if (place.stack == 0 && choice != false) {
      here.floating.add(window, place.area);
      return Opened::kReturned;
    }
    if (place.stack != 0 && choice != true && here.layout.place(window, place.stack)) {
      return Opened::kTiled;
    }
  }

  if (choice == true) {
    here.floating.add(window, floating);
    return Opened::kFloating;
  }
  here.layout.add(window, beside);
  return Opened::kTiled;
}

uint32_t Workspaces::forget(uint32_t window) {
  auto application = applications_.extract(window);
  auto *from = holding(window);
  if (from == nullptr) {
    return 0;
  }
  if (!application.empty()) {
    remember(*from, application.mapped(), window);
  }
  if (from->fullscreen == window) {
    from->fullScreen(0);
  }
  from->floating.remove(window);
  return from->layout.remove(window);
}

void Workspaces::remember(Workspace &workspace, const std::string &application, uint32_t window) {
  Remembered place;
  place.used = ++clock_;
  place.fullscreen = workspace.fullScreen() == window;
  if (workspace.floating.holds(window)) {
    place.area = workspace.floating.areaOf(window);
  } else {
    place.stack = workspace.layout.stack(window);
    workspace.layout.keep(place.stack, true);
  }

  auto &entry = workspace.remembered[application];
  auto before = entry.stack;
  entry = place;
  if (before != 0 && before != place.stack) {
    release(workspace, before);
  }

  if (workspace.remembered.size() > kMaximumRemembered) {
    auto stalest = std::ranges::min_element(workspace.remembered, {},
                                            [](const auto &entry) { return entry.second.used; });
    auto stack = stalest->second.stack;
    workspace.remembered.erase(stalest);
    release(workspace, stack);
  }
}

void Workspaces::release(Workspace &workspace, uint32_t stack) {
  if (stack == 0 || std::ranges::any_of(workspace.remembered, [stack](const auto &entry) {
        return entry.second.stack == stack;
      })) {
    return;
  }
  workspace.layout.keep(stack, false);
}

void Workspaces::floated(uint32_t window, bool floats) {
  auto found = applications_.find(window);
  if (found == applications_.end()) {
    return;
  }
  std::erase_if(choices_, [&](const auto &choice) {
    return filesystem::sameName(choice.first, found->second);
  });
  choices_.emplace_back(found->second, floats);
  if (choices_.size() > kMaximumChoices) {
    choices_.erase(choices_.begin());
  }
}

std::optional<bool> Workspaces::choiceFor(std::string_view application) const {
  for (const auto &[name, floats] : choices_) {
    if (filesystem::sameName(name, application)) {
      return floats;
    }
  }
  return std::nullopt;
}

std::string_view Workspaces::applicationOf(uint32_t window) const {
  auto found = applications_.find(window);
  return found == applications_.end() ? std::string_view{} : std::string_view(found->second);
}

bool Workspaces::reset(size_t position) {
  if (position >= workspaces_.size()) {
    return false;
  }
  auto &workspace = workspaces_[position];
  workspace.remembered.clear();
  for (auto stack : workspace.layout.stacks()) {
    workspace.layout.keep(stack, false);
  }
  return true;
}

settings::Value Workspaces::save() const {
  Value::Array workspaces;
  for (const auto &workspace : workspaces_) {
    // What is remembered, with every window still open counted as closed where it is. Of several
    // windows of one application, the one focused last here counts, or else the first in the
    // tree, or else the floating one on top.
    auto remembered = workspace.remembered;
    std::vector<uint32_t> windows;
    if (workspace.holds(workspace.focus)) {
      windows.push_back(workspace.focus);
    }
    for (auto window : workspace.layout.windows()) {
      windows.push_back(window);
    }
    auto floating = workspace.floating.order();
    windows.insert(windows.end(), floating.rbegin(), floating.rend());
    std::vector<std::string_view> counted;
    for (auto window : windows) {
      auto application = applicationOf(window);
      if (application.empty() || std::ranges::any_of(counted, [&](auto name) {
            return filesystem::sameName(name, application);
          })) {
        continue;
      }
      counted.push_back(application);
      Remembered place;
      place.fullscreen = workspace.fullScreen() == window;
      if (workspace.floating.holds(window)) {
        place.area = workspace.floating.areaOf(window);
      } else {
        place.stack = workspace.layout.stack(window);
      }
      remembered[std::string(application)] = place;
    }

    Value::Object places;
    for (const auto &[application, place] : remembered) {
      Value::Object entry;
      if (place.stack != 0) {
        entry.emplace_back("stack", Value(static_cast<int64_t>(place.stack)));
      } else {
        entry.emplace_back("area", rectangleValue(place.area));
      }
      if (place.fullscreen) {
        entry.emplace_back("fullscreen", Value(true));
      }
      places.emplace_back(application, Value(std::move(entry)));
    }

    Value::Object saved;
    saved.emplace_back("name", Value(workspace.name));
    if (auto shape = workspace.layout.shape()) {
      saved.emplace_back("tree", shapeValue(*shape));
    }
    saved.emplace_back("remembered", Value(std::move(places)));
    workspaces.push_back(Value(std::move(saved)));
  }

  Value::Object choices;
  for (const auto &[application, floats] : choices_) {
    choices.emplace_back(application, Value(floats));
  }

  Value::Object document;
  document.emplace_back("version", Value(kSavedVersion));
  document.emplace_back("shown", Value(static_cast<int64_t>(shown_)));
  document.emplace_back("workspaces", Value(std::move(workspaces)));
  document.emplace_back("floats", Value(std::move(choices)));
  return Value(std::move(document));
}

bool Workspaces::restore(const settings::Value &saved, std::string &why) {
  auto refuse = [&why](const char *reason) {
    why = reason;
    return false;
  };

  if (!saved.isObject() || unsignedOf(saved.find("version")) != kSavedVersion) {
    return refuse("it is not a version 1 workspace document");
  }
  const auto *list = saved.find("workspaces");
  if (list == nullptr || !list->isArray() || list->asArray().empty() ||
      list->asArray().size() > kMaximumCount) {
    return refuse("it does not list between 1 and 32 workspaces");
  }
  auto position =
      unsignedOf(saved.find("shown"), 0, static_cast<uint32_t>(list->asArray().size() - 1));
  if (!position) {
    return refuse("the workspace shown is not one it lists");
  }

  std::vector<Workspace> restored;
  for (const auto &value : list->asArray()) {
    const auto *name = value.isObject() ? value.find("name") : nullptr;
    const auto *places = value.isObject() ? value.find("remembered") : nullptr;
    if (name == nullptr || !name->isString() || !acceptable(name->asString()) ||
        places == nullptr || !places->isObject() ||
        places->asObject().size() > kMaximumRemembered) {
      return refuse("a workspace has no usable name or places");
    }

    Workspace workspace;
    workspace.name = name->asString();
    workspace.layout.resize(width_, height_);
    workspace.floating.resize(width_, height_);
    if (const auto *tree = value.find("tree")) {
      auto shape = shapeOf(*tree);
      if (shape == nullptr || !workspace.layout.restore(*shape)) {
        return refuse("a workspace's tree is not one a layout makes");
      }
    }

    auto stacks = workspace.layout.stacks();
    for (const auto &[application, entry] : places->asObject()) {
      Remembered place;
      if (auto stack = unsignedOf(entry.isObject() ? entry.find("stack") : nullptr)) {
        if (!std::ranges::contains(stacks, *stack)) {
          return refuse("a place names a stack its tree does not have");
        }
        place.stack = *stack;
      } else if (auto area = rectangleOf(entry.isObject() ? entry.find("area") : nullptr)) {
        place.area = *area;
      } else {
        return refuse("a place is neither a stack nor an area");
      }
      if (const auto *fullscreen = entry.find("fullscreen")) {
        if (!fullscreen->isBoolean()) {
          return refuse("a place's fullscreen is not true or false");
        }
        place.fullscreen = fullscreen->asBoolean();
      }
      if (application.empty()) {
        return refuse("a place has no application");
      }
      place.used = ++clock_;
      workspace.remembered[application] = place;
    }
    for (auto stack : stacks) {
      release(workspace, stack);
    }
    restored.push_back(std::move(workspace));
  }

  std::vector<std::pair<std::string, bool>> choices;
  if (const auto *floats = saved.find("floats")) {
    if (!floats->isObject() || floats->asObject().size() > kMaximumChoices) {
      return refuse("the float choices are not a short object");
    }
    for (const auto &[application, floats] : floats->asObject()) {
      if (!floats.isBoolean()) {
        return refuse("a float choice is not true or false");
      }
      std::erase_if(choices, [&](const auto &choice) {
        return filesystem::sameName(choice.first, application);
      });
      choices.emplace_back(application, floats.asBoolean());
    }
  }

  // Windows already open, to be placed again: tiled ones by their applications, floating ones
  // where they are, keeping their order.
  struct Open {
    uint32_t window;
    bool floats;
    Rectangle area;
  };
  std::vector<Open> placing;
  auto fullscreen = shown().fullScreen();
  for (const auto &workspace : workspaces_) {
    for (auto window : workspace.layout.windows()) {
      placing.push_back({window, false, {}});
    }
    for (auto window : workspace.floating.order()) {
      placing.push_back({window, true, workspace.floating.areaOf(window)});
    }
  }

  for (auto &workspace : restored) {
    workspace.identifier = nextIdentifier_++;
  }
  workspaces_ = std::move(restored);
  shown_ = *position;
  choices_ = std::move(choices);
  ++generation_;

  // A window that floats by its application's choice floats in the middle, at half the size.
  Rectangle middle{width_ / 4, height_ / 4, width_ / 2, height_ / 2};
  for (const auto &window : placing) {
    if (window.floats) {
      shown().floating.add(window.window, window.area);
      if (window.window == fullscreen) {
        shown().fullScreen(fullscreen);
      }
    } else {
      auto application =
          applications_.contains(window.window) ? applications_[window.window] : std::string();
      open(window.window, application, shown().focus, middle,
           window.window == fullscreen ? Request::kFullscreen : Request::kNormal);
    }
  }
  return true;
}
} // namespace desktop::compositor
