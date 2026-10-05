#include "model.h"
#include <algorithm>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <cstdio>
#include <ctime>
#include <drawing/raster.h>
#include <drawing/skia.h>
#include <loader.rpc.h>
#include <optional>
#include <playback.rpc.h>
#include <power.capnp.h>
#include <power.rpc.h>
#include <service_registry.rpc.h>
#include <string>
#include <ui/input.h>
#include <ui/paint.h>
#include <ui/popup.h>
#include <utility>
#include <vector>
#include <window.rpc.h>
#include <window/window.h>

namespace desktop::shell {

// What a surface the bar opens holds: the power menu, the power button's dialog, the brightness and
// volume sliders, the workspace menu, or its rename dialog.
enum class Surface { Menu, Dialog, Brightness, Volume, Workspaces, Rename };

class Application {
  struct Work {
    Application &app;
    Work(Application &app) : app(app) { ++app.work_; }
    ~Work() {
      if (--app.work_ == 0 && !app.running_) {
        app.stopIfIdle();
      }
    }
  };

public:
  Application(base::Executor &executor, char **environment, bool smoke)
      : executor_(executor), window_(executor), environment_(environment), smoke_(smoke),
        popup_(
            executor, window_, tree_,
            [this](SkCanvas &canvas, const ui::Tree &view, const window::Configuration &config) {
              return paintPopup(canvas, view, config);
            },
            [this] { invalidate(); }, [this] { stopIfIdle(); },
            [this](std::string_view text) { return measurePopup(text); }) {
    model_.launch = [this](std::string name) {
      status_.clear();
      invalidate();
      executor_.spawn(launch(std::move(name)));
    };
    model_.menu = [this] { executor_.spawn(openSurface(Surface::Menu)); };
    model_.brightnessMenu = [this] { executor_.spawn(openSurface(Surface::Brightness)); };
    model_.brightened = [this] { brightened(); };
    model_.volumeMenu = [this] { executor_.spawn(openSurface(Surface::Volume)); };
    model_.volumeChanged = [this] { volumeChanged(); };
    model_.dismiss = [this] { closeSurface(); };
    model_.shutdown = [this] { executor_.spawn(stopMachine(false)); };
    model_.restart = [this] { executor_.spawn(stopMachine(true)); };
    model_.workspaceMenu = [this] { executor_.spawn(openSurface(Surface::Workspaces)); };
    model_.showWorkspace = [this](uint32_t identifier) {
      closeSurface();
      executor_.spawn(changeWorkspace(Change::kShow, identifier));
    };
    model_.newWorkspace = [this] {
      closeSurface();
      executor_.spawn(changeWorkspace(Change::kCreate, 0));
    };
    model_.deleteWorkspace = [this] {
      closeSurface();
      executor_.spawn(changeWorkspace(Change::kDelete, model_.shownWorkspace));
    };
    model_.resetWorkspace = [this] {
      closeSurface();
      executor_.spawn(changeWorkspace(Change::kReset, model_.shownWorkspace));
    };
    model_.renameWorkspace = [this] {
      model_.draft.set(model_.shownName());
      executor_.spawn(openSurface(Surface::Rename));
    };
    model_.renamed = [this] {
      closeSurface();
      if (!model_.draft.get().empty()) {
        executor_.spawn(changeWorkspace(Change::kRename, model_.shownWorkspace));
      }
    };
  }
  void stop() {
    running_ = false;
    model_.lifetime.cancel();
    popup_.stop();
    if (surfacePopup_) {
      surfacePopup_->stop();
    }
    if (tooltip_) {
      tooltip_->stop();
    }
    window_.stop();
    if (surfaceTimer_) {
      surfaceTimer_->close();
    }
    if (surface_) {
      surface_->stop();
    }
    timer_.close();
    // These service watches wait for a change.
    if (compositorTransport_) {
      compositorTransport_->stop();
    }
    if (audioTransport_) {
      audioTransport_->stop();
    }
    if (surfaceWaiter_) {
      executor_.ready(std::exchange(surfaceWaiter_, {}));
    }
    releasedSurface();

    // Otherwise the coroutine parked in Power.watch is never answered -- that call does not return
    // until there has been an event -- and the Work it holds keeps the executor running for ever.
    if (powerTransport_) {
      powerTransport_->stop();
    }
    if (waiter_) {
      executor_.ready(std::exchange(waiter_, {}));
    }
    stopIfIdle();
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
    tree_.update(model_.view());
    tree_.layout(400, kBarHeight - kRule, kBarPadding);
    tree_.key(ui::Key::Tab);
    tooltip_ = std::make_unique<ui::TooltipPopup>(
        executor_, window_, tree_,
        [this](std::string_view text) {
          auto *faces = fonts_.at(window_.configuration().scale);
          return faces ? ui::tooltipSize(text, *faces) : ui::Rect{};
        },
        [this](SkCanvas &canvas, std::string_view text, const window::Configuration &config) {
          auto *faces = fonts_.at(config.scale);
          if (!faces) {
            return false;
          }
          ui::paintTooltip(canvas, text, {0, 0, float(config.width), float(config.height)}, *faces,
                           appearance_.current().colors);
          return faces->text().valid();
        },
        [this] { stopIfIdle(); });
    executor_.spawn(render());
    executor_.spawn(input());
    executor_.spawn(configure());
    executor_.spawn(clock());
    executor_.spawn(power());
    executor_.spawn(followVolume());
  }

private:
  float measurePopup(std::string_view text) {
    auto *faces = fonts_.at(window_.configuration().scale);
    return faces ? faces->measure(text) : float(text.size()) * 8;
  }
  bool paintPopup(SkCanvas &canvas, const ui::Tree &view, const window::Configuration &config) {
    auto *faces = fonts_.at(config.scale);
    return faces &&
           (view.root().element.role == ui::Role::Menu
                ? ui::paint(canvas, view, *faces, pictures_, appearance_.current().colors)
                : ui::paintDropDown(canvas, view, *faces, pictures_, appearance_.current().colors));
  }
  void stopIfIdle() {
    if (!running_ && !work_ && (!tooltip_ || tooltip_->idle()) && popup_.idle()) {
      executor_.stop();
    }
  }
  void fail(const char *message) {
    base::logError("%s", message);
    result = 1;
    stop();
  }
  void invalidate() {
    tree_.update(model_.view());
    popup_.refresh();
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
    auto opened = co_await base::openService(executor_, "loader");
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
        auto clockHover = tooltip_->target() == "clock";
        tooltip_->accept(event);
        if (surface_ || !popup_.idle()) {
          tooltip_->dismiss();
        }
        if (!clockHover && tooltip_->target() == "clock" && timer_.handle().isValid()) {
          timer_.set(kSystemCallTimerRelative, 1000000);
          invalidate();
        }
        bool changed = popup_.accept(event);
        if (popup_.clipboardPending()) {
          changed = co_await popup_.clipboard() || changed;
          if (!running_) {
            co_return;
          }
        }
        if (changed) {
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
      auto seconds = tooltip_->target() == "clock" ? 1 : 60 - std::time(nullptr) % 60;
      timer_.set(kSystemCallTimerRelative, seconds * 1000000);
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

    auto opened = co_await base::openService(executor_, "power");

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
    model_.acPresent = answered.results().getAcPresent();

    // The first installed battery. A machine with two would want a reading per battery, and a bar
    // with room for one icon is not the place to decide how.
    for (auto reading : listed) {
      if (!reading.getInstalled()) {
        continue;
      }

      model_.battery = true;
      model_.reading = {};
      model_.reading.path = reading.getPath().cStr();
      model_.reading.model = reading.getModel().cStr();
      model_.reading.serial = reading.getSerial().cStr();
      model_.reading.installed = true;
      model_.reading.remaining = reading.getRemaining();
      model_.reading.lastFull = reading.getLastFull();
      model_.reading.designCapacity = reading.getDesignCapacity();
      model_.reading.milliwattHours = reading.getMilliwattHours();
      model_.reading.rate = reading.getRate();
      model_.reading.seconds = reading.getSeconds();
      model_.reading.voltage = reading.getVoltage();
      model_.reading.critical = reading.getCritical();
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

    if (co_await reachCompositor()) {
      executor_.spawn(followBrightness());
      executor_.spawn(followWorkspaces());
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

  // The compositor, which owns the brightness, opened once. The window library keeps its own
  // connection to itself.
  base::Async<bool> reachCompositor() {
    auto opened = co_await base::openService(executor_, "windows");
    if (!opened.ok()) {
      base::logError("Could not reach the compositor for the brightness (%ld).",
                     static_cast<long>(opened.status()));
      co_return false;
    }

    compositorChannel_ = base::Channel{base::ChannelRef(opened.handles.service)};
    compositorTransport_ = std::make_unique<base::rpc::Client>(
        executor_, compositorChannel_.handle(), rpc::Compositor::kInterfaceId);
    compositorClient_ = std::make_unique<rpc::Compositor::Client>(*compositorTransport_);
    compositorTransport_->start();
    co_return true;
  }

  // Follows the compositor's brightness, which puts the icon on the bar and moves the slider when
  // a brightness key or the Settings app changes it. Ends on a display without a backlight, as on
  // QEMU, which keeps the icon off the bar.
  base::Task followBrightness() {
    Work held(*this);
    uint32_t generation = 0;
    while (running_) {
      auto request = compositorClient_->brightnessRequest();
      request.setSince(generation);
      auto answered = co_await request.send();
      if (!running_) {
        co_return;
      }
      if (!answered.ok()) {
        if (answered.status() != SystemCallError::kNoCall) {
          base::logError("Following the brightness failed with %ld.",
                         static_cast<long>(answered.status()));
        }
        if (std::exchange(model_.backlight, false)) {
          invalidate();
        }
        co_return;
      }
      generation = answered.results().getGeneration();

      // While the slider's own moves are being sent, the compositor is answering ones the slider
      // has already passed. A change it makes after the last of them is answered after that one's
      // reply, when sending has stopped, so it is not lost.
      if (sendingBrightness_) {
        continue;
      }
      model_.brightness.set(static_cast<float>(answered.results().getPercent()));
      model_.backlight = true;
      invalidate();
      if (surface_ && (surfaceKind_ == Surface::Brightness)) {
        invalidateSurface();
      }
    }
  }

  // The slider moved. The compositor shows it at once and saves it.
  void brightened() {
    if (!compositorClient_) {
      return;
    }
    invalidate();
    unsentBrightness_ = model_.brightness.get();
    if (!sendingBrightness_) {
      sendingBrightness_ = true;
      executor_.spawn(sendBrightness());
    }
  }

  // Sends the latest brightness until none is waiting, one call at a time.
  base::Task sendBrightness() {
    Work held(*this);
    while (running_ && unsentBrightness_) {
      auto request = compositorClient_->setBrightnessRequest();
      request.setPercent(*unsentBrightness_);
      unsentBrightness_.reset();
      auto answered = co_await request.send();
      if (!answered.ok()) {
        base::logError("Setting the brightness failed with %ld.",
                       static_cast<long>(answered.status()));
        unsentBrightness_.reset();
        break;
      }
    }
    sendingBrightness_ = false;
  }

  base::Task followVolume() {
    Work held(*this);
    auto opened = co_await base::openService(executor_, "audio");
    if (!opened.ok() || !running_) {
      co_return;
    }
    audioChannel_ = base::Channel{base::ChannelRef(opened.handles.service)};
    audioTransport_ = std::make_unique<base::rpc::Client>(executor_, audioChannel_.handle(),
                                                          rpc::Audio::kInterfaceId);
    audioClient_ = std::make_unique<rpc::Audio::Client>(*audioTransport_);
    audioTransport_->start();
    uint32_t generation = 0;
    while (running_) {
      auto request = audioClient_->masterVolumeRequest();
      request.setSince(generation);
      auto answered = co_await request.send();
      if (!running_) {
        co_return;
      }
      if (!answered.ok()) {
        base::logError("Following the volume failed with %ld.",
                       static_cast<long>(answered.status()));
        model_.audio = false;
        invalidate();
        co_return;
      }
      generation = answered.results().getGeneration();
      if (!sendingVolume_) {
        showVolume(answered.results().getPercent());
      }
    }
  }

  void showVolume(double percent) {
    model_.volume.set(static_cast<float>(percent));
    model_.audio = true;
    invalidate();
    if (surface_ && surfaceKind_ == Surface::Volume) {
      invalidateSurface();
    }
  }

  void volumeChanged() {
    if (!audioClient_) {
      return;
    }
    unsentVolume_ = model_.volume.get();
    if (!sendingVolume_) {
      sendingVolume_ = true;
      executor_.spawn(sendVolume());
    }
  }

  // Coalesce pointer moves while a call is in flight, then reconcile with the service's value.
  base::Task sendVolume() {
    Work held(*this);
    while (running_ && unsentVolume_) {
      auto request = audioClient_->setMasterVolumeRequest();
      request.setPercent(*unsentVolume_);
      unsentVolume_.reset();
      auto answered = co_await request.send();
      if (!answered.ok()) {
        base::logError("Setting the volume failed with %ld.", static_cast<long>(answered.status()));
        unsentVolume_.reset();
        break;
      }
    }
    sendingVolume_ = false;
    if (running_) {
      // since=0 reads immediately even when the long-poll watch is parked on this connection.
      auto answered = co_await audioClient_->masterVolumeRequest().send();
      if (running_ && !sendingVolume_ && answered.ok()) {
        showVolume(answered.results().getPercent());
      }
    }
  }

  // Follows the compositor's workspaces, which puts the shown one's name on the bar and keeps the
  // menu's list current.
  base::Task followWorkspaces() {
    Work held(*this);
    uint32_t generation = 0;
    while (running_) {
      auto request = compositorClient_->workspacesRequest();
      request.setSince(generation);
      auto answered = co_await request.send();
      if (!running_) {
        co_return;
      }
      if (!answered.ok()) {
        base::logError("Following the workspaces failed with %ld.",
                       static_cast<long>(answered.status()));
        co_return;
      }
      generation = answered.results().getGeneration();
      model_.workspaces.clear();
      for (auto workspace : answered.results().getWorkspaces()) {
        model_.workspaces.push_back({workspace.getIdentifier(), workspace.getName().cStr()});
      }
      model_.shownWorkspace = answered.results().getShown();
      invalidate();
      if (surface_ && (surfaceKind_ == Surface::Workspaces)) {
        invalidateSurface();
      }
    }
  }

  enum class Change { kShow, kCreate, kRename, kDelete, kReset };

  // Asks the compositor to change the workspaces. What changed comes back through
  // followWorkspaces, so only a failure is handled here.
  base::Task changeWorkspace(Change change, uint32_t identifier) {
    Work held(*this);
    if (!compositorClient_) {
      co_return;
    }
    long error = 0;
    switch (change) {
    case Change::kShow: {
      auto request = compositorClient_->showWorkspaceRequest();
      request.setWorkspace(identifier);
      error = static_cast<long>((co_await request.send()).status());
      break;
    }
    case Change::kCreate: {
      auto request = compositorClient_->createWorkspaceRequest();
      request.setName("");
      error = static_cast<long>((co_await request.send()).status());
      break;
    }
    case Change::kRename: {
      auto request = compositorClient_->renameWorkspaceRequest();
      request.setWorkspace(identifier);
      request.setName(model_.draft.get().c_str());
      error = static_cast<long>((co_await request.send()).status());
      break;
    }
    case Change::kDelete: {
      auto request = compositorClient_->deleteWorkspaceRequest();
      request.setWorkspace(identifier);
      error = static_cast<long>((co_await request.send()).status());
      break;
    }
    case Change::kReset: {
      auto request = compositorClient_->resetWorkspaceRequest();
      request.setWorkspace(identifier);
      error = static_cast<long>((co_await request.send()).status());
      break;
    }
    }
    if (running_ && error != static_cast<long>(SystemCallError::kSuccess)) {
      base::logError("Changing the workspaces failed with %ld.", error);
      status_ = "Could not change the workspaces";
      invalidate();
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

  // Opens the power menu, the dialog the power button raises, the brightness or volume slider, the
  // workspace menu or the rename dialog. One surface at a time: a second request replaces what is
  // showing rather than stacking.
  base::Task openSurface(Surface kind) {
    Work held(*this);
    tooltip_->dismiss();

    // The surface showing is released by its own loops once they see it stop, and destroying it
    // before then would leave them a dangling window.
    closeSurface();
    while (surface_ && running_) {
      co_await SurfaceReleased{*this};
    }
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
    } else if (kind == Surface::Brightness || kind == Surface::Volume) {
      width = Model::kLevelWidth;
      height = Model::kLevelHeight;
      title = kind == Surface::Volume ? "Volume" : "Brightness";
    } else if (kind == Surface::Workspaces) {
      width = Model::kWorkspacesWidth;
      height = Model::workspacesHeight(model_.workspaces.size());
      title = "Workspaces";
    } else if (kind == Surface::Rename) {
      width = Model::kRenameWidth;
      height = Model::kRenameHeight;
      title = "Rename Workspace";
    }

    // The dialogs are the panel's, which the compositor centers over the screen and frames; the
    // menus and sliders are anchored popups whose contents draw their own edges.
    auto dialog = kind == Surface::Dialog || kind == Surface::Rename;
    if (kind == Surface::Menu || kind == Surface::Workspaces) {
      auto menu = kind == Surface::Menu ? model_.menuView() : model_.workspacesView();
      width = std::max(width, ui::menuWidth(menu, model_.measure));
    }
    // Owner-relative anchors keep popups attached to the panel and give dismissal/focus
    // restoration the same compositor contract as combo lists.
    int32_t x = 0;
    const char *anchor = kind == Surface::Menu         ? "power"
                         : kind == Surface::Workspaces ? "workspace"
                         : kind == Surface::Volume     ? "volume"
                                                       : "brightness";
    if (const auto *node = tree_.find(anchor)) {
      x = static_cast<int32_t>(kind == Surface::Menu ? node->bounds.x + node->bounds.width - width
                               : kind == Surface::Workspaces
                                   ? node->bounds.x
                                   : std::round(node->bounds.x + (node->bounds.width - width) / 2));
    }
    surface_ = std::make_unique<window::Window>(executor_);
    if (!dialog) {
      popup_.popupTrigger(anchor);
    }
    auto opened = dialog
                      ? co_await window_.openDialog(*surface_, title)
                      : co_await window_.openPopup(
                            *surface_,
                            {x, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(kBarHeight)},
                            static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    if (opened && dialog) {
      opened =
          co_await surface_->setSize(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    }
    if (!opened) {
      surface_->stop();
      if (surfaceTimer_) {
        surfaceTimer_->close();
      }
      surface_->close();
      surface_.reset();
      releasedSurface();
      status_ = std::string("Could not open the ") + title;
      invalidate();
      co_return;
    }

    ++surfaceRevision_;
    surfaceRepeatHeld_ = surfaceRepeatWaiting_ = false;
    surfaceTimer_ = std::make_shared<base::Timer>(base::Timer::create());
    surfaceKind_ = kind;
    surfaceTree_.update(surfaceView());

    // The sliders and name field take the keys at once, so arrows adjust a level and typing
    // enters a name without a click first.
    if (kind == Surface::Brightness || kind == Surface::Volume || kind == Surface::Rename) {
      surfaceTree_.key(ui::Key::Tab);
    }
    surfacePopup_ = std::make_unique<ui::ControlPopup>(
        executor_, *surface_, surfaceTree_,
        [this](SkCanvas &canvas, const ui::Tree &view, const window::Configuration &config) {
          return paintPopup(canvas, view, config);
        },
        [this] { invalidateSurface(); }, std::function<void()>{},
        [this](std::string_view text) { return measurePopup(text); });
    surfaceDirty_ = true;
    surfaceInputDone_ = false;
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

    if (surfacePopup_) {
      surfacePopup_->stop();
    }
    surface_->stop();
    if (surfaceTimer_) {
      surfaceTimer_->close();
    }
    if (surfaceWaiter_) {
      executor_.ready(std::exchange(surfaceWaiter_, {}));
    }
  }

  ui::Element surfaceView() {
    switch (surfaceKind_) {
    case Surface::Dialog:
      return model_.dialogView();
    case Surface::Volume:
      return model_.volumeView();
    case Surface::Brightness:
      return model_.brightnessView();
    case Surface::Workspaces:
      return model_.workspacesView();
    case Surface::Rename:
      return model_.renameView();
    case Surface::Menu:
      break;
    }
    return model_.menuView();
  }

  void invalidateSurface() {
    surfaceTree_.update(surfaceView());
    if (surfacePopup_) {
      surfacePopup_->refresh();
    }
    surfaceDirty_ = true;
    if (surfaceWaiter_) {
      executor_.ready(std::exchange(surfaceWaiter_, {}));
    }
  }

  // Wakes the openSurface calls waiting for the surface showing to go.
  void releasedSurface() {
    for (auto waiter : std::exchange(releaseWaiters_, {})) {
      executor_.ready(waiter);
    }
  }

  struct SurfaceReleased {
    Application &app;
    bool await_ready() const { return !app.surface_ || !app.running_; }
    void await_suspend(std::coroutine_handle<> handle) { app.releaseWaiters_.push_back(handle); }
    void await_resume() const {}
  };

  struct SurfaceChanged {
    Application &app;
    bool await_ready() const { return app.surfaceDirty_ || !app.surface_ || !app.running_; }
    void await_suspend(std::coroutine_handle<> handle) { app.surfaceWaiter_ = handle; }
    void await_resume() const {}
  };

  base::Task surfaceRepeat(uint64_t revision, std::shared_ptr<base::Timer> timer) {
    Work held(*this);
    while (running_ && surface_ && revision == surfaceRevision_ && surfaceTree_.repeating()) {
      auto status = co_await base::Awaitable(executor_, timer->handle());
      if (!running_ || !surface_ || revision != surfaceRevision_ ||
          status != SystemCallError::kSuccess || !surfaceTree_.repeating()) {
        break;
      }
      if (surfaceTree_.repeat()) {
        invalidateSurface();
      }
      timer->set(kSystemCallTimerRelative, ui::ScrollBar::kRepeatInterval);
    }
    if (revision == surfaceRevision_) {
      surfaceRepeatWaiting_ = false;
    }
  }

  struct SurfaceInputDone {
    Application &app;
    ~SurfaceInputDone() {
      app.surfaceInputDone_ = true;
      if (app.surfaceWaiter_) {
        app.executor_.ready(std::exchange(app.surfaceWaiter_, {}));
      }
    }
  };
  struct SurfaceInputIdle {
    Application &app;
    bool await_ready() const { return app.surfaceInputDone_; }
    void await_suspend(std::coroutine_handle<> next) { app.surfaceWaiter_ = next; }
    void await_resume() {}
  };
  base::Task surfaceInputLoop() {
    Work held(*this);
    SurfaceInputDone done{*this};
    auto *surface = surface_.get();
    std::vector<window::Event> events;
    while (running_ && (surface_.get() == surface)) {
      if (!co_await surface->input(events)) {
        break;
      }

      for (const auto &event : events) {
        // Losing focus dismisses a menu or the slider. A press elsewhere focuses that window, which
        // the compositor decides and reports here. A dialog stays until it is answered or its
        // close button pressed, which is Cancel.
        auto dismissed = event.kind == window::Input::kClose ||
                         (event.kind == window::Input::kUnfocused &&
                          surfaceKind_ != Surface::Dialog && surfaceKind_ != Surface::Rename);
        if (dismissed) {
          closeSurface();
          co_return;
        }

        bool changed = surfacePopup_->accept(event);
        if (surfacePopup_->clipboardPending()) {
          changed = co_await surfacePopup_->clipboard() || changed;
          if (!running_ || surface_.get() != surface) {
            co_return;
          }
        }
        if (changed) {
          invalidateSurface();
        }
      }
      if (surfaceTree_.repeating() && !surfaceRepeatHeld_) {
        surfaceTimer_->set(kSystemCallTimerRelative, ui::ScrollBar::kRepeatDelay);
        if (!surfaceRepeatWaiting_) {
          surfaceRepeatWaiting_ = true;
          executor_.spawn(surfaceRepeat(surfaceRevision_, surfaceTimer_));
        }
      }
      surfaceRepeatHeld_ = surfaceTree_.repeating();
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

        const auto &colors = appearance_.current().colors;
        canvas.clear(drawing::opaque(colors.face));
        surfaceTree_.layout(configuration.width, configuration.height, Model::kPadding);
        surfacePopup_->refresh();
        if (!ui::paint(canvas, surfaceTree_, *faces, pictures_, colors)) {
          break;
        }

        // An overlay draws its own edge, since overlays have no compositor frame; otherwise a menu
        // would be an unbounded patch of the panel's color. The dialogs have frames.
        if (surfaceKind_ == Surface::Brightness || surfaceKind_ == Surface::Volume) {
          SkPaint outline;
          outline.setColor(drawing::opaque(colors.shadow));
          outline.setStyle(SkPaint::kStroke_Style);
          canvas.drawRect(
              SkRect::MakeWH(static_cast<float>(view.width), static_cast<float>(view.height)),
              outline);
        }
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

    // Input may still await a clipboard reply using this Window and its popup host. Stop both
    // transports, then wait for the input loop and hosted work before releasing their resources.
    if (surface_.get() == surface) {
      closeSurface();
      co_await SurfaceInputIdle{*this};
      if (surfacePopup_) {
        co_await surfacePopup_->drain();
        surfacePopup_.reset();
      }
      surface_->close();
      surface_.reset();
      releasedSurface();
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
        // icons and clock at the right edge. Nothing is positioned manually, which gives the icons
        // hit testing. The row is the panel less its rule, so its 22-unit controls have 3 above
        // and below.
        auto rule = static_cast<float>(configuration.height) - kRule;
        tree_.layout(configuration.width, rule, kBarPadding);
        popup_.refresh();
        tooltip_->refresh();
        if (surface_ || !popup_.idle()) {
          tooltip_->dismiss();
        }
        if (!ui::paint(canvas, tree_, *faces, pictures_, colors)) {
          fail("Could not paint the bar");
          break;
        }
        SkPaint edge;
        edge.setColor(drawing::opaque(colors.shadow));
        canvas.drawRect(
            SkRect::MakeXYWH(0, rule * scale, configuration.width * scale, kRule * scale), edge);
        // After the Launch button, which the workspace name before the field moves along.
        if (const auto *launch = tree_.find("launch");
            launch && !status_.empty() && configuration.width > 500) {
          label(status_, static_cast<int>(launch->bounds.x + launch->bounds.width) + 8, 19);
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
  // The panel height, the compositor's reservation; see apps/shell/README.md. The panel is 22-unit
  // controls with 3 above and below, then a one-unit rule along its bottom edge.
  static constexpr float kBarHeight = 29;
  static constexpr float kRule = 1;
  static constexpr float kBarPadding = 3;

  base::Executor &executor_;
  window::Window window_;
  char **environment_;
  bool smoke_, running_ = true, dirty_ = true, presented_ = false;
  unsigned work_ = 0;
  uint32_t barWidth_ = 0;
  std::coroutine_handle<> waiter_;
  base::Timer timer_;

  // The menu, slider or dialog, when one is showing. One at a time: the menus and the slider are
  // overlays, surfaces above the tiled windows that take no space, and the dialogs are the
  // panel's. See services/windows.md.
  std::unique_ptr<window::Window> surface_;
  std::shared_ptr<base::Timer> surfaceTimer_;
  uint64_t surfaceRevision_ = 0;
  bool surfaceRepeatHeld_ = false, surfaceRepeatWaiting_ = false;
  ui::Tree surfaceTree_;
  std::unique_ptr<ui::ControlPopup> surfacePopup_;
  std::coroutine_handle<> surfaceWaiter_;
  std::vector<std::coroutine_handle<>> releaseWaiters_;
  Surface surfaceKind_ = Surface::Menu;
  bool surfaceDirty_ = true, surfaceInputDone_ = true;

  bool powerReached_ = false;
  base::Channel powerChannel_;
  std::unique_ptr<base::rpc::Client> powerTransport_;
  std::unique_ptr<rpc::Power::Client> powerClient_;
  // The compositor, for the brightness, and the slider's latest value while it is being sent.
  base::Channel compositorChannel_;
  std::unique_ptr<base::rpc::Client> compositorTransport_;
  std::unique_ptr<rpc::Compositor::Client> compositorClient_;
  std::optional<double> unsentBrightness_;
  bool sendingBrightness_ = false;

  base::Channel audioChannel_;
  std::unique_ptr<base::rpc::Client> audioTransport_;
  std::unique_ptr<rpc::Audio::Client> audioClient_;
  std::optional<double> unsentVolume_;
  bool sendingVolume_ = false;

  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();
  Model model_;
  ui::Tree tree_;
  ui::ControlPopup popup_;
  std::unique_ptr<ui::TooltipPopup> tooltip_;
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
