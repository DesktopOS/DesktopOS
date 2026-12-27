/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reaching windows' controls from outside them
 *   Desktop Automation Library
 **********************************************************/
#include <algorithm>
#include <automation.capnp.h>
#include <automation.rpc.h>
#include <automation/automation.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <charconv>
#include <cmath>
#include <description/wire.h>
#include <iterator>
#include <window.capnp.h>
#include <window.rpc.h>

namespace desktop::automation {

using description::Action;
using description::Area;
using description::Node;

namespace {

// How many times a read that takes more than one answer starts over because the controls changed
// between two.
constexpr int kAttempts = 4;

// The enumerations are declared in the same order on both sides.
template <typename To, typename From> To as(From value) {
  return static_cast<To>(static_cast<uint16_t>(value));
}

constexpr std::string_view kKinds[] = {"window", "dialog", "panel",  "popup",
                                       "menu",   "hud",    "overlay"};

bool same(char a, char b) {
  auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
  return lower(a) == lower(b);
}
bool sameText(std::string_view a, std::string_view b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), same);
}

} // namespace

std::string_view nameOf(Kind kind) {
  auto index = static_cast<size_t>(kind);
  return index < std::size(kKinds) ? kKinds[index] : std::string_view("unknown");
}

const Window *findWindow(const std::vector<Window> &windows, std::string_view name) {
  uint32_t identifier = 0;
  auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), identifier);
  if (error == std::errc() && end == name.data() + name.size()) {
    auto found = std::ranges::find(windows, identifier, &Window::identifier);
    return found == windows.end() ? nullptr : &*found;
  }
  const Window *best = nullptr;
  auto rank = [](const Window &window) {
    return (window.current ? 8 : 0) + (window.focused ? 4 : 0) + (window.automatable ? 2 : 0) +
           (window.kind == Kind::Window ? 1 : 0);
  };
  for (const auto &window : windows) {
    if (!sameText(window.application, name) && !sameText(window.title, name)) {
      continue;
    }
    if (!best || rank(window) > rank(*best)) {
      best = &window;
    }
  }
  return best;
}

struct Desktop::State {
  explicit State(base::Executor &executor, base::Channel channel)
      : transport(executor, std::move(channel), rpc::Compositor::kInterfaceId),
        compositor(transport) {
    transport.start();
  }
  base::rpc::Client transport;
  rpc::Compositor::Client compositor;
};

Desktop::Desktop(base::Executor &executor) : executor_(executor) {}
Desktop::~Desktop() = default;

base::Async<SystemCallError> Desktop::open() {
  if (state_) {
    co_return SystemCallError::kSuccess;
  }
  auto opened = co_await base::openService(executor_, "windows");
  if (!opened.ok()) {
    co_return opened.status();
  }
  state_ = std::make_unique<State>(executor_, opened.handles.service.take());
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Desktop::windows(std::vector<Window> &into, uint32_t since,
                                              uint32_t *generation) {
  if (!state_) {
    co_return SystemCallError::kNotReady;
  }
  auto request = state_->compositor.windowsRequest();
  request.setSince(since);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  into.clear();
  for (auto listed : answered.results().getWindows()) {
    into.push_back({listed.getIdentifier(), as<Kind>(listed.getKind()), listed.getOwner(),
                    listed.getApplication().cStr(), listed.getTitle().cStr(),
                    listed.getAutomatable(), listed.getFocused(), listed.getCurrent(),
                    listed.getShown(), listed.getWorkspace(), listed.getAside()});
  }
  if (generation) {
    *generation = answered.results().getGeneration();
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Desktop::automate(uint32_t window, base::Channel &into) {
  if (!state_) {
    co_return SystemCallError::kNotReady;
  }
  auto request = state_->compositor.automateRequest();
  request.setWindow(window);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  into = answered.handles.automation.take();
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Desktop::highlight(uint32_t window, Area area) {
  if (!state_) {
    co_return SystemCallError::kNotReady;
  }
  auto request = state_->compositor.highlightRequest();
  request.setWindow(window);
  if (!area.empty()) {
    auto left = std::max(0.0f, std::floor(area.x));
    auto top = std::max(0.0f, std::floor(area.y));
    request.setX(static_cast<uint32_t>(left));
    request.setY(static_cast<uint32_t>(top));
    request.setWidth(static_cast<uint32_t>(std::ceil(area.x + area.width) - left));
    request.setHeight(static_cast<uint32_t>(std::ceil(area.y + area.height) - top));
  }
  auto answered = co_await request.send();
  co_return answered.ok() ? SystemCallError::kSuccess : answered.status();
}

base::Async<SystemCallError> Desktop::workspaces(std::vector<Workspace> &into, uint32_t since,
                                                 uint32_t *generation) {
  if (!state_) {
    co_return SystemCallError::kNotReady;
  }
  auto request = state_->compositor.workspacesRequest();
  request.setSince(since);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  into.clear();
  for (auto listed : answered.results().getWorkspaces()) {
    into.push_back({listed.getIdentifier(), listed.getName().cStr(),
                    listed.getIdentifier() == answered.results().getShown()});
  }
  if (generation) {
    *generation = answered.results().getGeneration();
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Desktop::lendWorkspace(std::string name) {
  if (!state_) {
    co_return SystemCallError::kNotReady;
  }
  auto request = state_->compositor.lendWorkspaceRequest();
  request.setName(name.c_str());
  co_return (co_await request.send()).status();
}

base::Async<SystemCallError> Desktop::use(uint32_t window) {
  if (!state_) {
    co_return SystemCallError::kNotReady;
  }
  auto request = state_->compositor.useWindowRequest();
  request.setWindow(window);
  co_return (co_await request.send()).status();
}

base::Async<SystemCallError> Desktop::setAside(uint32_t window, bool aside) {
  if (!state_) {
    co_return SystemCallError::kNotReady;
  }
  auto request = state_->compositor.setAsideRequest();
  request.setWindow(window);
  request.setAside(aside);
  co_return (co_await request.send()).status();
}

base::Async<SystemCallError> Desktop::show(uint32_t window) {
  if (!state_) {
    co_return SystemCallError::kNotReady;
  }
  auto request = state_->compositor.showWindowRequest();
  request.setWindow(window);
  co_return (co_await request.send()).status();
}

base::Async<SystemCallError> Desktop::close(uint32_t window) {
  if (!state_) {
    co_return SystemCallError::kNotReady;
  }
  auto request = state_->compositor.closeWindowRequest();
  request.setWindow(window);
  co_return (co_await request.send()).status();
}

void Desktop::stop() {
  if (state_) {
    state_->transport.close();
  }
}

bool Desktop::finished() const { return !state_ || state_->transport.finished(); }

struct Controls::State {
  State(base::Executor &executor, base::Channel channel)
      : transport(executor, std::move(channel), rpc::Automation::kInterfaceId),
        controls(transport) {
    transport.start();
  }
  base::rpc::Client transport;
  rpc::Automation::Client controls;
};

Controls::Controls(base::Executor &executor, base::Channel channel)
    : state_(std::make_unique<State>(executor, std::move(channel))) {}
Controls::~Controls() = default;

base::Async<SystemCallError> Controls::fetch(std::string path, Node &into, uint32_t depth,
                                             size_t first, uint64_t &generation) {
  auto request = state_->controls.getRequest();
  request.setPath(path);
  request.setDepth(depth);
  request.setFirst(static_cast<uint32_t>(first));
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  description::read(answered.results().getNode(), into);
  generation = answered.results().getGeneration();
  co_return SystemCallError::kSuccess;
}

// Reads the children answers left out of a node, from the first one missing, and then those left
// out of each of its children. kBusy if the controls changed meanwhile.
base::Async<SystemCallError> Controls::complete(Node &node, uint32_t depth, uint64_t generation) {
  if (depth == 0) {
    co_return SystemCallError::kSuccess;
  }
  while (node.children.size() < node.childCount) {
    uint64_t now = 0;
    Node more;
    auto status = co_await fetch(node.path, more, depth, node.children.size(), now);
    if (status == SystemCallError::kNotFound ||
        (status == SystemCallError::kSuccess && (now != generation || more.children.empty()))) {
      co_return SystemCallError::kBusy;
    }
    if (status != SystemCallError::kSuccess) {
      co_return status;
    }
    std::ranges::move(more.children, std::back_inserter(node.children));
  }
  for (auto &child : node.children) {
    auto status = co_await complete(child, depth == kEveryLevel ? depth : depth - 1, generation);
    if (status != SystemCallError::kSuccess) {
      co_return status;
    }
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Controls::get(std::string_view path, Node &into, uint32_t depth,
                                           uint64_t *generation) {
  std::string asked(path);
  for (int attempt = 0; attempt < kAttempts; ++attempt) {
    uint64_t first = 0;
    auto status = co_await fetch(asked, into, depth, 0, first);
    if (status == SystemCallError::kSuccess) {
      status = co_await complete(into, depth, first);
    }
    if (status == SystemCallError::kSuccess && generation) {
      *generation = first;
    }
    if (status != SystemCallError::kBusy) {
      co_return status;
    }
  }
  co_return SystemCallError::kBusy;
}

base::Async<SystemCallError> Controls::rows(std::string_view path, description::Table &into,
                                            uint64_t first, uint64_t count, uint64_t *generation) {
  std::string asked(path);
  for (int attempt = 0; attempt < kAttempts; ++attempt) {
    std::optional<uint64_t> since;
    bool changed = false;
    std::vector<description::Row> read;
    while (true) {
      auto request = state_->controls.rowsRequest();
      request.setPath(asked);
      request.setFirst(first + read.size());
      request.setCount(static_cast<uint32_t>(std::min<uint64_t>(count - read.size(), UINT32_MAX)));
      auto answered = co_await request.send();
      if (!answered.ok()) {
        co_return answered.status();
      }
      auto now = answered.results().getGeneration();
      if (since && *since != now) {
        changed = true;
        break;
      }
      since = now;
      description::read(answered.results().getTable(), into);
      auto given = into.rows.size();
      std::ranges::move(into.rows, std::back_inserter(read));
      if (given == 0 || read.size() >= count || first + read.size() >= into.count) {
        break;
      }
    }
    if (!changed) {
      into.first = first;
      into.rows = std::move(read);
      if (generation) {
        *generation = *since;
      }
      co_return SystemCallError::kSuccess;
    }
  }
  co_return SystemCallError::kBusy;
}

base::Async<SystemCallError> Controls::lines(std::string_view path, description::Lines &into,
                                             uint64_t first, uint64_t count, uint64_t *generation) {
  std::string asked(path);
  for (int attempt = 0; attempt < kAttempts; ++attempt) {
    std::optional<uint64_t> since;
    bool changed = false;
    std::vector<std::string> read;
    while (true) {
      auto request = state_->controls.linesRequest();
      request.setPath(asked);
      request.setFirst(first + read.size());
      request.setCount(static_cast<uint32_t>(std::min<uint64_t>(count - read.size(), UINT32_MAX)));
      auto answered = co_await request.send();
      if (!answered.ok()) {
        co_return answered.status();
      }
      auto now = answered.results().getGeneration();
      if (since && *since != now) {
        changed = true;
        break;
      }
      since = now;
      description::read(answered.results().getLines(), into);
      auto given = into.lines.size();
      std::ranges::move(into.lines, std::back_inserter(read));
      if (given == 0 || read.size() >= count || first + read.size() >= into.count) {
        break;
      }
    }
    if (!changed) {
      into.first = first;
      into.lines = std::move(read);
      if (generation) {
        *generation = *since;
      }
      co_return SystemCallError::kSuccess;
    }
  }
  co_return SystemCallError::kBusy;
}

base::Async<SystemCallError> Controls::image(std::string_view path, uint32_t width, uint32_t height,
                                             description::Pixels &into) {
  std::string asked(path);
  for (int attempt = 0; attempt < kAttempts; ++attempt) {
    into = {};
    bool changed = false;
    while (true) {
      auto stride = size_t{into.image.width} * 3;
      auto request = state_->controls.imageRequest();
      request.setPath(asked);
      request.setWidth(width);
      request.setHeight(height);
      request.setFirst(stride ? static_cast<uint32_t>(into.bytes.size() / stride) : 0);
      auto answered = co_await request.send();
      if (!answered.ok()) {
        co_return answered.status();
      }
      description::Image image;
      description::read(answered.results().getImage(), image);
      auto pixels = answered.results().getPixels();
      changed = !into.bytes.empty() && image != into.image;
      if (changed) {
        break;
      }
      into.image = image;
      into.bytes.insert(into.bytes.end(), pixels.begin(), pixels.end());
      auto whole = size_t{image.width} * image.height * 3;
      if (into.bytes.size() == whole) {
        co_return SystemCallError::kSuccess;
      }
      // Rows that are not whole, or none, or too many, are no picture.
      if (pixels.size() == 0 || into.bytes.size() > whole || image.width > kLargestImage ||
          image.height > kLargestImage || pixels.size() % (size_t{image.width} * 3) != 0) {
        into = {};
        co_return SystemCallError::kInvalid;
      }
    }
  }
  into = {};
  co_return SystemCallError::kBusy;
}

base::Async<SystemCallError> Controls::sort(std::string_view path, const description::Order &order,
                                            uint64_t *generation) {
  auto request = state_->controls.sortRequest();
  request.setPath(capnp::Text::Reader(path.data(), path.size()));
  request.setColumn(order.column);
  request.setDescending(order.descending);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  if (generation) {
    *generation = answered.results().getGeneration();
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Controls::dismiss() {
  auto answered = co_await state_->controls.dismissRequest().send();
  co_return answered.ok() ? SystemCallError::kSuccess : answered.status();
}

base::Async<SystemCallError> Controls::set(std::string_view path, std::string_view value,
                                           uint64_t *generation) {
  auto request = state_->controls.setRequest();
  request.setPath(capnp::Text::Reader(path.data(), path.size()));
  request.setValue(capnp::Text::Reader(value.data(), value.size()));
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  if (generation) {
    *generation = answered.results().getGeneration();
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Controls::execute(std::string_view path, Action action,
                                               uint64_t *generation) {
  auto request = state_->controls.executeRequest();
  request.setPath(capnp::Text::Reader(path.data(), path.size()));
  request.setAction(as<::Description::Action>(action));
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  if (generation) {
    *generation = answered.results().getGeneration();
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Controls::changed(uint64_t since, uint64_t &generation) {
  auto request = state_->controls.changedRequest();
  request.setSince(since);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  generation = answered.results().getGeneration();
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Controls::settle(uint64_t *generation) {
  auto answered = co_await state_->controls.settleRequest().send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  if (generation) {
    *generation = answered.results().getGeneration();
  }
  co_return SystemCallError::kSuccess;
}

void Controls::stop() { state_->transport.close(); }

bool Controls::finished() const { return state_->transport.finished(); }
} // namespace desktop::automation
