#include "model.h"
#include <algorithm>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <cstdio>
#include <ctime>
#include <drawing/raster.h>
#include <drawing/skia.h>
#include <keyboard.capnp.h>
#include <loader.rpc.h>
#include <power.capnp.h>
#include <power.rpc.h>
#include <service_registry.rpc.h>
#include <string>
#include <ui/input.h>
#include <ui/paint.h>
#include <ui/theme.h>
#include <utility>
#include <window/window.h>

namespace desktop::shell {
class Application {
  struct Work {
    Application &app;
    Work(Application &app) : app(app) { ++app.work_; }
    ~Work() {
      if (--app.work_ == 0 && !app.running_) {
        app.executor_.stop();
      }
    }
  };

public:
  Application(base::Executor &executor, char **environment, bool smoke)
      : executor_(executor), window_(executor), environment_(environment), smoke_(smoke) {
    model_.launch = [this](std::string name) {
      status_.clear();
      invalidate();
      executor_.spawn(launch(std::move(name)));
    };
    model_.menu = [this] { executor_.spawn(openSurface(false)); };
    model_.dismiss = [this] { closeSurface(); };
    model_.shutdown = [this] { executor_.spawn(stopMachine(false)); };
    model_.restart = [this] { executor_.spawn(stopMachine(true)); };
  }
  void stop() {
    running_ = false;
    model_.lifetime.cancel();
    window_.stop();
    if (surface_) {
      surface_->stop();
    }
    timer_.close();
    if (surfaceWaiter_) {
      executor_.ready(std::exchange(surfaceWaiter_, {}));
    }

    // Otherwise the coroutine parked in Power.watch is never answered -- that call does not return
    // until there has been an event -- and the Work it holds keeps the executor running for ever.
    if (powerTransport_) {
      powerTransport_->stop();
    }
    if (waiter_) {
      executor_.ready(std::exchange(waiter_, {}));
    }
    if (!work_) {
      executor_.stop();
    }
  }
  void close() {
    if (surface_) {
      surface_->close();
      surface_.reset();
    }
    window_.close();
  }
  int result = 0;
  base::Task start() {
    Work held(*this);
    if (!co_await window_.open("Desktop", window::Role::kPanel)) {
      fail("Could not open desktop panel");
      co_return;
    }
    font_ = font::Font::open("NotoSans-Regular");
    if (!font_) {
      fail("Could not open desktop font");
      co_return;
    }
    tree_.update(model_.view());
    tree_.layout(400, 36, 4);
    tree_.key(ui::Key::Tab);
    executor_.spawn(render());
    executor_.spawn(input());
    executor_.spawn(configure());
    executor_.spawn(clock());

    // Here rather than after the first frame, although reaching the power service starts a process
    // and that work would sit better after the desktop is drawn. Everything that opens a service
    // builds an RPC client on the one bootstrap channel, and two of those reading it at once take
    // each other's replies -- so this has to be while nothing else is opening anything. The window
    // above is already open by here, and the power menu cannot be asked for until the bar is drawn.
    executor_.spawn(power());
  }

private:
  void fail(const char *message) {
    base::logError("%s", message);
    result = 1;
    stop();
  }
  void invalidate() {
    tree_.update(model_.view());
    dirty_ = true;
    if (waiter_) {
      executor_.ready(std::exchange(waiter_, {}));
    }
  }
  struct Changed {
    Application &app;
    bool await_ready() const { return app.dirty_ || !app.running_; }
    void await_suspend(std::coroutine_handle<> handle) { app.waiter_ = handle; }
    void await_resume() const {}
  };
  base::Task launch(std::string name) {
    Work held(*this);
    base::rpc::Client registryTransport(executor_, base::bootstrapChannel(),
                                        rpc::ServiceRegistry::kInterfaceId);
    rpc::ServiceRegistry::Client registry(registryTransport);
    registryTransport.start();
    auto open = registry.openRequest();
    open.setName("loader");
    auto opened = co_await open.send();
    registryTransport.stop();
    if (!opened.ok()) {
      status_ = "Loader unavailable";
      invalidate();
      co_return;
    }
    base::Channel channel{base::ChannelRef(opened.handles.service)};
    base::rpc::Client transport(executor_, channel.handle(), rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(transport);
    transport.start();
    auto request = loader.launchRequest();
    request.setName(name.c_str());
    auto arguments = request.initArguments(1);
    arguments.set(0, name.c_str());
    unsigned count = 0;
    while (environment_ && environment_[count]) {
      ++count;
    }
    auto environment = request.initEnvironment(count);
    for (unsigned i = 0; i < count; ++i) {
      environment.set(i, environment_[i]);
    }
    auto launched = co_await request.send();
    transport.stop();
    if (launched.ok()) {
      base::Process child{base::ProcessRef(launched.handles.process)};
      status_.clear();
    } else {
      status_ = "Could not launch " + name;
      base::logError("%s (%ld)", status_.c_str(), static_cast<long>(launched.status()));
    }
    invalidate();
  }
  base::Task input() {
    Work held(*this);
    std::vector<window::Event> events;
    while (running_) {
      if (!co_await window_.input(events)) {
        stop();
        co_return;
      }
      for (const auto &event : events) {
        if (!running_) {
          co_return;
        }
        if (event.kind == window::Input::kKey && event.keyAction == 1 &&
            event.key == static_cast<uint16_t>(::Key::ENTER) && tree_.active() &&
            tree_.focus() == "app" && !model_.name.get().empty()) {
          model_.submit();
        } else if (input_.accept(tree_, event)) {
          status_.clear();
          invalidate();
        }
      }

      // The launcher's field is the one thing on the bar with a cursor of its own. A refusal leaves
      // the cursor as it was, which is nothing to stop for.
      if (auto wanted = tree_.cursor(); wanted != cursor_) {
        cursor_ = wanted;
        (void)co_await window_.setCursor(wanted);
      }
    }
  }
  base::Task configure() {
    Work held(*this);
    while (running_) {
      if (!co_await window_.reconfigured()) {
        stop();
        co_return;
      }
      invalidate();
    }
  }
  base::Task clock() {
    Work held(*this);
    timer_ = base::Timer::create();
    while (running_) {
      timer_.set(kSystemCallTimerRelative, (60 - std::time(nullptr) % 60) * 1000000);
      auto outcome = co_await base::Awaitable(executor_, timer_.handle());
      if (!running_ || outcome != SystemCallError::kSuccess) {
        co_return;
      }
      invalidate();
    }
  }
  // The power service, opened once and kept. Absent on a machine with none, which is a shell with
  // no battery reading and no power button -- the menu still works, because what it asks for is a
  // stop and that is what the service is for.
  base::Async<rpc::Power::Client *> reachPower() {
    if (powerReached_) {
      co_return powerClient_.get();
    }

    powerReached_ = true;

    base::rpc::Client registryTransport(executor_, base::bootstrapChannel(),
                                        rpc::ServiceRegistry::kInterfaceId);
    rpc::ServiceRegistry::Client registry(registryTransport);
    registryTransport.start();

    auto open = registry.openRequest();
    open.setName("power");
    auto opened = co_await open.send();
    registryTransport.stop();

    if (!opened.ok()) {
      base::logError("The power service could not be reached (%ld).",
                     static_cast<long>(opened.status()));
      co_return nullptr;
    }

    powerChannel_ = base::Channel{base::ChannelRef(opened.handles.service)};
    powerTransport_ = std::make_unique<base::rpc::Client>(executor_, powerChannel_.handle(),
                                                          rpc::Power::kInterfaceId);
    powerClient_ = std::make_unique<rpc::Power::Client>(*powerTransport_);
    powerTransport_->start();
    co_return powerClient_.get();
  }

  // Reads the machine's power and redraws the bar. Called once at start and whenever the service
  // says something moved -- what arrives is that it moved and not what it moved to, so this is what
  // a watcher does about being told.
  base::Async<bool> readPower() {
    auto *power = co_await reachPower();
    if (!power) {
      co_return false;
    }

    auto answered = co_await power->statusRequest().send();
    if (!answered.ok()) {
      co_return false;
    }

    auto listed = answered.results().getBatteries();
    model_.battery = false;

    // The first installed one. A machine with two is a machine wanting a reading per battery, and
    // a bar with room for one icon is not where that decision gets made.
    for (auto reading : listed) {
      if (!reading.getInstalled()) {
        continue;
      }

      model_.battery = true;
      model_.reading.percent = reading.getPercent();
      model_.reading.charging = reading.getCharging();
      model_.reading.discharging = reading.getDischarging();
      model_.charging.set(reading.getCharging());
      break;
    }

    co_return true;
  }

  base::Task power() {
    Work held(*this);
    if (co_await readPower()) {
      invalidate();
    }

    auto *power = co_await reachPower();
    uint64_t seen = 0;
    while (running_ && power) {
      auto request = power->watchRequest();
      request.setSeen(seen);

      auto answered = co_await request.send();
      if (!running_) {
        co_return;
      }

      if (!answered.ok()) {
        base::logError("Watching the machine's power stopped with %ld.",
                       static_cast<long>(answered.status()));
        co_return;
      }

      seen = answered.results().getCount();
      switch (answered.results().getEvent()) {
      case ::Power::Event::BATTERY_CHANGED:
        if (co_await readPower()) {
          invalidate();
        }
        break;

      case ::Power::Event::POWER_BUTTON:
        // A question rather than an instruction. Somebody may have leant on it, and a machine that
        // stopped because of that is a machine that lost whatever was open.
        executor_.spawn(openSurface(true));
        break;

      default:
        break;
      }
    }
  }

  base::Task stopMachine(bool restarting) {
    Work held(*this);
    closeSurface();

    auto *power = co_await reachPower();
    if (!power) {
      status_ = "No power service";
      invalidate();
      co_return;
    }

    // Answers only when it did not work, so the code after this is the failure path and nothing
    // else. See services/power.md.
    long error = 0;
    if (restarting) {
      auto request = power->restartRequest();
      request.setReason("asked for from the desktop");
      error = static_cast<long>((co_await request.send()).status());
    } else {
      auto request = power->shutdownRequest();
      request.setReason("asked for from the desktop");
      error = static_cast<long>((co_await request.send()).status());
    }

    base::logError("The machine will not %s (%ld).", restarting ? "restart" : "stop", error);
    status_ = restarting ? "Could not restart" : "Could not shut down";
    invalidate();
  }

  // Opens the power menu, or the dialog the power button raises. One surface at a time: the second
  // request replaces what is showing rather than stacking on it.
  base::Task openSurface(bool dialog) {
    Work held(*this);
    closeSurface();
    if (!running_) {
      co_return;
    }

    auto width = dialog ? Model::kDialogWidth : Model::kMenuWidth;
    auto height = dialog ? Model::kDialogHeight : Model::kMenuHeight;

    surface_ = std::make_unique<window::Window>(executor_);
    if (!co_await surface_->open(dialog ? "Power" : "Power menu", window::Role::kOverlay)) {
      surface_.reset();
      status_ = "Could not open the power menu";
      invalidate();
      co_return;
    }

    // Under the icon that opened it, right-aligned to it, or centred for the dialog. The compositor
    // holds whatever is asked for inside the screen, so neither has to know how large that is.
    int32_t x = 0;
    int32_t y = 0;
    if (dialog) {
      x = static_cast<int32_t>(barWidth_ > width ? (barWidth_ - width) / 2 : 0);
      y = static_cast<int32_t>(kBarHeight + kDialogDrop);
    } else if (const auto *node = tree_.find("power")) {
      x = static_cast<int32_t>(node->bounds.x + node->bounds.width - width);
      y = static_cast<int32_t>(kBarHeight);
    }

    if (!co_await surface_->setGeometry(x, y, static_cast<uint32_t>(width),
                                        static_cast<uint32_t>(height))) {
      closeSurface();
      co_return;
    }

    surfaceDialog_ = dialog;
    surfaceTree_.update(dialog ? model_.dialogView() : model_.menuView());
    surfaceDirty_ = true;
    executor_.spawn(surfaceRender());
    executor_.spawn(surfaceInputLoop());
  }

  void closeSurface() {
    if (!surface_) {
      return;
    }

    surface_->stop();
    if (surfaceWaiter_) {
      executor_.ready(std::exchange(surfaceWaiter_, {}));
    }
  }

  void invalidateSurface() {
    surfaceTree_.update(surfaceDialog_ ? model_.dialogView() : model_.menuView());
    surfaceDirty_ = true;
    if (surfaceWaiter_) {
      executor_.ready(std::exchange(surfaceWaiter_, {}));
    }
  }

  struct SurfaceChanged {
    Application &app;
    bool await_ready() const { return app.surfaceDirty_ || !app.surface_ || !app.running_; }
    void await_suspend(std::coroutine_handle<> handle) { app.surfaceWaiter_ = handle; }
    void await_resume() const {}
  };

  base::Task surfaceInputLoop() {
    Work held(*this);
    auto *surface = surface_.get();
    std::vector<window::Event> events;
    while (running_ && (surface_.get() == surface)) {
      if (!co_await surface->input(events)) {
        break;
      }

      for (const auto &event : events) {
        // Losing the focus is what dismisses a menu. A press elsewhere makes that window the one
        // being typed at, which is the compositor's decision and reaches here as this.
        if (event.kind == window::Input::kUnfocused || event.kind == window::Input::kClose) {
          closeSurface();
          co_return;
        }

        if (surfaceInput_.accept(surfaceTree_, event)) {
          invalidateSurface();
        }
      }
    }

    if (surface_.get() == surface) {
      closeSurface();
    }
  }

  base::Task surfaceRender() {
    Work held(*this);
    auto *surface = surface_.get();
    while (running_ && (surface_.get() == surface)) {
      co_await SurfaceChanged{*this};
      if (!running_ || (surface_.get() != surface)) {
        break;
      }

      auto frame = co_await surface->acquire();
      if (!running_ || (surface_.get() != surface) || !frame.valid()) {
        break;
      }

      auto configuration = frame.configuration();
      if (!sizeText(configuration.scale)) {
        break;
      }

      surfaceDirty_ = false;
      auto view = frame.surface();
      {
        auto raster = drawing::wrapRaster({view.pixels, view.width, view.height, view.stride});
        if (!raster) {
          break;
        }

        auto &canvas = *raster->getCanvas();

        // Its own edge, because an overlay wears no compositor frame. Without it a menu is a patch
        // of the same colour as the panel with nothing saying where it ends.
        canvas.clear(drawing::opaque(ui::theme::face));
        surfaceTree_.layout(configuration.width, configuration.height, 8);
        if (!ui::paint(canvas, surfaceTree_, *text_, pictures_, scale_ / 120.0f)) {
          break;
        }

        SkPaint outline;
        outline.setColor(drawing::opaque(ui::theme::outline));
        outline.setStyle(SkPaint::kStroke_Style);
        canvas.drawRect(
            SkRect::MakeWH(static_cast<float>(view.width), static_cast<float>(view.height)),
            outline);
      }

      window::Rectangle damage{0, 0, view.width, view.height};
      auto outcome = co_await surface->commit(std::move(frame), &damage, 1);
      if (!running_ || (surface_.get() != surface)) {
        break;
      }

      if (outcome == window::CommitResult::kReconfigured) {
        invalidateSurface();
        continue;
      }

      if (outcome != window::CommitResult::kPresented) {
        break;
      }

      if (smoke_) {
        // Both surfaces have drawn, which is the whole of what a smoke run is for.
        base::logInfo("The power menu is drawn.");
        stop();
      }
    }

    // The last of the two loops puts it away. Both hold the pointer they started with, so a surface
    // that was replaced while one of them was waiting is not the one either of them closes.
    if (surface_.get() == surface) {
      surface_->close();
      surface_.reset();
    }
  }

  // The face and the glyph cache both windows draw with, made at the scale the compositor gave.
  bool sizeText(uint32_t scale) {
    if (text_ && (scale_ == scale)) {
      return true;
    }

    text_.reset();
    face_ = font_->at(window::pixelsFor(14, scale));
    if (!face_) {
      fail("Could not size desktop font");
      return false;
    }

    text_ = std::make_unique<drawing::Text>(*face_);
    scale_ = scale;
    return true;
  }

  base::Task render() {
    Work held(*this);
    while (running_) {
      co_await Changed{*this};
      if (!running_) {
        break;
      }
      auto frame = co_await window_.acquire();
      if (!running_) {
        break;
      }
      if (!frame.valid()) {
        fail("Could not acquire desktop frame");
        break;
      }
      auto configuration = frame.configuration();
      if (!sizeText(configuration.scale)) {
        break;
      }
      barWidth_ = configuration.width;
      dirty_ = false;
      auto surface = frame.surface();
      {
        auto raster =
            drawing::wrapRaster({surface.pixels, surface.width, surface.height, surface.stride});
        if (!raster) {
          fail("Could not paint desktop");
          break;
        }
        auto &canvas = *raster->getCanvas();
        float scale = scale_ / 120.0f;
        auto label = [&](std::string_view value, int x, int y) {
          text_->draw(canvas, value, x * scale, y * scale, drawing::opaque(0x182535));
        };
        // The whole width, because the bar is one row now: the launcher on the left, a spacer,
        // then the clock and the icons against the right edge. Nothing here is placed by hand any
        // more, which is what gives the icons hit testing.
        tree_.layout(configuration.width, configuration.height, 4);
        if (!ui::paint(canvas, tree_, *text_, pictures_, scale)) {
          fail("Could not paint the bar");
          break;
        }
        if (!status_.empty() && configuration.width > 500) {
          label(status_, 410, 24);
        }
      }
      window::Rectangle damage{0, 0, surface.width, surface.height};
      auto outcome = co_await window_.commit(std::move(frame), &damage, 1);
      if (!running_) {
        break;
      }
      if (outcome == window::CommitResult::kReconfigured) {
        invalidate();
        continue;
      }
      if (outcome != window::CommitResult::kPresented) {
        fail("Could not present desktop");
        break;
      }
      if (!presented_) {
        presented_ = true;
        base::logInfo("Desktop shell is ready.");

        // A smoke run goes on to open the power menu and stops once that has drawn, so that what it
        // proves is the whole of what the bar can do: the panel, the overlay under the icon that
        // opens it, and both of them painted. Stopping at the bar would leave the overlay path with
        // nothing exercising it. See apps/shell/README.md.
        if (smoke_) {
          executor_.spawn(openSurface(false));
          continue;
        }
      }
    }
  }
  // How tall the panel is, and how far below it the power-button dialog sits. The first is the
  // compositor's reservation; see apps/shell/README.md.
  static constexpr float kBarHeight = 36;
  static constexpr float kDialogDrop = 48;

  base::Executor &executor_;
  window::Window window_;
  char **environment_;
  bool smoke_, running_ = true, dirty_ = true, presented_ = false;
  unsigned work_ = 0;
  uint32_t barWidth_ = 0;
  std::coroutine_handle<> waiter_;
  base::Timer timer_;

  // The menu or the dialog, when one is showing. One at a time, and both are overlays: a surface
  // above the tiled windows that takes room from nothing. See services/windows.md.
  std::unique_ptr<window::Window> surface_;
  ui::Tree surfaceTree_;
  ui::Input surfaceInput_;
  std::coroutine_handle<> surfaceWaiter_;
  bool surfaceDialog_ = false;
  bool surfaceDirty_ = true;

  bool powerReached_ = false;
  base::Channel powerChannel_;
  std::unique_ptr<base::rpc::Client> powerTransport_;
  std::unique_ptr<rpc::Power::Client> powerClient_;
  std::unique_ptr<font::Font> font_;
  std::unique_ptr<font::Face> face_;
  std::unique_ptr<drawing::Text> text_;
  ui::Pictures pictures_ = ui::Pictures::installed();
  uint32_t scale_ = 0;
  Model model_;
  ui::Tree tree_;
  ui::Input input_;
  std::string_view cursor_;
  std::string status_;
};
} // namespace desktop::shell
int main(int argc, char **argv, char **envp) {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  desktop::shell::Application app(executor, envp,
                                  argc == 2 && std::string_view(argv[1]) == "--smoke");
  executor.spawn(app.start());
  executor.run();
  app.close();
  return app.result;
}
