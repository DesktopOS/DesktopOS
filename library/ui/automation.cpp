/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A window's controls served to programs outside it
 *   Desktop UI Library
 **********************************************************/
#include "automating.h"

#include <algorithm>
#include <automation.capnp.h>
#include <automation.rpc.h>
#include <automation/automation.h>
#include <base/rpc/server.h>
#include <cmath>
#include <description/wire.h>
#include <drawing/raster.h>
#include <string_view>
#include <ui/control.h>
#include <ui/paint.h>
#include <utility>

namespace desktop::ui {
namespace {

// How much of one answer's 64 KB the nodes a read gives may take, by description::costOf's
// estimate, leaving the rest for what the estimate misses.
constexpr size_t kBudget = 40 * 1024;

// A node's place in an answer: its semantics, and which of its children fit.
struct Planned {
  const Node *node = nullptr;
  Semantics semantics;
  std::vector<Planned> children;
};

// Plans the nodes an answer gives, in declaration order, until the budget runs out; from then on
// nothing more is given, so each node's children in the answer are the first of its own, or for the
// node asked for, those from the child asked for on. That node and the first of those are given
// whatever their size, so a caller always gets further.
struct Planner {
  const Tree &tree;
  size_t spent = 0;
  bool exhausted = false;

  Planned plan(const Node &node, uint32_t depth, size_t first) {
    auto planned = describe(node);
    spent += costOf(planned);
    if (depth > 0) {
      for (auto index = first; index < node.children.size(); ++index) {
        if (!add(planned, node.children[index], depth - 1, index == first)) {
          break;
        }
      }
    }
    return planned;
  }

private:
  Planned describe(const Node &node) const {
    Planned planned{&node, {}, {}};
    if (node.element.control) {
      planned.semantics = node.element.control->semantics(tree, node);
    }
    return planned;
  }
  static size_t costOf(const Planned &planned) {
    return description::costOf(planned.semantics) + description::costOf(planned.node->id);
  }

  // Plans a child and what is inside it. False if there is no room for it, which there always is
  // when it is `needed`.
  bool add(Planned &parent, const Node &node, uint32_t depth, bool needed) {
    auto planned = describe(node);
    auto cost = costOf(planned);
    if (!needed && (exhausted || spent + cost > kBudget)) {
      exhausted = true;
      return false;
    }
    spent += cost;
    if (depth > 0) {
      for (const auto &child : node.children) {
        if (!add(planned, child, depth - 1, false)) {
          break;
        }
      }
    }
    parent.children.push_back(std::move(planned));
    return true;
  }
};

description::Area areaOf(const Rect &rect) { return {rect.x, rect.y, rect.width, rect.height}; }

void write(const Planned &planned, ::Description::Node::Builder into) {
  const auto &node = *planned.node;
  description::write(planned.semantics, into);
  into.setPath(node.id);
  description::write(areaOf(node.bounds), into.initBounds());
  description::write(areaOf(node.clip), into.initShown());
  into.setChildCount(static_cast<uint32_t>(node.children.size()));
  auto children = into.initChildren(static_cast<unsigned>(planned.children.size()));
  for (unsigned index = 0; index < children.size(); ++index) {
    write(planned.children[index], children[index]);
  }
}

// A picture made to fit a size over a color, kept while an answer after another gives its rows.
struct Fitted {
  description::Pixels pixels;
  uint32_t width = 0, height = 0; // What it was to fit.

  void make(SkImage &picture, uint32_t acrossMost, uint32_t downMost, uint32_t background) {
    width = acrossMost;
    height = downMost;
    auto wide = static_cast<float>(picture.width()), tall = static_cast<float>(picture.height());
    auto scale =
        std::min({1.0f, static_cast<float>(width) / wide, static_cast<float>(height) / tall});
    auto &image = pixels.image;
    image = {.identity = picture.uniqueID(),
             .width = std::max(1u, static_cast<uint32_t>(std::lround(wide * scale))),
             .height = std::max(1u, static_cast<uint32_t>(std::lround(tall * scale)))};
    std::vector<uint32_t> drawn(size_t{image.width} * image.height);
    auto surface = drawing::wrapRaster({drawn.data(), image.width, image.height, image.width * 4},
                                       SkColorSpace::MakeSRGB());
    pixels.bytes.clear();
    if (!surface) {
      return;
    }
    auto &canvas = *surface->getCanvas();
    canvas.clear(drawing::opaque(background));
    canvas.drawImageRect(
        &picture, SkRect::MakeWH(static_cast<float>(image.width), static_cast<float>(image.height)),
        SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
    pixels.bytes.reserve(drawn.size() * 3);
    for (auto pixel : drawn) {
      for (int shift : {16, 8, 0}) {
        pixels.bytes.push_back(static_cast<uint8_t>(pixel >> shift));
      }
    }
  }
};

} // namespace

// One program's channel to the controls.
struct WindowHost::Automating::Connection : public rpc::Automation::Service {
  explicit Connection(Automating &automating) : automating(automating) {}

  // Counts a call as the host's work, so draining the host waits for every call to end, those
  // waiting for a change included, which stop wakes.
  struct Call {
    WindowHost &host;
    explicit Call(WindowHost &host) : host(host) { ++host.work_; }
    ~Call() {
      --host.work_;
      host.checkIdle();
    }
  };

  // The node a call names: the root for an empty path. Fails the call and returns null if there is
  // none, or the host has stopped.
  template <typename Context> const Node *find(Context &context, std::string_view path) {
    auto &host = automating.host;
    if (!host.running_) {
      context.fail(SystemCallError::kCanceled);
      return nullptr;
    }
    const auto *node = path.empty() ? &host.tree_.root() : host.tree_.find(path);
    if (!node || !node->element.control) {
      context.fail(SystemCallError::kNotFound);
      return nullptr;
    }
    return node;
  }

  base::rpc::Handled get(GetContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    auto path = context.params().getPath();
    // Nothing has a place until the window's first frame lays it out.
    co_await Presented{host};
    // A declaration applied since the last frame has not been laid out, so what it added has no
    // place yet; laying it out at the last size gives it one, which the next frame keeps.
    if (host.running_ && host.dirty_ && host.frames_ > 0) {
      host.tree_.relayout();
    }
    const auto *node = find(context, {path.cStr(), path.size()});
    if (!node) {
      co_return;
    }
    Planner planner{host.tree_};
    auto planned = planner.plan(*node, context.params().getDepth(), context.params().getFirst());
    write(planned, context.results().initNode());
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  base::rpc::Handled set(SetContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    auto path = context.params().getPath();
    const auto *node = find(context, {path.cStr(), path.size()});
    if (!node) {
      co_return;
    }
    auto semantics = node->element.control->semantics(host.tree_, *node);
    if (!semantics.enabled) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    if (!semantics.settable) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    auto value = context.params().getValue();
    // The node is found again by its own path, which names it whatever the call named.
    Id id = node->id;
    if (!host.tree_.set(id, {value.cStr(), value.size()})) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    host.automated();
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  base::rpc::Handled execute(ExecuteContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    auto path = context.params().getPath();
    const auto *node = find(context, {path.cStr(), path.size()});
    if (!node) {
      co_return;
    }
    auto semantics = node->element.control->semantics(host.tree_, *node);
    // The actions are declared in the same order on both sides.
    auto act = static_cast<Act>(static_cast<uint16_t>(context.params().getAction()));
    if (!semantics.enabled) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    if (std::ranges::find(semantics.actions, act) == semantics.actions.end()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    // Whether it did anything, as a slider at its end does not, the call did what it asked. The
    // node is found again by its own path, which names it whatever the call named.
    Id id = node->id;
    (void)host.tree_.act(id, act);
    host.automated();
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  base::rpc::Handled changed(ChangedContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    auto since = context.params().getSince();
    while (host.running_ && !ended && host.generation_ == since) {
      co_await automating.changes;
    }
    if (!host.running_ || ended) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  base::rpc::Handled settle(SettleContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    while (host.running_ && !ended && host.performing_ > 0) {
      co_await automating.settles;
    }
    if (!host.running_ || ended) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  base::rpc::Handled rows(RowsContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    auto path = context.params().getPath();
    const auto *node = find(context, {path.cStr(), path.size()});
    if (!node) {
      co_return;
    }
    const auto &control = *node->element.control;
    auto semantics = control.semantics(host.tree_, *node);
    if (!semantics.table) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    // Made a few at a time, so a table with many is not asked for more than fit. The first is given
    // whatever its size, so a caller always gets further.
    constexpr size_t kTogether = 32;
    auto &table = *semantics.table;
    table.first = context.params().getFirst();
    auto spent = description::costOf(semantics);
    size_t left = context.params().getCount();
    bool full = false;
    while (left > 0 && !full) {
      auto made = control.rows(host.tree_, *node, table.first + table.rows.size(),
                               std::min(left, kTogether));
      left = made.empty() ? 0 : left - made.size();
      for (auto &row : made) {
        spent += description::costOf(row);
        full = spent > kBudget && !table.rows.empty();
        if (full) {
          break;
        }
        table.rows.push_back(std::move(row));
      }
    }
    description::write(table, context.results().initTable());
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  base::rpc::Handled lines(LinesContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    auto path = context.params().getPath();
    const auto *node = find(context, {path.cStr(), path.size()});
    if (!node) {
      co_return;
    }
    const auto &control = *node->element.control;
    auto semantics = control.semantics(host.tree_, *node);
    if (!semantics.lines) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    // A few at a time, and the first whatever its size, as rows are.
    constexpr size_t kTogether = 32;
    auto &lines = *semantics.lines;
    lines.first = context.params().getFirst();
    size_t spent = 0, left = context.params().getCount();
    bool full = false;
    while (left > 0 && !full) {
      auto made = control.lines(host.tree_, *node, lines.first + lines.lines.size(),
                                std::min(left, kTogether));
      left = made.empty() ? 0 : left - made.size();
      for (auto &line : made) {
        spent += description::costOfLine(line);
        full = spent > kBudget && !lines.lines.empty();
        if (full) {
          break;
        }
        lines.lines.push_back(std::move(line));
      }
    }
    description::write(lines, context.results().initLines());
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  base::rpc::Handled image(ImageContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    auto params = context.params();
    auto path = params.getPath();
    const auto *node = find(context, {path.cStr(), path.size()});
    if (!node) {
      co_return;
    }
    auto picture = node->element.control->image(host.tree_, *node);
    if (!picture) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    auto width = std::min(params.getWidth(), automation::kLargestImage);
    auto height = std::min(params.getHeight(), automation::kLargestImage);
    if (!width || !height) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (!fitted || fitted->pixels.image.identity != picture->uniqueID() || fitted->width != width ||
        fitted->height != height) {
      fitted = std::make_unique<Fitted>();
      fitted->make(*picture, width, height, host.colors_.face);
    }
    const auto &pixels = fitted->pixels;
    auto stride = size_t{pixels.image.width} * 3;
    auto from = std::min(pixels.bytes.size(), params.getFirst() * stride);
    auto size =
        std::min(pixels.bytes.size() - from, std::max<size_t>(1, kBudget / stride) * stride);
    description::write(pixels.image, context.results().initImage());
    context.results().setPixels(capnp::Data::Reader(pixels.bytes.data() + from, size));
    context.results().setGeneration(host.generation_);
    // The last rows are the end of what it is kept for.
    if (from + size == pixels.bytes.size()) {
      fitted.reset();
    }
    context.reply();
  }

  base::rpc::Handled sort(SortContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    auto params = context.params();
    auto path = params.getPath();
    const auto *found = find(context, {path.cStr(), path.size()});
    if (!found) {
      co_return;
    }
    auto semantics = found->element.control->semantics(host.tree_, *found);
    if (!semantics.enabled) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    if (!semantics.table || !semantics.table->sorts) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    auto *node = host.tree_.node(found->id);
    if (!node || !node->element.control->sort(
                     host.tree_, *node, {params.getColumn().cStr(), params.getDescending()})) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    host.automated();
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  base::rpc::Handled dismiss(DismissContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    if (!host.running_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (!host.tree_.overlay().empty()) {
      host.overlayLost(false);
    } else if (host.parent_) {
      // As its close button would, which its owner may refuse. Closing it ends this channel, so it
      // is answered first.
      context.reply();
      window::Event close;
      close.kind = window::Input::kClose;
      if (!host.options_.intercept || !host.options_.intercept(close)) {
        host.end(End::Closed, "");
      }
      co_return;
    } else {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    context.reply();
  }

  // The program closed its end: its waiting calls end.
  static void disconnected(void *state) {
    auto &connection = *static_cast<Connection *>(state);
    connection.ended = true;
    connection.automating.changes.notify();
    connection.automating.settles.notify();
  }

  Automating &automating;
  bool ended = false;
  std::unique_ptr<Fitted> fitted;

  // Destroyed before the service it calls into.
  std::unique_ptr<rpc::Automation::Server> server;
};

WindowHost::Automating::Automating(WindowHost &host)
    : host(host), changes(host.executor_), settles(host.executor_) {}

WindowHost::Automating::~Automating() = default;

void WindowHost::Automating::connect(base::Channel channel) {
  std::erase_if(connections, [](const std::unique_ptr<Connection> &connection) {
    return connection->server->finished() && connection->server->idle();
  });
  auto connection = std::make_unique<Connection>(*this);
  connection->server =
      std::make_unique<rpc::Automation::Server>(host.executor_, std::move(channel), *connection);
  connection->server->onEnded(Connection::disconnected, connection.get());
  connection->server->start();
  connections.push_back(std::move(connection));
}

void WindowHost::Automating::stop() {
  for (auto &connection : connections) {
    connection->ended = true;
    connection->server->close();
  }
  changes.notify();
  settles.notify();
}

base::Task WindowHost::offerAutomation() {
  struct Held {
    WindowHost &host;
    ~Held() {
      --host.work_;
      host.checkIdle();
    }
  } held{*this};
  while (running_) {
    auto channel = co_await window_.automation();
    // Refused, as the trusted window is, or stopped.
    if (!running_ || !channel.valid()) {
      break;
    }
    automating_->connect(std::move(channel));
  }
}

// What a program's call did to the tree is carried out as input's is: an edit it asked for, an
// overlay it opened or closed, text sent with Super+Shift+O, and the declaration rebuilt.
void WindowHost::automated() {
  if (!running_) {
    return;
  }
  edited();
  syncOverlay();
  plumbIfAsked();
  invalidate();
}
} // namespace desktop::ui
