/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Task contexts, one shown at a time
 *   Desktop Core Program
 **********************************************************/
#include "workspaces.h"
#include <algorithm>
#include <utility>

namespace desktop::compositor {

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
  receive(to, window, floating, area);
  to.focus = window;
  return true;
}

uint32_t Workspaces::forget(uint32_t window) {
  auto *from = holding(window);
  if (from == nullptr) {
    return 0;
  }
  from->floating.remove(window);
  return from->layout.remove(window);
}
} // namespace desktop::compositor
