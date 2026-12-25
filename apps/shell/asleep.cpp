/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The windows that are asleep
 *   Desktop Shell
 **********************************************************/
#include "asleep.h"
#include "include/core/SkCanvas.h"
#include <algorithm>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <chrono>
#include <icons/controls.h>
#include <open.rpc.h>
#include <ui/control.h>
#include <utility>

namespace desktop::shell {
namespace {

// How long a program that was started has to open its window before a person is offered to open it
// again, and a running one given a window it said nothing of has before the window goes: it has
// brought another forward instead, as one with a single window does.
constexpr auto kPatience = std::chrono::seconds(30);
constexpr auto kDelivery = std::chrono::seconds(5);

// How wide what a sleeping window says is, where its window is as wide.
constexpr float kWidth = 320;
constexpr float kPadding = 8;

// An application's picture at the size a dialog's is.
class PictureControl : public ui::Control {
public:
  explicit PictureControl(std::shared_ptr<const drawing::Icon> icon) : icon_(std::move(icon)) {}

  ui::Role role() const override { return ui::Role::Label; }
  bool enabled(const ui::Element &) const override { return false; }
  bool focusable() const override { return false; }
  ui::Size measure(const ui::Tree &, const ui::Node &, ui::Constraints) const override {
    return {kSize, kSize};
  }
  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &) const override {
    const auto *icon = icon_ ? icon_.get() : p.pictures.find(icons::controls::kApplication);
    if (!icon || icon->size().isEmpty()) {
      return;
    }
    // An application's icon is drawn for a caption, so it is drawn larger here.
    SkAutoCanvasRestore restore(&p.canvas, true);
    p.canvas.translate(node.bounds.x, node.bounds.y);
    p.canvas.scale(kSize / icon->size().width(), kSize / icon->size().height());
    p.picture(*icon, {0, 0, icon->size().width(), icon->size().height()}, p.colors.text);
  }

private:
  static constexpr float kSize = 32;
  std::shared_ptr<const drawing::Icon> icon_;
};

// Room taking a share of what is left over, to center what is between two of them.
ui::Element filler(std::string key) {
  auto room = ui::column(std::move(key), {});
  room.height = ui::fill();
  return room;
}
} // namespace

Asleep::Asleep(base::Executor &executor, ui::Fonts &fonts, const ui::Pictures &pictures,
               const ui::Colors &colors, Hooks hooks)
    : executor_(executor), fonts_(fonts), pictures_(pictures), colors_(colors),
      hooks_(std::move(hooks)) {}

Asleep::~Asleep() = default;

void Asleep::take(capnp::List<SleepingWindow>::Reader listed, rpc::Compositor::Client &compositor) {
  if (stopped_) {
    return;
  }
  compositor_ = &compositor;
  std::erase_if(windows_, [&](const Held &window) {
    // One whose program came back to it and has crashed since is another, though it has its number.
    auto stays = std::any_of(listed.begin(), listed.end(), [&](const auto &each) {
      return (each.getWindow() == window->identifier) && (each.getCrash() == window->crash);
    });
    if (!stays) {
      release(window);
    }
    return !stays;
  });
  for (auto each : listed) {
    auto found = std::ranges::find_if(
        windows_, [&](const Held &window) { return window->identifier == each.getWindow(); });
    if (found == windows_.end()) {
      found = windows_.insert(windows_.end(), std::make_shared<Window>());
      (*found)->identifier = each.getWindow();
      (*found)->crash = each.getCrash();
    }
    auto &window = **found;
    window.application = each.getApplication().cStr();
    window.title = each.getTitle().cStr();
    window.id = each.getId().cStr();
    window.recorded = each.getRecorded();
    window.waits = each.getWaits();
    window.shown = each.getShown();
    if (!window.shown) {
      continue;
    }
    if (!window.host && !window.drawing) {
      window.drawing = true;
      executor_.spawn(draw(*found));
    } else if (window.host) {
      window.host->invalidate();
    }
    if (!window.waits && window.phase == Phase::Resting) {
      open(*found);
    }
  }
}

void Asleep::invalidate() {
  for (const auto &window : windows_) {
    if (window->host) {
      window->host->invalidate();
    }
  }
}

void Asleep::stop() {
  if (stopped_) {
    return;
  }
  Work held(*this);
  stopped_ = true;
  for (const auto &window : windows_) {
    release(window);
  }
  windows_.clear();
}

// Ends what is under way for a window that is no longer listed, or that the Shell leaves.
void Asleep::release(const Held &window) {
  window->gone = true;
  window->process.close();
  window->timer.close();
  if (window->host) {
    executor_.spawn(close(window));
  }
}

base::Task Asleep::close(Held window) {
  Work held(*this);
  co_await window->host->drain();
  window->host->close();
  window->host.reset();
}

base::Task Asleep::draw(Held window) {
  Work held(*this);
  auto request = compositor_->drawAsleepRequest();
  request.setWindow(window->identifier);
  auto answer = co_await request.send();
  window->drawing = false;
  if (!answer.ok() || window->gone) {
    co_return;
  }
  ui::WindowHost::Options options;
  options.name = "sleeping window";
  options.padding = kPadding;
  auto host = std::make_unique<ui::WindowHost>(
      executor_, [this, weak = std::weak_ptr(window)] { return view(weak); }, fonts_, pictures_,
      colors_, std::move(options));
  if (!co_await host->window().attach(answer.handles.channel.take()) || window->gone) {
    host->close();
    co_return;
  }
  window->host = std::move(host);
  if (!window->host->start()) {
    base::logWarning("What a sleeping window says could not be drawn.");
  }
}

void Asleep::open(const Held &window, bool asked) {
  if (window->phase == Phase::Opening || window->phase == Phase::Lost ||
      !hooks_.installed(window->application)) {
    return;
  }
  window->phase = Phase::Opening;
  executor_.spawn(opening(window, ++window->attempt, asked));
}

base::Task Asleep::opening(Held window, unsigned attempt, bool asked) {
  Work held(*this);
  if (asked && window->crash) {
    (void)co_await hooks_.dismiss(window->crash);
    if (window->gone) {
      co_return;
    }
  }
  auto opened = co_await base::openService(executor_, "open");
  if (!opened.ok()) {
    base::logError("The Open service is unavailable (%ld).", static_cast<long>(opened.status()));
    failed(*window);
    co_return;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  transport.start();
  auto request = broker.restoreRequest();
  request.setApplication(window->application.c_str());
  request.setId(window->id.c_str());
  auto answer = co_await request.send();
  transport.stop();
  if (!answer.ok()) {
    base::logWarning("Could not open %s for its window (%ld).", window->application.c_str(),
                     static_cast<long>(answer.status()));
    failed(*window, answer.status() == SystemCallError::kNotFound);
    co_return;
  }
  if (window->gone) {
    co_return;
  }
  auto delivered = answer.results().getDelivered();
  if (!delivered) {
    window->process = answer.handles.process.take();
    executor_.spawn(awaitEnd(window, attempt));
  }
  executor_.spawn(awaitTimer(window, attempt, delivered));
}

// A program that ends without having opened its window never will.
base::Task Asleep::awaitEnd(Held window, unsigned attempt) {
  Work held(*this);
  auto status = co_await base::Awaitable(executor_, window->process.handle());
  if (status == SystemCallError::kSuccess && attempt == window->attempt) {
    failed(*window);
  }
}

base::Task Asleep::awaitTimer(Held window, unsigned attempt, bool delivered) {
  Work held(*this);
  auto leaves = delivered && !window->recorded;
  window->timer = base::Timer::create();
  window->timer.setAfter(leaves ? std::chrono::microseconds(kDelivery)
                                : std::chrono::microseconds(kPatience));
  auto status = co_await base::Awaitable(executor_, window->timer.handle());
  if (status != SystemCallError::kSuccess || window->gone || attempt != window->attempt ||
      window->phase != Phase::Opening) {
    co_return;
  }
  if (!leaves) {
    failed(*window);
    co_return;
  }
  auto request = compositor_->closeAsleepRequest();
  request.setWindow(window->identifier);
  (void)co_await request.send();
}

void Asleep::failed(Window &window, bool lost) {
  window.phase = lost ? Phase::Lost : Phase::Failed;
  if (!window.gone && window.host) {
    window.host->invalidate();
  }
}

ui::Element Asleep::view(const std::weak_ptr<Window> &held) {
  auto window = held.lock();
  if (!window || !window->host) {
    return ui::column("asleep", {});
  }
  auto name = hooks_.titleOf(window->application);
  auto installed = hooks_.installed(window->application);

  std::string line;
  if (!installed) {
    line = name + " is not installed.";
  } else if (window->phase == Phase::Opening) {
    line = "Opening…";
  } else if (window->phase == Phase::Failed) {
    line = "Could not open " + name + ".";
  } else if (window->phase == Phase::Lost) {
    line = name + " did not keep this window.";
  } else if (window->crash) {
    line = name + " quit unexpectedly.";
  }
  std::vector<ui::Element> text{
      ui::label("title", window->title.empty() ? name : window->title, ui::LabelStyle::Heading)};
  if (!line.empty()) {
    text.push_back(ui::paragraph("line", std::move(line)));
  }

  ui::Element picture;
  picture.key = "picture";
  picture.label = name;
  picture.control = std::make_shared<const PictureControl>(hooks_.iconOf(window->application));
  std::vector<ui::Element> rows{
      ui::row("said", {std::move(picture), ui::column("text", std::move(text), {.gap = 0})},
              {.gap = 10, .alignTop = true})};
  if (installed && window->phase != Phase::Opening && window->phase != Phase::Lost) {
    std::vector<ui::Element> buttons{ui::spacer("before")};
    if (window->crash && hooks_.hasDetails(window->crash)) {
      buttons.push_back(ui::button(
          "details", "Details…",
          {window->alive, [this, crash = window->crash] { hooks_.showDetails(crash); }}));
    }
    buttons.push_back(ui::defaultButton("open", "Open", {window->alive, [this, held] {
                                                           if (auto window = held.lock()) {
                                                             open(window, true);
                                                           }
                                                         }}));
    rows.push_back(ui::row("buttons", std::move(buttons)));
  }

  auto content = ui::column("content", std::move(rows), {.gap = 10});
  const auto &configuration = window->host->window().configuration();
  auto room = static_cast<float>(configuration.width) - 2 * kPadding;
  content.width = ui::fixed(std::clamp(room, 1.0f, kWidth));
  auto whole = ui::column(
      "asleep", {filler("above"),
                 ui::row("middle", {ui::spacer("left"), std::move(content), ui::spacer("right")}),
                 filler("below")});
  whole.height = ui::fill();
  return whole;
}
} // namespace desktop::shell
