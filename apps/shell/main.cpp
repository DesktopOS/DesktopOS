#include "model.h"
#include <algorithm>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <cstdio>
#include <ctime>
#include <device.rpc.h>
#include <display.rpc.h>
#include <display/brightness.h>
#include <drawing/raster.h>
#include <drawing/skia.h>
#include <loader.rpc.h>
#include <optional>
#include <power.capnp.h>
#include <power.rpc.h>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <ui/input.h>
#include <ui/paint.h>
#include <utility>
#include <window/window.h>

namespace desktop::shell {

// What an overlay below the bar holds.
enum class Surface { Menu, Dialog, Brightness };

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
    model_.menu = [this] { executor_.spawn(openSurface(Surface::Menu)); };
    model_.brightnessMenu = [this] { executor_.spawn(openSurface(Surface::Brightness)); };
    model_.brightened = [this] { brightened(); };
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
    if (displayTransport_) {
      displayTransport_->stop();
    }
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
    if (!fonts_.open(appearance_.current())) {
      fail("Could not open desktop font");
      co_return;
    }
    appearance_.follow(executor_, [this] { restyle(); });
    followBrightness();
    tree_.update(model_.view());
    tree_.layout(400, kBarHeight - kRule, kBarPadding);
    tree_.key(ui::Key::Tab);
    executor_.spawn(render());
    executor_.spawn(input());
    executor_.spawn(configure());
    executor_.spawn(clock());

    // Opened here rather than after the first frame, although starting the power service would be
    // better deferred until the desktop is drawn. Every service open builds an RPC client on the
    // single bootstrap channel, and two reading it at once take each other's replies, so this must
    // happen while nothing else is opening anything. The window above is already open, and the
    // power menu cannot be requested until the bar is drawn.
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
        if (event.kind == window::Input::kClose) {
          stop();
          co_return;
        }
        if (input_.accept(tree_, event)) {
          status_.clear();
          invalidate();
        }
      }

      // The launcher's field is the only element on the bar with its own cursor. A refusal leaves
      // the cursor unchanged, which is harmless.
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
  // The power service, opened once and kept. Absent on a machine without one, meaning no battery
  // reading or power button; the menu still works, since it only requests a shutdown, which is what
  // the service provides.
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
      base::logError("Could not reach the power service (%ld).",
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

  // Reads the power state and redraws the bar. Called at startup and whenever the service reports a
  // change; the notification says only that something changed, so this rereads everything.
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
    model_.mains = answered.results().getAcOnline();

    // The first installed battery. A machine with two would want a reading per battery, and a bar
    // with room for one icon is not the place to decide how.
    for (auto reading : listed) {
      if (!reading.getInstalled()) {
        continue;
      }

      model_.battery = true;
      model_.reading.percent = reading.getPercent();
      model_.reading.charging = reading.getCharging();
      model_.reading.discharging = reading.getDischarging();
      break;
    }

    co_return true;
  }

  base::Task power() {
    Work held(*this);
    if (co_await readPower()) {
      invalidate();
    }

    // After the power service, since opening one after the other is what keeps the two from
    // sharing the bootstrap channel at once; see start().
    if (co_await reachBacklight()) {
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
        base::logError("Watching the power state failed with %ld.",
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
        // A prompt rather than an action: the button may have been pressed accidentally, and
        // stopping would lose whatever was open.
        executor_.spawn(openSurface(Surface::Dialog));
        break;

      default:
        break;
      }
    }
  }

  // The display, opened once to ask whether it has a backlight, and kept to preview the slider on.
  // False on a display without one, as on QEMU, which keeps the icon off the bar.
  base::Async<bool> reachBacklight() {
    base::rpc::Client registryTransport(executor_, base::bootstrapChannel(),
                                        rpc::ServiceRegistry::kInterfaceId);
    rpc::ServiceRegistry::Client registry(registryTransport);
    registryTransport.start();
    auto open = registry.openRequest();
    open.setName("devices");
    auto opened = co_await open.send();
    registryTransport.stop();
    if (!opened.ok()) {
      co_return false;
    }

    base::Channel devicesChannel{base::ChannelRef(opened.handles.service)};
    base::rpc::Client devicesTransport(executor_, devicesChannel.handle(),
                                       rpc::DeviceRegistry::kInterfaceId);
    rpc::DeviceRegistry::Client devices(devicesTransport);
    devicesTransport.start();
    auto request = devices.openRequest();
    request.setName("display/0");
    auto device = co_await request.send();
    devicesTransport.stop();
    if (!device.ok()) {
      co_return false;
    }

    displayChannel_ = base::Channel{base::ChannelRef(device.handles.device)};
    displayTransport_ = std::make_unique<base::rpc::Client>(executor_, displayChannel_.handle(),
                                                            rpc::Display::kInterfaceId);
    displayClient_ = std::make_unique<rpc::Display::Client>(*displayTransport_);
    displayTransport_->start();
    auto answered = co_await displayClient_->brightnessRequest().send();
    if (!running_ || !answered.ok()) {
      co_return false;
    }

    // The setting is what the slider shows; without it, the level the display reports.
    model_.backlight = true;
    if (!displaySettings_) {
      model_.brightness.set(std::round(answered.results().getLevel() * 100.0f / 0xffff));
    }
    co_return true;
  }

  // system.display, whose brightness the slider shows and saves, followed so the brightness keys,
  // which the compositor turns into saved changes, move the slider too.
  void followBrightness() {
    settings::Diagnostic error;
    displaySettings_ = settings::domain::open({}, "system.display", error);
    if (!displaySettings_) {
      base::logError("Could not read the display settings (%s); the brightness slider cannot save.",
                     error.format().c_str());
      return;
    }
    auto shown = [this](const settings::Value *percent) {
      model_.brightness.set(
          static_cast<float>((percent && percent->isNumber()) ? percent->asNumber() : 100.0));
    };
    shown(displaySettings_->get("brightness"));
    displaySettings_->subscribe(
        "brightness",
        [this, shown](std::string_view, const settings::Value *, const settings::Value *after) {
          shown(after);
          if (surface_ && (surfaceKind_ == Surface::Brightness)) {
            invalidateSurface();
          }
        });
    displayWatcher_ = std::make_unique<settings::Watcher>(
        executor_, *displaySettings_, settings::Roots{}, "system.display",
        [](const settings::Diagnostic &failed) {
          base::logError("The display settings were not reread: %s.", failed.format().c_str());
        });
  }

  // The slider moved. The display shows it at once; the setting, which the compositor applies and
  // which outlives the shell, is saved once the slider has been still for half a second, so a drag
  // writes the file once.
  void brightened() {
    auto percent = model_.brightness.get();
    previewing_ = display::brightnessLevel(percent);
    if (!previewSending_ && displayClient_) {
      previewSending_ = true;
      executor_.spawn(preview());
    }

    if (!displaySettings_) {
      return;
    }
    settings::Diagnostic error;
    if (!displaySettings_->set("brightness", settings::Value(static_cast<double>(percent)),
                               error)) {
      base::logError("The brightness could not be changed: %s.", error.format().c_str());
      return;
    }
    if (!saveTimer_.valid()) {
      saveTimer_ = base::Timer::create();
    }
    // Arming again moves the deadline a waiting save is bound to.
    saveTimer_.set(kSystemCallTimerRelative, kSaveDelay);
    if (!saving_) {
      saving_ = true;
      executor_.spawn(saveBrightness());
    }
  }

  // Sends the latest level until none is waiting, one call at a time.
  base::Task preview() {
    Work held(*this);
    while (running_ && previewing_) {
      auto request = displayClient_->setBrightnessRequest();
      request.setLevel(*previewing_);
      previewing_.reset();
      auto answered = co_await request.send();
      if (!answered.ok()) {
        base::logError("Setting the brightness failed with %ld.",
                       static_cast<long>(answered.status()));
        break;
      }
    }
    previewSending_ = false;
  }

  base::Task saveBrightness() {
    Work held(*this);
    auto outcome = co_await base::Awaitable(executor_, saveTimer_.handle());
    saving_ = false;
    if (outcome != SystemCallError::kSuccess) {
      co_return;
    }
    settings::Diagnostic error;
    if (!displaySettings_->save(error)) {
      base::logError("The brightness could not be saved: %s.", error.format().c_str());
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

    // Returns only on failure, so the code after this is the failure path. See services/power.md.
    long error = 0;
    if (restarting) {
      auto request = power->restartRequest();
      request.setReason("requested from the desktop");
      error = static_cast<long>((co_await request.send()).status());
    } else {
      auto request = power->shutdownRequest();
      request.setReason("requested from the desktop");
      error = static_cast<long>((co_await request.send()).status());
    }

    if (!running_) {
      co_return;
    }
    base::logError("%s failed (%ld).", restarting ? "Restart" : "Shutdown", error);
    status_ = restarting ? "Could not restart" : "Could not shut down";
    invalidate();
  }

  // Opens the power menu, the dialog the power button raises, or the brightness slider. One surface
  // at a time: a second request replaces what is showing rather than stacking.
  base::Task openSurface(Surface kind) {
    Work held(*this);
    closeSurface();
    if (!running_) {
      co_return;
    }

    float width = Model::kMenuWidth;
    float height = Model::kMenuHeight;
    const char *title = "Power menu";
    if (kind == Surface::Dialog) {
      width = Model::kDialogWidth;
      height = Model::kDialogHeight;
      title = "Power";
    } else if (kind == Surface::Brightness) {
      width = Model::kBrightnessWidth;
      height = Model::kBrightnessHeight;
      title = "Brightness";
    }

    surface_ = std::make_unique<window::Window>(executor_);
    if (!co_await surface_->open(title, window::Role::kOverlay)) {
      surface_.reset();
      status_ = std::string("Could not open the ") +
                (kind == Surface::Brightness ? "brightness control" : "power menu");
      invalidate();
      co_return;
    }

    // The power menu below its icon and right-aligned to it, the brightness slider below its icon
    // and centred on it, and the dialog centred. The compositor clamps the requested rectangle to
    // the screen, so none needs the screen size.
    int32_t x = 0;
    int32_t y = static_cast<int32_t>(kBarHeight);
    if (kind == Surface::Dialog) {
      x = static_cast<int32_t>(barWidth_ > width ? (barWidth_ - width) / 2 : 0);
      y = static_cast<int32_t>(kBarHeight + kDialogDrop);
    } else if (const auto *node = tree_.find(kind == Surface::Menu ? "power" : "brightness")) {
      x = static_cast<int32_t>(kind == Surface::Menu
                                   ? node->bounds.x + node->bounds.width - width
                                   : std::round(node->bounds.x + (node->bounds.width - width) / 2));
    }

    if (!co_await surface_->setGeometry(x, y, static_cast<uint32_t>(width),
                                        static_cast<uint32_t>(height))) {
      closeSurface();
      co_return;
    }

    surfaceKind_ = kind;
    surfaceTree_.update(surfaceView());

    // The slider takes the keys at once, so the arrows move it without a click first.
    if (kind == Surface::Brightness) {
      surfaceTree_.key(ui::Key::Tab);
    }
    surfaceDirty_ = true;
    executor_.spawn(surfaceRender());
    executor_.spawn(surfaceInputLoop());
  }

  // A saved change to the appearance: a new family reopens the font, a new size resizes the face at
  // the next frame, and both windows redraw in the new colors. A family that will not open keeps
  // the old one.
  void restyle() {
    fonts_.restyle(appearance_.current());
    invalidate();
    if (surface_) {
      invalidateSurface();
    }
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

  ui::Element surfaceView() {
    switch (surfaceKind_) {
    case Surface::Dialog:
      return model_.dialogView();
    case Surface::Brightness:
      return model_.brightnessView();
    case Surface::Menu:
      break;
    }
    return model_.menuView();
  }

  void invalidateSurface() {
    surfaceTree_.update(surfaceView());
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
        // Losing focus dismisses a menu. A press elsewhere focuses that window, which the
        // compositor decides and reports here.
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
      auto *faces = sizeText(configuration.scale);
      if (!faces) {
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

        // The overlay draws its own edge, since overlays have no compositor frame; otherwise a menu
        // would be an unbounded patch of the panel's color.
        const auto &colors = appearance_.current().colors;
        canvas.clear(drawing::opaque(colors.face));
        surfaceTree_.layout(configuration.width, configuration.height, Model::kPadding);
        if (!ui::paint(canvas, surfaceTree_, *faces, pictures_, colors)) {
          break;
        }

        SkPaint outline;
        outline.setColor(drawing::opaque(colors.shadow));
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
        // Both surfaces have drawn, which is all a smoke run checks.
        base::logInfo("The power menu is drawn.");
        stop();
      }
    }

    // The second loop to finish releases the surface. Each holds the pointer it started with, so a
    // surface replaced while one waited is not closed by either.
    if (surface_.get() == surface) {
      surface_->close();
      surface_.reset();
    }
  }

  // The faces both windows draw with, at the compositor's scale and the appearance's size. Owned by
  // fonts_, which restyle() makes size them again; so a frame asks for them each time it draws.
  ui::Faces *sizeText(uint32_t scale) {
    auto *faces = fonts_.at(scale);
    if (!faces) {
      fail("Could not size desktop font");
      return nullptr;
    }

    // Buttons are as wide as their labels, measured with the faces both windows draw with.
    auto measure = [this](std::string_view value) {
      auto *current = fonts_.current();
      return current ? current->measure(value) : 0.0f;
    };
    tree_.measure(measure);
    surfaceTree_.measure(measure);
    model_.measure = measure;
    return faces;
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
      auto *faces = sizeText(configuration.scale);
      if (!faces) {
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
        float scale = faces->scale() / 120.0f;
        const auto &colors = appearance_.current().colors;
        auto label = [&](std::string_view value, int x, int y) {
          faces->text().draw(canvas, value, x * scale, y * scale, drawing::opaque(colors.text));
        };
        // The whole width, since the bar is one row: the launcher on the left, a spacer, then the
        // clock and icons at the right edge. Nothing is positioned manually, which gives the icons
        // hit testing. The row is the panel less its rule, so its 22-unit controls have 3 above
        // and below.
        auto rule = static_cast<float>(configuration.height) - kRule;
        tree_.layout(configuration.width, rule, kBarPadding);
        if (!ui::paint(canvas, tree_, *faces, pictures_, colors)) {
          fail("Could not paint the bar");
          break;
        }
        SkPaint edge;
        edge.setColor(drawing::opaque(colors.shadow));
        canvas.drawRect(
            SkRect::MakeXYWH(0, rule * scale, configuration.width * scale, kRule * scale), edge);
        if (!status_.empty() && configuration.width > 500) {
          label(status_, 320, 19);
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

        // A smoke run then opens the power menu and stops once it has drawn, so it covers
        // everything the bar does: the panel, the overlay under the icon that opens it, and both
        // painted. Stopping at the bar would leave the overlay path untested. See
        // apps/shell/README.md.
        if (smoke_) {
          executor_.spawn(openSurface(Surface::Menu));
          continue;
        }
      }
    }
  }
  // The panel height, and how far below it the power-button dialog sits. The first is the
  // compositor's reservation; see apps/shell/README.md. The panel is 22-unit controls with 3 above
  // and below, then a one-unit rule along its bottom edge.
  static constexpr float kBarHeight = 29;
  static constexpr float kRule = 1;
  static constexpr float kBarPadding = 3;
  static constexpr float kDialogDrop = 48;

  // How long the slider must be still before its brightness is saved, in microseconds.
  static constexpr uint64_t kSaveDelay = 500000;

  base::Executor &executor_;
  window::Window window_;
  char **environment_;
  bool smoke_, running_ = true, dirty_ = true, presented_ = false;
  unsigned work_ = 0;
  uint32_t barWidth_ = 0;
  std::coroutine_handle<> waiter_;
  base::Timer timer_;

  // The menu or dialog, when one is showing. One at a time, both overlays: surfaces above the tiled
  // windows that take no space. See services/windows.md.
  std::unique_ptr<window::Window> surface_;
  ui::Tree surfaceTree_;
  ui::Input surfaceInput_;
  std::coroutine_handle<> surfaceWaiter_;
  Surface surfaceKind_ = Surface::Menu;
  bool surfaceDirty_ = true;

  bool powerReached_ = false;
  base::Channel powerChannel_;
  std::unique_ptr<base::rpc::Client> powerTransport_;
  std::unique_ptr<rpc::Power::Client> powerClient_;
  // The display and its brightness: the connection the slider previews through, and the settings
  // it saves to. The watcher is declared after the store so it is destroyed first.
  base::Channel displayChannel_;
  std::unique_ptr<base::rpc::Client> displayTransport_;
  std::unique_ptr<rpc::Display::Client> displayClient_;
  std::optional<uint16_t> previewing_;
  bool previewSending_ = false;
  std::unique_ptr<settings::Store> displaySettings_;
  std::unique_ptr<settings::Watcher> displayWatcher_;
  base::Timer saveTimer_;
  bool saving_ = false;

  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();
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
