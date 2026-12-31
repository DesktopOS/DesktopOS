/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Task contexts, one shown on each output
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

// A whole number a position can be, or none.
std::optional<int32_t> signedOf(const Value *value) {
  if (value == nullptr || !value->isInteger() ||
      value->asInteger() < std::numeric_limits<int32_t>::min() ||
      value->asInteger() > std::numeric_limits<int32_t>::max()) {
    return std::nullopt;
  }
  return static_cast<int32_t>(value->asInteger());
}

std::optional<Rectangle> rectangleOf(const Value *value) {
  if (value == nullptr || !value->isArray() || value->asArray().size() != 4) {
    return std::nullopt;
  }
  const auto &parts = value->asArray();
  auto x = signedOf(&parts[0]);
  auto y = signedOf(&parts[1]);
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

// Adds where a window is, or goes back to, to what is saved of it.
void addPlace(Value::Object &entry, const Remembered &place) {
  if (place.stack != 0) {
    entry.emplace_back("stack", Value(static_cast<int64_t>(place.stack)));
  } else {
    entry.emplace_back("area", rectangleValue(place.area));
  }
  if (place.fullscreen) {
    entry.emplace_back("fullscreen", Value(true));
  }
}

// The place addPlace saved, or none.
std::optional<Remembered> placeIn(const Value &entry) {
  Remembered place;
  if (!entry.isObject()) {
    return std::nullopt;
  }
  if (auto stack = unsignedOf(entry.find("stack"), 1)) {
    place.stack = *stack;
  } else if (auto area = rectangleOf(entry.find("area"))) {
    place.area = *area;
  } else {
    return std::nullopt;
  }
  if (const auto *fullscreen = entry.find("fullscreen")) {
    if (!fullscreen->isBoolean()) {
      return std::nullopt;
    }
    place.fullscreen = fullscreen->asBoolean();
  }
  return place;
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

// Whether a name is one create() gives: "Workspace" and a number.
bool defaultNamed(std::string_view name) {
  constexpr std::string_view kPrefix = "Workspace ";
  if (!name.starts_with(kPrefix) || name.size() == kPrefix.size()) {
    return false;
  }
  name.remove_prefix(kPrefix.size());
  return name.front() != '0' && std::ranges::all_of(name, [](char character) {
           return character >= '0' && character <= '9';
         });
}

} // namespace

Workspaces::Workspaces() {
  areas_.push_back({});
  create();
  areas_.front().shown = workspaces_.front().identifier;
  generation_ = 1;
}

Workspaces::Area *Workspaces::areaFor(uint32_t output) {
  return const_cast<Area *>(std::as_const(*this).areaFor(output));
}

const Workspaces::Area *Workspaces::areaFor(uint32_t output) const {
  auto found = std::ranges::find(areas_, output, &Area::output);
  return found == areas_.end() ? nullptr : &*found;
}

void Workspaces::assign(Workspace &workspace, const Area &area) {
  workspace.output = area.output;
  workspace.layout.resize(area.width, area.height);
  workspace.floating.resize(area.width, area.height);
}

bool Workspaces::adopt(Area &area) {
  auto position = create();
  if (position == workspaces_.size()) {
    // The last no output shows.
    for (position = workspaces_.size(); position-- > 0;) {
      auto identifier = workspaces_[position].identifier;
      if (std::ranges::none_of(
              areas_, [identifier](const Area &each) { return each.shown == identifier; })) {
        break;
      }
    }
    if (position == static_cast<size_t>(-1)) {
      return false;
    }
  }
  assign(workspaces_[position], area);
  area.shown = workspaces_[position].identifier;
  return true;
}

bool Workspaces::resize(uint32_t output, uint32_t width, uint32_t height) {
  auto *area = areaFor(output);
  if (area == nullptr) {
    return false;
  }

  area->width = width;
  area->height = height;
  for (auto &workspace : workspaces_) {
    if (workspace.output == output) {
      assign(workspace, *area);
    }
  }
  return true;
}

bool Workspaces::add(uint32_t output, std::string_view identity, uint32_t width, uint32_t height,
                     bool first) {
  if (areaFor(output) != nullptr || identity.size() > kMaximumIdentity || !spare()) {
    return false;
  }
  record();
  areas_.insert(first ? areas_.begin() : areas_.end(),
                Area{output, std::string(identity), width, height, 0});
  connect(output);
  ++generation_;
  return true;
}

bool Workspaces::identify(uint32_t output, std::string_view identity) {
  auto *area = areaFor(output);
  if (area == nullptr || identity.size() > kMaximumIdentity) {
    return false;
  }
  if (area->identity != identity) {
    record();
    area->identity = identity;
    connect(output);
    ++generation_;
  }
  return true;
}

bool Workspaces::remove(uint32_t output, bool follow) {
  auto *going = areaFor(output);
  if (going == nullptr || areas_.size() == 1) {
    return false;
  }
  record();
  auto shown = going->shown;
  areas_.erase(areas_.begin() + (going - areas_.data()));
  const auto &to = areas_.front();

  std::erase_if(workspaces_, [output](const Workspace &workspace) {
    return workspace.output == output && workspace.layout.windows().empty() &&
           workspace.floating.order().empty() && defaultNamed(workspace.name);
  });
  for (auto &workspace : workspaces_) {
    if (workspace.output == output) {
      assign(workspace, to);
    }
  }
  if (current_ == output) {
    current_ = to.output;
  }
  connect();
  if (auto position = find(shown); follow && position < workspaces_.size()) {
    auto *area = areaFor(workspaces_[position].output);
    area->shown = shown;
    current_ = area->output;
  }
  ++generation_;
  return true;
}

Workspaces::Set Workspaces::connected() const {
  Set set;
  for (const auto &area : areas_) {
    if (area.identity.empty() || std::ranges::any_of(set.displays, [&area](const Held &held) {
          return held.identity == area.identity;
        })) {
      return {};
    }
    Held held{area.identity, {}, area.shown, area.at};
    for (const auto &workspace : workspaces_) {
      if (workspace.output == area.output) {
        held.workspaces.push_back(workspace.identifier);
      }
    }
    set.displays.push_back(std::move(held));
  }
  std::ranges::sort(set.displays, {}, &Held::identity);
  return set;
}

bool Workspaces::same(const Set &one, const Set &other) {
  return std::ranges::equal(one.displays, other.displays, {}, &Held::identity, &Held::identity);
}

void Workspaces::record() {
  auto now = connected();
  if (now.displays.empty()) {
    return;
  }
  auto found = std::ranges::find_if(sets_, [&now](const Set &set) { return same(set, now); });
  if (found != sets_.end()) {
    found->displays = std::move(now.displays);
    return;
  }
  now.used = ++connections_;
  sets_.push_back(std::move(now));
  if (sets_.size() > kMaximumSets) {
    sets_.erase(std::ranges::min_element(sets_, {}, &Set::used));
  }
}

void Workspaces::connect(std::optional<uint32_t> arriving) {
  auto now = connected();
  auto found = now.displays.empty()
                   ? sets_.end()
                   : std::ranges::find_if(sets_, [&now](const Set &set) { return same(set, now); });

  // Each display named gets back the workspaces it held that are still here; one arriving shows
  // what it showed, as does one whose workspace shown went elsewhere.
  if (found != sets_.end()) {
    found->used = ++connections_;
    for (const auto &held : found->displays) {
      auto area = std::ranges::find(areas_, held.identity, &Area::identity);
      area->at = held.at;
      for (auto identifier : held.workspaces) {
        if (auto position = find(identifier); position < workspaces_.size()) {
          assign(workspaces_[position], *area);
        }
      }
    }
    for (const auto &held : found->displays) {
      auto area = std::ranges::find(areas_, held.identity, &Area::identity);
      auto position = find(area->shown);
      auto kept = position < workspaces_.size() && workspaces_[position].output == area->output;
      auto recorded = find(held.shown);
      if ((area->output == arriving || !kept) && recorded < workspaces_.size() &&
          workspaces_[recorded].output == area->output) {
        area->shown = held.shown;
      }
    }
  }

  // An output whose workspace shown went elsewhere shows the first it has, or else a new one.
  for (auto &area : areas_) {
    auto position = find(area.shown);
    if (position < workspaces_.size() && workspaces_[position].output == area.output) {
      continue;
    }
    auto first = std::ranges::find(workspaces_, area.output, &Workspace::output);
    if (first != workspaces_.end()) {
      area.shown = first->identifier;
    } else {
      // Never refused: add() checks there is one to give, and taking an output away or naming its
      // display leaves as many workspaces as outputs.
      adopt(area);
    }
  }
  if (areaFor(current_) == nullptr) {
    current_ = areas_.front().output;
  }
  record();
}

std::optional<arrangement::Spot> Workspaces::placed(uint32_t output) const {
  const auto *area = areaFor(output);
  return area ? area->at : std::nullopt;
}

bool Workspaces::place(uint32_t output, arrangement::Spot at) {
  auto *area = areaFor(output);
  if (area == nullptr) {
    return false;
  }
  if (area->at != at) {
    area->at = at;
    record();
  }
  return true;
}

std::vector<uint32_t> Workspaces::outputs() const {
  std::vector<uint32_t> outputs;
  for (const auto &area : areas_) {
    outputs.push_back(area.output);
  }
  return outputs;
}

bool Workspaces::focus(uint32_t output) {
  if (areaFor(output) == nullptr) {
    return false;
  }
  if (current_ != output) {
    current_ = output;
    ++generation_;
  }
  return true;
}

size_t Workspaces::position() const { return find(areaFor(current_)->shown); }

Workspace *Workspaces::shownOn(uint32_t output) {
  return const_cast<Workspace *>(std::as_const(*this).shownOn(output));
}

const Workspace *Workspaces::shownOn(uint32_t output) const {
  const auto *area = areaFor(output);
  return area == nullptr ? nullptr : &workspaces_[find(area->shown)];
}

size_t Workspaces::neighbor(size_t position) const {
  auto output = workspaces_[position].output;
  for (auto before = position; before-- > 0;) {
    if (workspaces_[before].output == output) {
      return before;
    }
  }
  for (auto after = position + 1; after < workspaces_.size(); ++after) {
    if (workspaces_[after].output == output) {
      return after;
    }
  }
  return workspaces_.size();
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
  const auto *here = holding(window);
  if (here == nullptr || shownOn(here->output) != here) {
    return false;
  }
  return here->floating.holds(window) || here->layout.shown(window);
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
  assign(workspace, *areaFor(current_));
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
  auto &workspace = workspaces_[position];
  auto *area = areaFor(workspace.output);
  if (area->shown != workspace.identifier || current_ != area->output) {
    area->shown = workspace.identifier;
    current_ = area->output;
    ++generation_;
  }
  return true;
}

bool Workspaces::move(size_t position, uint32_t output) {
  auto *to = areaFor(output);
  if (position >= workspaces_.size() || to == nullptr || workspaces_[position].output == output) {
    return false;
  }

  auto &workspace = workspaces_[position];
  auto *from = areaFor(workspace.output);
  auto replacement = neighbor(position);
  if (replacement == workspaces_.size()) {
    // Alone on its output, it changes places with the one shown on the other.
    auto &other = workspaces_[find(to->shown)];
    assign(other, *from);
    from->shown = other.identifier;
  } else if (from->shown == workspace.identifier) {
    from->shown = workspaces_[replacement].identifier;
  } else {
    assign(workspace, *to);
    ++generation_;
    return true;
  }

  assign(workspace, *to);
  to->shown = workspace.identifier;
  current_ = output;
  ++generation_;
  return true;
}

void Workspaces::receive(Workspace &to, uint32_t window, bool floating, const Rectangle &area) {
  if (floating) {
    to.floating.add(window, area);
  } else {
    to.layout.add(window, to.focus);
  }
}

void Workspaces::drop(size_t position, size_t neighbor) {
  const auto &going = workspaces_[position];
  auto *area = areaFor(going.output);
  if (area->shown == going.identifier) {
    area->shown = workspaces_[neighbor].identifier;
  }
  workspaces_.erase(workspaces_.begin() + static_cast<ptrdiff_t>(position));
  ++generation_;
}

bool Workspaces::erase(size_t position) {
  if (position >= workspaces_.size()) {
    return false;
  }
  if (workspaces_[position].lent) {
    return reclaim(position);
  }
  auto neighbor = this->neighbor(position);
  if (neighbor == workspaces_.size()) {
    return false;
  }

  auto &going = workspaces_[position];
  auto &to = workspaces_[neighbor];
  for (auto window : going.layout.windows()) {
    receive(to, window, false, {});
  }
  // Bottom to top, so they keep their order above the others.
  for (auto window : going.floating.order()) {
    receive(to, window, true, going.floating.areaOf(window));
  }
  drop(position, neighbor);
  return true;
}

bool Workspaces::send(uint32_t window, size_t position, uint32_t &successor) {
  successor = 0;
  auto *from = holding(window);
  if (from == nullptr || position >= workspaces_.size() || from == &workspaces_[position]) {
    return false;
  }

  if (auto away = takeAway(window)) {
    if (auto home = find(away->workspace); home < workspaces_.size()) {
      release(workspaces_[home], away->place.stack);
    }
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
  if (auto found = applications_.find(window); found != applications_.end()) {
    found->second.place = 0;
  }
  if (floating) {
    to.floating.add(window, area);
  } else if (to.lent) {
    to.layout.add(window, to.focus);
  } else {
    to.layout.arrive(window, to.focus);
  }
  to.focus = window;
  return true;
}

size_t Workspaces::lend(std::string_view name) {
  auto position = create(name);
  if (position < workspaces_.size()) {
    workspaces_[position].lent = true;
  }
  return position;
}

bool Workspaces::setAside(uint32_t window, size_t position, uint32_t &successor) {
  successor = 0;
  auto *from = holding(window);
  if (from == nullptr || position >= workspaces_.size() || !workspaces_[position].lent ||
      from == &workspaces_[position]) {
    return false;
  }

  // One in another lent workspace still goes back to where it was before either.
  auto away = takeAway(window);
  if (!away) {
    auto belonging = applications_.find(window);
    auto used = belonging == applications_.end() ? 0 : belonging->second.place;
    away = {window, from->identifier, placeOf(*from, window, used), from->layout.tabs(window),
            from->layout.shown(window)};
    if (auto stack = away->place.stack) {
      away->after.erase(away->after.begin(), std::ranges::find(away->after, window) + 1);
      from->layout.keep(stack, true);
    }
  }
  send(window, position, successor);
  away_.push_back(std::move(*away));
  return true;
}

std::optional<Workspaces::Away> Workspaces::takeAway(uint32_t window) {
  auto found = std::ranges::find(away_, window, &Away::window);
  if (found == away_.end()) {
    return std::nullopt;
  }
  auto away = std::move(*found);
  away_.erase(found);
  return away;
}

size_t Workspaces::landing() const {
  auto here = position();
  for (auto sameOutput : {true, false}) {
    auto good = [&](size_t each) {
      return !workspaces_[each].lent &&
             (!sameOutput || workspaces_[each].output == workspaces_[here].output);
    };
    for (auto each = here + 1; each-- > 0;) {
      if (good(each)) {
        return each;
      }
    }
    for (auto each = here + 1; each < workspaces_.size(); ++each) {
      if (good(each)) {
        return each;
      }
    }
  }
  return workspaces_.size();
}

bool Workspaces::bringBack(uint32_t window, uint32_t &successor) {
  successor = 0;
  auto *from = holding(window);
  auto fallback = landing();
  if (from == nullptr || !from->lent || fallback == workspaces_.size()) {
    return false;
  }

  auto away = takeAway(window);
  auto home = away ? find(away->workspace) : workspaces_.size();
  auto floating = from->floating.holds(window);
  auto area = from->floating.areaOf(window);
  if (from->fullscreen == window) {
    from->fullScreen(0);
  }
  if (floating) {
    from->floating.remove(window);
  } else {
    successor = from->layout.remove(window);
  }

  if (home < workspaces_.size()) {
    auto &to = workspaces_[home];
    const auto &place = away->place;
    auto placed = place.stack == 0;
    if (placed) {
      to.floating.add(window, place.area);
    } else {
      auto next = std::ranges::find_if(
          away->after, [&](uint32_t tab) { return to.layout.stack(tab) == place.stack; });
      auto before = next == away->after.end() ? 0 : *next;
      auto showing = to.layout.order();
      placed = to.layout.place(window, place.stack, before);
      if (placed && !away->shown) {
        for (auto tab : to.layout.tabs(window)) {
          if (std::ranges::contains(showing, tab)) {
            to.layout.select(tab);
          }
        }
      }
      release(to, place.stack);
    }
    if (placed) {
      // It counts as gone back to the place it had, if no window has gone back there since.
      if (auto found = applications_.find(window);
          found != applications_.end() &&
          std::ranges::none_of(applications_, [&place](const auto &entry) {
            return entry.second.place == place.used;
          })) {
        found->second.place = place.used;
      }
      if (place.fullscreen && shownOn(to.output) != &to && to.fullScreen() == 0) {
        to.fullScreen(window);
      }
      return true;
    }
  }

  auto &to = workspaces_[fallback];
  if (floating) {
    to.floating.add(window, area);
    return true;
  }
  auto showing = to.layout.order();
  to.layout.add(window, to.focus);
  for (auto tab : to.layout.tabs(window)) {
    if (std::ranges::contains(showing, tab)) {
      to.layout.select(tab);
    }
  }
  return true;
}

bool Workspaces::reclaim(size_t position) {
  if (position >= workspaces_.size() || !workspaces_[position].lent) {
    return false;
  }

  // The last set aside first, so a stack shows again what it did before any was, then the others.
  std::vector<uint32_t> windows;
  for (auto away = away_.rbegin(); away != away_.rend(); ++away) {
    if (workspaces_[position].holds(away->window)) {
      windows.push_back(away->window);
    }
  }
  auto tabs = workspaces_[position].layout.windows();
  auto floating = workspaces_[position].floating.order();
  windows.insert(windows.end(), tabs.begin(), tabs.end());
  windows.insert(windows.end(), floating.begin(), floating.end());
  uint32_t successor = 0;
  for (auto window : windows) {
    if (workspaces_[position].holds(window)) {
      (void)bringBack(window, successor);
    }
  }

  auto &ended = workspaces_[position];
  auto neighbor = this->neighbor(position);
  if (neighbor < workspaces_.size() && ended.layout.windows().empty() &&
      ended.floating.order().empty()) {
    drop(position, neighbor);
    return true;
  }
  std::erase_if(away_, [&ended](const Away &away) { return ended.holds(away.window); });
  ended.lent = false;
  ended.name = defaultName();
  ++generation_;
  return true;
}

const WorkspaceTarget *Workspaces::targetAt(std::span<const WorkspaceTarget> targets,
                                            uint32_t window, int32_t x, int32_t y) const {
  const auto *from = holding(window);
  if (from == nullptr || x < 0 || y < 0) {
    return nullptr;
  }
  Rectangle point{x, y, 1, 1};
  for (const auto &target : targets) {
    if (target.area.holds(point) && target.workspace != from->identifier &&
        find(target.workspace) < workspaces_.size()) {
      return &target;
    }
  }
  return nullptr;
}

Workspaces::Opened Workspaces::open(uint32_t window, std::string_view application, uint32_t beside,
                                    const Rectangle &floating, Request request, bool behind) {
  if (request == Request::kFloating) {
    // Not recorded as the application's, so it counts for nothing remembered about it.
    shown().floating.add(window, floating);
    return Opened::kFloating;
  }
  if (request == Request::kTab && shown().layout.holds(beside)) {
    if (!application.empty()) {
      applications_[window] = {std::string(application), 0};
    }
    shown().layout.add(window, beside);
    return Opened::kTiled;
  }
  auto fullscreen = request == Request::kFullscreen;
  auto opened = place(window, application, beside, floating, behind, fullscreen);
  if (fullscreen) {
    shown().fullScreen(window);
  }
  return opened;
}

bool Workspaces::openAside(uint32_t window, std::string_view application, size_t position,
                           Request request) {
  if (position >= workspaces_.size() || !workspaces_[position].lent) {
    return false;
  }
  auto &here = workspaces_[position];
  if (request != Request::kFloating && !application.empty()) {
    applications_[window] = {std::string(application), 0};
  }
  here.layout.add(window, here.focus);
  here.focus = window;
  return true;
}

Workspaces::Opened Workspaces::place(uint32_t window, std::string_view application, uint32_t beside,
                                     const Rectangle &floating, bool behind, bool &fullscreen) {
  auto &here = shown();
  auto tile = [&] {
    if (behind) {
      here.layout.add(window, beside);
    } else {
      here.layout.arrive(window, beside);
    }
    return Opened::kTiled;
  };
  if (application.empty()) {
    return tile();
  }
  auto &belonging = applications_[window];
  belonging = {std::string(application), 0};

  auto choice = here.floatsFor(application);
  if (auto *place = unclaimed(here, application, window)) {
    // Where a person left one of the application's windows outweighs what its client asks for.
    belonging.place = place->used;
    fullscreen = place->fullscreen;
    if (place->stack == 0 && choice != false) {
      here.floating.add(window, place->area);
      return Opened::kReturned;
    }
    if (place->stack != 0 && choice != true && here.layout.place(window, place->stack)) {
      return Opened::kTiled;
    }
  }

  if (choice == true) {
    here.floating.add(window, floating);
    return Opened::kFloating;
  }
  return tile();
}

Remembered *Workspaces::unclaimed(Workspace &workspace, std::string_view application,
                                  uint32_t window) {
  auto found = workspace.remembered.find(application);
  if (found == workspace.remembered.end()) {
    return nullptr;
  }
  for (auto &place : found->second) {
    auto taken = std::ranges::any_of(applications_, [&](const auto &entry) {
      return entry.first != window && entry.second.place == place.used &&
             workspace.holds(entry.first);
    });
    if (!taken) {
      return &place;
    }
  }
  return nullptr;
}

uint32_t Workspaces::forget(uint32_t window) {
  auto belonging = applications_.extract(window);
  auto away = takeAway(window);
  auto *from = holding(window);
  if (from == nullptr) {
    return 0;
  }
  if (away) {
    if (auto home = find(away->workspace); home < workspaces_.size()) {
      if (!belonging.empty() && !workspaces_[home].lent) {
        remember(workspaces_[home], belonging.mapped().application, away->place.used, away->place);
      }
      release(workspaces_[home], away->place.stack);
    }
  } else if (!belonging.empty() && !from->lent) {
    remember(*from, belonging.mapped().application, belonging.mapped().place,
             placeOf(*from, window, 0));
  }
  if (from->fullscreen == window) {
    from->fullScreen(0);
  }
  from->floating.remove(window);
  return from->layout.remove(window);
}

Remembered Workspaces::placeOf(const Workspace &workspace, uint32_t window, uint64_t used) {
  Remembered place;
  place.used = used;
  place.fullscreen = workspace.fullScreen() == window;
  if (workspace.floating.holds(window)) {
    place.area = workspace.floating.areaOf(window);
  } else {
    place.stack = workspace.layout.stack(window);
  }
  return place;
}

void Workspaces::put(std::vector<Remembered> &places, const Remembered &place, uint64_t took) {
  if (took != 0) {
    std::erase_if(places, [took](const Remembered &each) { return each.used == took; });
  }
  places.insert(places.begin(), place);
  if (places.size() > kMaximumPlaces) {
    places.resize(kMaximumPlaces);
  }
}

void Workspaces::remember(Workspace &workspace, const std::string &application, uint64_t took,
                          Remembered place) {
  place.used = ++clock_;
  if (place.stack != 0) {
    workspace.layout.keep(place.stack, true);
  }

  // A stack only the place replaced or dropped named is no longer kept.
  auto &places = workspace.remembered[application];
  std::vector<uint32_t> named;
  for (const auto &each : places) {
    named.push_back(each.stack);
  }
  put(places, place, took);
  for (auto stack : named) {
    release(workspace, stack);
  }

  if (workspace.remembered.size() > kMaximumRemembered) {
    auto stalest = std::ranges::min_element(
        workspace.remembered, {}, [](const auto &entry) { return entry.second.front().used; });
    auto going = std::move(stalest->second);
    workspace.remembered.erase(stalest);
    for (const auto &each : going) {
      release(workspace, each.stack);
    }
  }
}

void Workspaces::release(Workspace &workspace, uint32_t stack) const {
  if (stack == 0 || std::ranges::any_of(workspace.remembered, [stack](const auto &entry) {
        return std::ranges::contains(entry.second, stack, &Remembered::stack);
      })) {
    return;
  }
  if (std::ranges::any_of(away_, [&](const Away &away) {
        return away.workspace == workspace.identifier && away.place.stack == stack;
      })) {
    return;
  }
  workspace.layout.keep(stack, false);
}

void Workspaces::floated(uint32_t window, bool floats) {
  auto found = applications_.find(window);
  auto *workspace = holding(window);
  if (found == applications_.end() || workspace == nullptr) {
    return;
  }
  const auto &application = found->second.application;
  auto &choices = workspace->floats;
  std::erase_if(
      choices, [&](const auto &choice) { return filesystem::sameName(choice.first, application); });
  choices.emplace_back(application, floats);
  if (choices.size() > kMaximumChoices) {
    choices.erase(choices.begin());
  }
}

std::string_view Workspaces::applicationOf(uint32_t window) const {
  auto found = applications_.find(window);
  return found == applications_.end() ? std::string_view{}
                                      : std::string_view(found->second.application);
}

bool Workspaces::reset(size_t position) {
  if (position >= workspaces_.size()) {
    return false;
  }
  auto &workspace = workspaces_[position];
  workspace.remembered.clear();
  workspace.floats.clear();
  for (auto stack : workspace.layout.stacks()) {
    release(workspace, stack);
  }
  return true;
}

settings::Value Workspaces::save(const Describe &describe) const {
  if (std::ranges::any_of(workspaces_, &Workspace::lent)) {
    // What a lent workspace leaves as it is reclaimed, as it is when its program ends.
    auto left = *this;
    for (auto position = left.count(); position-- > 0;) {
      (void)left.reclaim(position);
    }
    return left.save(describe);
  }

  Value::Array workspaces;
  for (const auto &workspace : workspaces_) {
    // What is remembered, with every window still open counted as closed where it is. They close
    // in turn: the floating ones from the bottom, then those in the tree from the last, then the
    // one focused last here.
    auto remembered = workspace.remembered;
    std::vector<uint32_t> windows;
    auto floating = workspace.floating.order();
    windows.insert(windows.end(), floating.begin(), floating.end());
    auto tiled = workspace.layout.windows();
    windows.insert(windows.end(), tiled.rbegin(), tiled.rend());
    if (std::erase(windows, workspace.focus) != 0) {
      windows.push_back(workspace.focus);
    }
    auto used = clock_;
    for (auto window : windows) {
      if (auto found = applications_.find(window); found != applications_.end()) {
        put(remembered[found->second.application], placeOf(workspace, window, ++used),
            found->second.place);
      }
    }

    Value::Object places;
    for (const auto &[application, list] : remembered) {
      Value::Array entries;
      for (const auto &place : list) {
        Value::Object entry;
        addPlace(entry, place);
        entries.push_back(Value(std::move(entry)));
      }
      places.emplace_back(application, Value(std::move(entries)));
    }

    Value::Object saved;
    saved.emplace_back("identifier", Value(static_cast<int64_t>(workspace.identifier)));
    saved.emplace_back("name", Value(workspace.name));
    if (auto shape = workspace.layout.shape()) {
      saved.emplace_back("tree", shapeValue(*shape));
    }
    saved.emplace_back("remembered", Value(std::move(places)));

    Value::Object choices;
    for (const auto &[application, floats] : workspace.floats) {
      choices.emplace_back(application, Value(floats));
    }
    saved.emplace_back("floats", Value(std::move(choices)));

    Value::Array open;
    auto held = workspace.layout.windows();
    held.insert(held.end(), floating.begin(), floating.end());
    for (auto window : held) {
      auto described = describe && (open.size() < kMaximumSaved) ? describe(window) : std::nullopt;
      if (!described) {
        continue;
      }
      Value::Object entry;
      entry.emplace_back("application", Value(described->application));
      entry.emplace_back("title", Value(described->title));
      if (!described->id.empty()) {
        entry.emplace_back("id", Value(described->id));
      }
      if (described->waits) {
        entry.emplace_back("waits", Value(true));
      }
      if (auto found = applications_.find(window); found == applications_.end()) {
        entry.emplace_back("apart", Value(true));
      } else if (found->second.application != described->application) {
        entry.emplace_back("placed", Value(found->second.application));
      }
      addPlace(entry, placeOf(workspace, window, 0));
      if (workspace.layout.shown(window)) {
        entry.emplace_back("shown", Value(true));
      }
      if (workspace.focus == window) {
        entry.emplace_back("focused", Value(true));
      }
      open.push_back(Value(std::move(entry)));
    }
    if (!open.empty()) {
      saved.emplace_back("windows", Value(std::move(open)));
    }
    workspaces.push_back(Value(std::move(saved)));
  }

  // The records, oldest connected first, the set connected now as it is, and naming only
  // workspaces there are.
  auto now = connected();
  std::vector<const Set *> records;
  for (const auto &set : sets_) {
    records.push_back(!now.displays.empty() && same(set, now) ? &now : &set);
  }
  std::ranges::sort(records, {}, [this, &now](const Set *set) {
    return set == &now ? connections_ + 1 : set->used;
  });
  Value::Array sets;
  for (const auto *set : records) {
    Value::Array displays;
    for (const auto &held : set->displays) {
      Value::Array identifiers;
      for (auto identifier : held.workspaces) {
        if (find(identifier) < workspaces_.size()) {
          identifiers.push_back(Value(static_cast<int64_t>(identifier)));
        }
      }
      Value::Object display;
      display.emplace_back("identity", Value(held.identity));
      display.emplace_back("workspaces", Value(std::move(identifiers)));
      if (find(held.shown) < workspaces_.size()) {
        display.emplace_back("shown", Value(static_cast<int64_t>(held.shown)));
      }
      if (held.at) {
        display.emplace_back("at", Value(Value::Array{Value(held.at->x), Value(held.at->y)}));
      }
      displays.push_back(Value(std::move(display)));
    }
    Value::Object saved;
    saved.emplace_back("displays", Value(std::move(displays)));
    sets.push_back(Value(std::move(saved)));
  }

  Value::Object document;
  document.emplace_back("version", Value(kSavedVersion));
  document.emplace_back("shown", Value(static_cast<int64_t>(position())));
  document.emplace_back("workspaces", Value(std::move(workspaces)));
  document.emplace_back("sets", Value(std::move(sets)));
  return Value(std::move(document));
}

std::optional<Workspaces::Saved> Workspaces::savedOf(const settings::Value &value) {
  auto place = value.isObject() ? placeIn(value) : std::nullopt;
  if (!place) {
    return std::nullopt;
  }
  auto whole = true;
  auto text = [&](std::string_view key) {
    const auto *found = value.find(key);
    whole = whole && (!found || found->isString());
    return found && found->isString() ? found->asString() : std::string();
  };
  auto flag = [&](std::string_view key) {
    const auto *found = value.find(key);
    whole = whole && (!found || found->isBoolean());
    return found && found->isBoolean() && found->asBoolean();
  };
  Saved saved;
  saved.window = {text("application"), text("title"), text("id"), flag("waits")};
  saved.place = *place;
  saved.placedAs = text("placed");
  if (saved.placedAs.empty() && !flag("apart")) {
    saved.placedAs = saved.window.application;
  }
  saved.shown = flag("shown");
  saved.focused = flag("focused");
  if (!whole || saved.window.application.empty()) {
    return std::nullopt;
  }
  return saved;
}

void Workspaces::settle(uint32_t identifier, const std::vector<Saved> &windows,
                        const Settle &settle) {
  auto position = find(identifier);
  if (position >= workspaces_.size()) {
    return;
  }
  auto &workspace = workspaces_[position];
  std::vector<uint32_t> shown;
  for (const auto &saved : windows) {
    auto window = settle ? settle(saved.window) : 0;
    if (window == 0) {
      continue;
    }
    if (saved.place.stack != 0) {
      (void)workspace.layout.place(window, saved.place.stack);
    } else {
      workspace.floating.add(window, saved.place.area);
    }
    if (!saved.placedAs.empty()) {
      // The place remembered for it, which counted it as closed there as it was saved.
      auto &belonging = applications_[window] = {saved.placedAs, 0};
      auto found = workspace.remembered.find(saved.placedAs);
      if (found != workspace.remembered.end()) {
        for (const auto &place : found->second) {
          auto taken = std::ranges::any_of(applications_, [&](const auto &entry) {
            return (entry.first != window) && (entry.second.place == place.used);
          });
          if (!taken && (place.stack == saved.place.stack) && (place.area == saved.place.area) &&
              (place.fullscreen == saved.place.fullscreen)) {
            belonging.place = place.used;
            break;
          }
        }
      }
    }
    if (saved.shown) {
      shown.push_back(window);
    }
    if (saved.place.fullscreen) {
      workspace.fullscreen = window;
    }
    if (saved.focused) {
      workspace.focus = window;
    }
  }
  for (auto window : shown) {
    workspace.layout.select(window);
  }
  for (auto stack : workspace.layout.stacks()) {
    release(workspace, stack);
  }
}

bool Workspaces::restore(const settings::Value &saved, std::string &why, const Settle &settle) {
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
  std::vector<std::vector<Saved>> asleep;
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
    if (const auto *identifier = value.find("identifier")) {
      auto kept = unsignedOf(identifier, 1);
      if (!kept || std::ranges::contains(restored, *kept, &Workspace::identifier)) {
        return refuse("a workspace's identifier is not a number of its own");
      }
      workspace.identifier = *kept;
    }
    assign(workspace, areas_.front());
    if (const auto *tree = value.find("tree")) {
      auto shape = shapeOf(*tree);
      if (shape == nullptr || !workspace.layout.restore(*shape)) {
        return refuse("a workspace's tree is not one a layout makes");
      }
    }

    // Each application's places, the first remembered last. A place on its own is a list of one.
    auto stacks = workspace.layout.stacks();
    for (const auto &[application, value] : places->asObject()) {
      auto entries = value.isArray() ? value.asArray() : Value::Array{value};
      if (application.empty()) {
        return refuse("a place has no application");
      }
      if (entries.empty() || entries.size() > kMaximumPlaces) {
        return refuse("an application has no places or too many");
      }
      std::vector<Remembered> list(entries.size());
      for (size_t index = entries.size(); index-- > 0;) {
        auto place = placeIn(entries[index]);
        if (!place) {
          return refuse("a place is neither a stack nor an area, or fullscreen neither way");
        }
        if ((place->stack != 0) && !std::ranges::contains(stacks, place->stack)) {
          return refuse("a place names a stack its tree does not have");
        }
        list[index] = *place;
        list[index].used = ++clock_;
      }
      workspace.remembered[application] = std::move(list);
    }

    // Its windows, whose stacks are kept until they are in them.
    auto &windows = asleep.emplace_back();
    if (const auto *open = value.find("windows")) {
      if (!open->isArray() || open->asArray().size() > kMaximumSaved) {
        return refuse("a workspace's windows are not a short list");
      }
      for (const auto &window : open->asArray()) {
        auto saved = savedOf(window);
        if (!saved) {
          return refuse("a window has no application or place");
        }
        if ((saved->place.stack != 0) && !std::ranges::contains(stacks, saved->place.stack)) {
          return refuse("a window is in a stack its tree does not have");
        }
        windows.push_back(std::move(*saved));
      }
    }
    for (auto stack : stacks) {
      if (!std::ranges::contains(windows, stack,
                                 [](const Saved &window) { return window.place.stack; })) {
        release(workspace, stack);
      }
    }

    if (const auto *floats = value.find("floats")) {
      if (!floats->isObject() || floats->asObject().size() > kMaximumChoices) {
        return refuse("a workspace's float choices are not a short object");
      }
      for (const auto &[application, floats] : floats->asObject()) {
        if (!floats.isBoolean()) {
          return refuse("a float choice is not true or false");
        }
        if (application.empty()) {
          return refuse("a float choice has no application");
        }
        std::erase_if(workspace.floats, [&](const auto &choice) {
          return filesystem::sameName(choice.first, application);
        });
        workspace.floats.emplace_back(application, floats.asBoolean());
      }
    }
    restored.push_back(std::move(workspace));
  }

  // What each set of displays held, naming only the workspaces listed, the oldest connected first.
  std::vector<Set> sets;
  if (const auto *records = saved.find("sets")) {
    if (!records->isArray() || records->asArray().size() > kMaximumSets) {
      return refuse("the sets of displays are not a short list");
    }
    for (const auto &record : records->asArray()) {
      const auto *displays = record.isObject() ? record.find("displays") : nullptr;
      if (displays == nullptr || !displays->isArray() || displays->asArray().empty() ||
          displays->asArray().size() > kMaximumCount) {
        return refuse("a set of displays has no list of displays");
      }
      Set set;
      set.used = sets.size() + 1;
      for (const auto &display : displays->asArray()) {
        const auto *identity = display.isObject() ? display.find("identity") : nullptr;
        const auto *held = display.isObject() ? display.find("workspaces") : nullptr;
        if (identity == nullptr || !identity->isString() || identity->asString().empty() ||
            identity->asString().size() > kMaximumIdentity || held == nullptr || !held->isArray() ||
            held->asArray().size() > kMaximumCount ||
            std::ranges::contains(set.displays, identity->asString(), &Held::identity)) {
          return refuse("a display in a set has no identity of its own or workspaces");
        }
        Held kept{identity->asString(), {}, 0};
        for (const auto &identifier : held->asArray()) {
          auto number = unsignedOf(&identifier, 1);
          if (!number) {
            return refuse("a display in a set names a workspace by something not a number");
          }
          if (std::ranges::contains(restored, *number, &Workspace::identifier)) {
            kept.workspaces.push_back(*number);
          }
        }
        if (const auto *shown = display.find("shown")) {
          auto number = unsignedOf(shown, 1);
          if (!number) {
            return refuse("a display in a set shows something not a number");
          }
          kept.shown = *number;
        }
        // Where it sat, at least zero, as the arrangement leaves every corner.
        if (const auto *at = display.find("at")) {
          auto x = at->isArray() && (at->asArray().size() == 2) ? unsignedOf(&at->asArray()[0])
                                                                : std::nullopt;
          auto y = x ? unsignedOf(&at->asArray()[1]) : std::nullopt;
          if (!y) {
            return refuse("a display in a set sits somewhere not a pair of numbers");
          }
          kept.at = arrangement::Spot{*x, *y};
        }
        set.displays.push_back(std::move(kept));
      }
      std::ranges::sort(set.displays, {}, &Held::identity);
      sets.push_back(std::move(set));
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

  // Kept identifiers stay, and a workspace saved without one is given one none has.
  for (const auto &workspace : restored) {
    nextIdentifier_ = std::max(nextIdentifier_, workspace.identifier + 1);
  }
  for (auto &workspace : restored) {
    if (workspace.identifier == 0) {
      workspace.identifier = nextIdentifier_++;
    }
  }
  std::vector<uint32_t> identifiers;
  for (const auto &workspace : restored) {
    identifiers.push_back(workspace.identifier);
  }
  workspaces_ = std::move(restored);
  away_.clear();
  sets_ = std::move(sets);
  connections_ = sets_.size();
  auto &first = areas_.front();
  first.shown = workspaces_[*position].identifier;
  current_ = first.output;
  for (auto &area : std::span(areas_).subspan(1)) {
    area.shown = 0;
  }
  connect();
  ++generation_;
  for (size_t index = 0; index < identifiers.size(); ++index) {
    this->settle(identifiers[index], asleep[index], settle);
  }

  // A window that floats by its application's choice floats in the middle, at half the size.
  Rectangle middle{static_cast<int32_t>(first.width / 4), static_cast<int32_t>(first.height / 4),
                   first.width / 2, first.height / 2};
  for (const auto &window : placing) {
    if (window.floats) {
      shown().floating.add(window.window, window.area);
      if (window.window == fullscreen) {
        shown().fullScreen(fullscreen);
      }
    } else {
      auto found = applications_.find(window.window);
      auto application = found != applications_.end() ? found->second.application : std::string();
      open(window.window, application, shown().focus, middle,
           window.window == fullscreen ? Request::kFullscreen : Request::kNormal);
    }
  }
  return true;
}
} // namespace desktop::compositor
