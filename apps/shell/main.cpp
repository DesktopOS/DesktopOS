#include "../../library/window/color.h"
#include "../../library/window/status.h"
#include "asleep.h"
#include "hints.h"
#include "model.h"
#include "picker.h"
#include "screenshots.h"
#include "toasts.h"
#include <algorithm>
#include <applications/catalog.h>
#include <applications/identity.h>
#include <automation/automation.h>
#include <bar/wire.h>
#include <baritem.rpc.h>
#include <base/clock.h>
#include <base/delivery.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/system.h>
#include <base/timer.h>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <drawing/icons.h>
#include <drawing/skia.h>
#include <keyboard.capnp.h>
#include <lock.rpc.h>
#include <map>
#include <open.rpc.h>
#include <open/intent.h>
#include <optional>
#include <power.rpc.h>
#include <service_registry.rpc.h>
#include <set>
#include <settings/launching.h>
#include <settings/pages.h>
#include <settings/registry.h>
#include <settings/state.h>
#include <settings/store.h>
#include <settings/watcher.h>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <ui/control.h>
#include <ui/host.h>
#include <ui/launcher/panel.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <window.rpc.h>
#include <window/window.h>

namespace desktop::shell {
namespace launcher = ui::launcher;

// What a surface the bar opens holds: workspace controls, or an item's menu, slider or dialog. The
// launcher is apart from these; see apps/shell/launcher.md.
enum class Surface { Workspaces, Statuses, Rename, Menu, Level, Form };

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
  // `smokeItem` names an item whose popup a smoke run opens, and `smokeEntry` an entry of its menu
  // that it then chooses; see apps/shell/README.md#bar-items.
  Application(base::Executor &executor, bool smoke, std::string smokeItem, std::string smokeEntry)
      : executor_(executor), smoke_(smoke), smokeItem_(std::move(smokeItem)),
        smokeEntry_(std::move(smokeEntry)) {
    // Buttons and menus are as wide as their labels, measured with the faces the windows draw with.
    model_.measure = [this](std::string_view value) {
      auto *faces = measuring();
      return faces ? faces->measure(value) : 0.0f;
    };
    model_.measureTabular = [this](std::string_view value) {
      auto *faces = measuring();
      return faces ? faces->measureTabular(value) : 0.0f;
    };
    model_.launcher = [this] { toggleLauncher(); };
    model_.dismiss = [this] { closeSurface(); };
    model_.workspaceMenu = [this](uint32_t identifier) {
      menuWorkspace_ = identifier;
      openSurface(Surface::Workspaces);
    };
    model_.showWorkspace = [this](uint32_t identifier) {
      closeSurface();
      executor_.spawn(changeWorkspace(Change::kShow, identifier));
    };
    model_.newWorkspace = [this] {
      closeSurface();
      executor_.spawn(changeWorkspace(Change::kCreate, 0));
    };
    model_.deleteWorkspace = [this](uint32_t identifier) {
      closeSurface();
      executor_.spawn(changeWorkspace(Change::kDelete, identifier));
    };
    model_.resetWorkspace = [this](uint32_t identifier) {
      closeSurface();
      executor_.spawn(changeWorkspace(Change::kReset, identifier));
    };
    model_.moveWorkspace = [this](uint32_t identifier, uint32_t output) {
      closeSurface();
      executor_.spawn(changeWorkspace(Change::kMove, identifier, output));
    };
    model_.renameWorkspace = [this](uint32_t identifier) {
      model_.renaming = identifier;
      model_.draft.set(model_.nameOf(identifier));
      openSurface(Surface::Rename);
    };
    model_.renamed = [this] {
      closeSurface();
      if (!model_.draft.get().empty()) {
        executor_.spawn(changeWorkspace(Change::kRename, model_.renaming));
      }
    };
    model_.currentMenu = [this] {
      closeSurface();
      closeLauncher();
      executor_.spawn(openCurrentMenu());
    };
    model_.launchPinned = [this](size_t index) {
      if (index >= model_.quickLaunch.size()) {
        return;
      }
      if (const auto *entry = pinnedEntry(model_.quickLaunch[index].program)) {
        status_.clear();
        executor_.spawn(open({.path = entry->path, .entry = entry->name, .kept = entry->kept}));
      }
    };
    model_.unpin = [this](size_t index) {
      if (index < model_.quickLaunch.size()) {
        auto program = model_.quickLaunch[index].program;
        std::erase(pinned_, program);
        savePinned();
      }
    };
    model_.movePinned = [this](size_t from, size_t to) {
      if (from >= model_.quickLaunch.size() || to >= model_.quickLaunch.size()) {
        return;
      }
      // By the programs shown, since the setting can name programs with no entry, which stay where
      // they are among the others.
      auto first = std::ranges::find(pinned_, model_.quickLaunch[from].program);
      auto second = std::ranges::find(pinned_, model_.quickLaunch[to].program);
      if (first != pinned_.end() && second != pinned_.end()) {
        std::iter_swap(first, second);
        savePinned();
      }
    };
    model_.pinCurrent = [this] {
      if (model_.current.pinnable && !model_.current.pinned) {
        pinned_.push_back(model_.current.application);
        savePinned();
      }
    };
    model_.showStatuses = [this] { openSurface(Surface::Statuses); };
    model_.showStatus = [this](const Reported &chosen) { goTo(chosen); };
    model_.unpinCurrent = [this] {
      std::erase(pinned_, model_.current.application);
      savePinned();
    };
  }
  void stop() {
    running_ = false;
    model_.lifetime.cancel();
    closeSurface();
    closeLauncher();
    closePicker();
    closeHints();
    asleep_.stop();
    desktop_.stop();
    // Following the catalog and the settings keeps directory watches waiting.
    catalogWatcher_.reset();
    panelWatcher_.reset();
    hiddenAppsWatcher_.reset();
    model_.locale = nullptr;
    region_.reset();
    for (auto &bar : bars_) {
      bar->host->stop();
    }
    timer_.close();
    noticeTimer_.close();
    // These service watches wait for a change.
    if (compositorTransport_) {
      compositorTransport_->stop();
    }
    for (auto &[service, connection] : connections_) {
      connection->transport.stop();
    }
    if (power_) {
      power_->transport.stop();
    }
    stopIfIdle();
  }
  void close() {
    for (auto &bar : bars_) {
      bar->host->close();
    }
  }
  int result = 0;
  base::Task start() {
    Work held(*this);
    if (!fonts_.open(appearance_.current())) {
      fail("Could not open desktop font");
      co_return;
    }
    appearance_.follow(executor_, [this] { restyle(); });
    uint32_t first = 0;
    if (co_await reachCompositor()) {
      first = co_await chooseFirst();
    }
    activeOutput_ = first;
    if (!co_await openBar(first)) {
      fail("Could not open desktop panel");
      co_return;
    }
    // The catalog is read now and followed from here on, so the launcher opens at once.
    catalogWatcher_ =
        std::make_unique<applications::Watcher>(executor_, catalog_, [this] { rebuildApps(); });
    findInstalled();
    findSettings();
    followPanel();
    followLauncher();
    followScreenshots();
    followRegion();
    rebuildApps();
    noticeTimer_ = base::Timer::create();
    executor_.spawn(clock());
    executor_.spawn(followCompositor());
    followItems();
  }

private:
  // The panel of an output that has been in use. Each is kept once made, since the compositor hides
  // a panel whose output is not in use and shows it again when it is. Every bar is alike: the
  // Shell runs while any of them does.
  struct Bar {
    uint32_t output = 0;
    std::unique_ptr<ui::WindowHost> host;
  };

  // Whether `output` is in use, as the compositor last listed the outputs; every output is, before
  // it has.
  bool inUse(uint32_t output) const { return inUse_.empty() || inUse_.contains(output); }
  const Bar *barOn(uint32_t output) const {
    auto found =
        std::ranges::find_if(bars_, [output](const auto &bar) { return bar->output == output; });
    return found == bars_.end() ? nullptr : found->get();
  }
  // The bar that stands in for an output with no bar showing: the first still running on an output
  // in use, or else the first still running, or else the first. There is one once start has opened
  // it, and nothing asks for a bar before.
  const Bar &fallback() const {
    const Bar *running = nullptr;
    for (const auto &bar : bars_) {
      if (!bar->host->running()) {
        continue;
      }
      if (inUse(bar->output)) {
        return *bar;
      }
      running = running ? running : bar.get();
    }
    return running ? *running : *bars_.front();
  }

  // The faces the bar being built, and what opens from it, are measured with: those of the scale
  // its window was last drawn at, which may differ from another output's bar's. Before it has
  // been drawn, the faces last sized.
  ui::Faces *measuring() { return measuringScale_ ? fonts_.at(measuringScale_) : fonts_.current(); }

  // The bar of `output`, or the fallback when that output has none.
  ui::WindowHost &hostOf(uint32_t output) {
    const auto *bar = barOn(output);
    return *(bar ? bar : &fallback())->host;
  }
  // The output whose bar shows what belongs on `output`'s: its own while that is running and its
  // output in use, or else the fallback's. A closed lid leaves the built-in display's bar hidden,
  // so what would go there goes to a bar that can be seen.
  uint32_t barFor(uint32_t output) const {
    const auto *bar = barOn(output);
    if (bar && bar->host->running() && inUse(output)) {
      return output;
    }
    return fallback().output;
  }

  // The options of output `which`'s bar.
  ui::WindowHost::Options barOptions(uint32_t which) {
    ui::WindowHost::Options options;
    options.name = "desktop bar";
    // The bar is one row: the launcher on the left, a spacer, then the icons and clock at the right
    // edge. The row is the panel less its rule, so its 22-unit controls have 3 above and below.
    options.padding = kBarPadding;
    options.footer = kRule;
    options.tooltips = true;
    // The compositor's events for the panel: Super+Space, Super+Shift+V, Super+Ctrl+Space, Super
    // held alone, Super+J, Super+; and the screenshots' keys. Whatever reaches a bar first makes it
    // the one the surfaces it opens hang from.
    options.intercept = [this, which](const window::Event &event) {
      activeOutput_ = which;
      if (event.kind == window::Input::kLauncher) {
        toggleLauncher();
        return true;
      }
      if (event.kind == window::Input::kClipboard) {
        openLauncher("clipboard");
        return true;
      }
      if (event.kind == window::Input::kEmoji) {
        togglePicker();
        return true;
      }
      if (event.kind == window::Input::kHints) {
        toggleHints();
        return true;
      }
      if (event.kind == window::Input::kStatus) {
        goToNextStatus();
        return true;
      }
      if (event.kind == window::Input::kGuide) {
        showGuide();
        return true;
      }
      if (event.kind == window::Input::kGuideEnd) {
        hideGuide();
        return true;
      }
      if (event.kind == window::Input::kScreenshotScreen) {
        executor_.spawn(takeScreenshot(::ScreenshotSubject::SCREEN));
        return true;
      }
      if (event.kind == window::Input::kScreenshotWindow) {
        executor_.spawn(takeScreenshot(::ScreenshotSubject::WINDOW));
        return true;
      }
      if (event.kind == window::Input::kScreenshotSelection) {
        executor_.spawn(takeScreenshot(::ScreenshotSubject::SELECTION));
        return true;
      }
      return false;
    };
    options.handled = [this](const window::Event &, bool changed) {
      if (changed) {
        status_.clear();
      }
      // The clock's tooltip shows the seconds, so it ticks every second while it is pointed at.
      auto clock = clockPointed();
      if (clock && !clockPointed_ && timer_.handle().isValid()) {
        timer_.setAfter(std::chrono::microseconds(1000000));
        invalidate();
      }
      clockPointed_ = clock;
    };
    options.decorate = [this, which](SkCanvas &canvas, ui::Faces &faces,
                                     const window::Configuration &configuration) {
      auto &host = hostOf(which);
      float scale = faces.scale() / 120.0f;
      const auto &colors = barColors_;
      auto rule = static_cast<float>(configuration.height) - kRule;
      SkPaint edge;
      edge.setColor(drawing::opaque(colors.latched));
      canvas.drawRect(SkRect::MakeXYWH(0, rule * scale, configuration.width * scale, kRule * scale),
                      edge);
      // In the space between the left of the bar and the right, when it fits there, centered on
      // its ink above the rule as the bar's labels are.
      for (const auto &each : model_.statuses) {
        const auto *icon = each.item.empty() ? nullptr : host.tree().find(each.item);
        if (icon) {
          auto at = itemMark(icon->bounds);
          drawing::drawStatus(
              canvas,
              SkRect::MakeXYWH(at.x * scale, at.y * scale, at.width * scale, at.height * scale),
              each.status.state, each.status.progress, colors.text);
        }
      }
      if (const auto *gap = host.tree().find("gap"); gap && !status_.empty()) {
        auto x = static_cast<int>(gap->bounds.x) + 8;
        if (faces.measure(status_) <= gap->bounds.width - 16) {
          const auto &metrics = faces.text().metrics();
          auto ink = static_cast<float>(metrics.ascent + metrics.descent);
          auto baseline = (rule * scale - ink) / 2 + static_cast<float>(metrics.ascent);
          faces.text().draw(canvas, status_, static_cast<int32_t>(std::lround(x * scale)),
                            static_cast<int32_t>(std::lround(baseline)),
                            drawing::opaque(colors.text));
        }
      }
    };
    options.presented = [this, which] {
      reportTargets(which);
      // Whichever bar is presented first: the first bar's output may have gone dark before it
      // drew, as the built-in display does when the lid closes with another display in use.
      if (presented_) {
        return;
      }
      presented_ = true;
      base::logInfo("Desktop shell is ready.");
      confirmBoot();

      // A smoke run then opens the launcher with text typed in it and stops once it has drawn, so
      // it covers the panel, the HUD surface the launcher is, and both painted. See
      // apps/shell/README.md.
      if (smoke_) {
        openLauncher();
        launcher_.type("s");
        invalidate();
        return;
      }
      startItemSmoke();
    };
    options.ended = [this, which](ui::WindowHost::End end) {
      // One bar ending leaves the rest of the desktop as it is; the last ends the Shell.
      if (std::ranges::any_of(bars_, [](const auto &bar) { return bar->host->running(); })) {
        base::logWarning("Output %u's bar has ended.", which);
        invalidate();
        return;
      }
      if (end == ui::WindowHost::End::Failed) {
        result = 1;
      }
      stop();
    };
    options.idle = [this] { stopIfIdle(); };
    return options;
  }
  void stopIfIdle() {
    auto idle = std::ranges::all_of(bars_, [](const auto &bar) { return bar->host->idle(); });
    if (!running_ && !work_ && idle && asleep_.idle()) {
      executor_.stop();
    }
  }

  // Whether the pointer rests on the clock of any bar.
  bool clockPointed() {
    return std::ranges::any_of(
        bars_, [](const auto &bar) { return ui::names(bar->host->tooltipTarget(), "clock"); });
  }
  void fail(const char *message) {
    base::logError("%s", message);
    result = 1;
    stop();
  }
  void invalidate() {
    for (auto &bar : bars_) {
      bar->host->invalidate();
    }
  }
  // What the launcher asks the Open service to open: an installed application's entry, with a URL
  // for it to show, or a command line. The program runs as itself rather than with the Shell's
  // authority. See apps/shell/launcher.md#opening-programs.
  struct Opening {
    std::string path;
    std::string entry;
    // The id of an entry the program keeps for itself, which names it in place of `entry`.
    std::string kept;
    std::string url;
    std::vector<std::string> command;

    // Whether a command gets a Terminal window of its own.
    bool terminal = true;
  };

  base::Task open(Opening wanted) {
    Work held(*this);
    auto named = wanted.command.empty() ? wanted.path : wanted.command.front();
    auto opened = co_await base::openService(executor_, "open");
    if (!opened.ok()) {
      status_ = "Could not open " + named;
      base::logError("The Open service is unavailable (%ld).", static_cast<long>(opened.status()));
      invalidate();
      co_return;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    transport.start();

    auto status = SystemCallError::kSuccess;
    if (wanted.command.empty()) {
      auto request = broker.applicationRequest();
      request.setPath(wanted.path.c_str());
      request.setEntry(wanted.entry.c_str());
      request.setKept(wanted.kept.c_str());
      request.initIntent().setUrl(wanted.url.c_str());
      auto answer = co_await request.send();
      status = answer.status();
    } else {
      auto request = broker.commandRequest();
      request.setTerminal(wanted.terminal);
      auto list = request.initArguments(static_cast<unsigned>(wanted.command.size()));
      for (unsigned index = 0; index < wanted.command.size(); ++index) {
        list.set(index, wanted.command[index].c_str());
      }
      auto answer = co_await request.send();
      status = answer.status();
    }
    transport.stop();

    if (status == SystemCallError::kSuccess) {
      status_.clear();
    } else if (!wanted.command.empty() && (status == SystemCallError::kNotFound)) {
      // A command naming nothing to run, as a mistyped one does; the status says so.
      status_ = "Could not find " + named;
    } else {
      status_ = "Could not open " + named;
      base::logError("%s (%ld)", status_.c_str(), static_cast<long>(status));
    }
    invalidate();
  }
  // The desktop is up, so a build the loader is counting the boots of works: sysinstall --confirm
  // stops the count, which would otherwise end with the loader starting the build installed before
  // it. A build the loader started in place of a newer one says so, since that one is still
  // installed. See kernel/boot.md#falling-back.
  void confirmBoot() {
    SystemBootSource source{};
    if (base::systemBootSource(&source) != SystemCallError::kSuccess) {
      return;
    }

    if (source.flags & kBootFellBack) {
      status_ = "The newest build did not start; this is the previous one";
      base::logWarning("The build installed last never reached the desktop, so the loader started "
                       "the one before it.");
      invalidate();
    }

    if (source.triesLeft != kBootUncounted) {
      executor_.spawn(open({.command = {"sysinstall", "--confirm"}, .terminal = false}));
    }
  }

  base::Task clock() {
    Work held(*this);
    timer_ = base::Timer::create();
    while (running_) {
      auto seconds = clockPointed() ? 1 : 60 - std::time(nullptr) % 60;
      timer_.setAfter(std::chrono::microseconds(seconds * 1000000));
      auto outcome = co_await base::Awaitable(executor_, timer_.handle());
      if (!running_ || outcome != SystemCallError::kSuccess) {
        co_return;
      }
      invalidate();
    }
  }
  // The power service, kept for the launcher's Power menu. Absent on a machine without one, when
  // nothing the menu asks for can be done.
  //
  // Opened again once the service has ended, which starts it again (see
  // library/loader.md#when-a-service-ends), but not after an open failed. Shared, as the bar items'
  // connections are, so a call still waiting keeps the connection it was made on.
  struct PowerConnection {
    PowerConnection(base::Executor &executor, base::Channel channel)
        : transport(executor, std::move(channel), rpc::Power::kInterfaceId), power(transport) {
      transport.start();
    }

    base::rpc::Client transport;
    rpc::Power::Client power;
  };

  base::Async<std::shared_ptr<PowerConnection>> reachPower() {
    if (powerReached_ && !(power_ && base::connectionLost(power_->transport))) {
      co_return power_;
    }

    power_.reset();
    powerReached_ = true;

    auto opened = co_await base::openService(executor_, "power");

    if (!opened.ok()) {
      base::logError("Could not reach the power service (%ld).",
                     static_cast<long>(opened.status()));
      co_return nullptr;
    }

    power_ = std::make_shared<PowerConnection>(executor_, opened.handles.service.take());
    co_return power_;
  }

  // Follows the compositor's workspaces, current window and outputs once it answers.
  base::Task followCompositor() {
    Work held(*this);
    if (compositorClient_ || co_await reachCompositor()) {
      executor_.spawn(followWorkspaces());
      executor_.spawn(followCurrent());
      executor_.spawn(followOutputs());
      executor_.spawn(followApplicationItems());
      executor_.spawn(followStatuses());
      executor_.spawn(followLocked());
      executor_.spawn(followAsleep());
    }
  }

  // The output the first bar goes on: the built-in display's, or the first in use, or with none
  // listed, the first output's.
  base::Async<uint32_t> chooseFirst() {
    auto request = compositorClient_->outputsRequest();
    request.setSince(0);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      co_return 0;
    }
    std::optional<uint32_t> first;
    for (auto output : answered.results().getOutputs()) {
      if (output.getInUse() && output.getBuiltIn()) {
        co_return output.getIdentifier();
      }
      if (output.getInUse() && !first) {
        first = output.getIdentifier();
      }
    }
    co_return first.value_or(0);
  }

  // Opens a bar on every output in use that has none, as each comes into use. See
  // apps/shell/README.md#compositor-integration.
  base::Task followOutputs() {
    Work held(*this);
    uint32_t generation = 0;
    while (running_) {
      auto request = compositorClient_->outputsRequest();
      request.setSince(generation);
      auto answered = co_await request.send();
      if (!running_ || !answered.ok()) {
        co_return;
      }
      generation = answered.results().getGeneration();
      std::vector<uint32_t> wanted;
      inUse_.clear();
      cameras_.clear();
      for (auto output : answered.results().getOutputs()) {
        auto identifier = output.getIdentifier();
        if (output.getCameraWidth()) {
          cameras_[identifier] = {static_cast<float>(output.getCameraLeft()) - kBarPadding,
                                  static_cast<float>(output.getCameraWidth())};
        }
        if (output.getInUse()) {
          inUse_.insert(identifier);
          if (!barOn(identifier)) {
            wanted.push_back(identifier);
          }
        }
      }
      // The current window's button may move to another bar.
      invalidate();
      for (auto output : wanted) {
        co_await openBar(output);
      }
    }
  }

  base::Async<bool> openBar(uint32_t output) {
    auto bar = std::make_unique<Bar>();
    bar->output = output;
    bar->host = std::make_unique<ui::WindowHost>(
        executor_, [this, output] { return view(output); }, fonts_, pictures_, barColors_,
        barOptions(output));
    if (!co_await bar->host->window().openPanel("Desktop", output)) {
      base::logWarning("Could not open a bar on output %u.", output);
      co_return false;
    }
    auto &host = *bar->host;
    bars_.push_back(std::move(bar));
    if (!host.start()) {
      base::logWarning("The bar on output %u did not start.", output);
      co_return false;
    }
    base::logInfo("Opened a bar on output %u.", output);
    invalidate();
    co_return true;
  }

  // The compositor, for the workspaces and the current window, opened once. The window library
  // keeps its own connection to itself.
  base::Async<bool> reachCompositor() {
    auto opened = co_await base::openService(executor_, "windows");
    if (!opened.ok()) {
      base::logError("Could not reach the compositor for the workspaces (%ld).",
                     static_cast<long>(opened.status()));
      co_return false;
    }

    auto compositorChannel = opened.handles.service.take();
    compositorTransport_ = std::make_unique<base::rpc::Client>(
        executor_, std::move(compositorChannel), rpc::Compositor::kInterfaceId);
    compositorClient_ = std::make_unique<rpc::Compositor::Client>(*compositorTransport_);
    compositorTransport_->start();
    co_return true;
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
        model_.workspaces.push_back({workspace.getIdentifier(), workspace.getName().cStr(),
                                     workspace.getWindows(), workspace.getOutput(),
                                     workspace.getDisplayed()});
      }
      model_.shownWorkspace = answered.results().getShown();
      gatherStatuses();
      rebuildLauncher();
      invalidate();
    }
  }

  // Follows the current window, whose icon and title the bar shows. See
  // services/windows.md#the-current-window.
  base::Task followCurrent() {
    Work held(*this);
    uint32_t generation = 0;
    while (running_) {
      auto request = compositorClient_->currentRequest();
      request.setSince(generation);
      auto answered = co_await request.send();
      if (!running_) {
        co_return;
      }
      if (!answered.ok()) {
        base::logError("Following the current window failed with %ld.",
                       static_cast<long>(answered.status()));
        model_.current = {};
        invalidate();
        co_return;
      }
      generation = answered.results().getGeneration();
      auto &current = model_.current;
      std::string application = answered.results().getApplication().cStr();
      if (application != current.application || !current.window) {
        current.icon = iconOfProgram(application);
      }
      current.window = answered.results().getWindow();
      current.title = answered.results().getTitle().cStr();
      currentOutput_ = answered.results().getOutput();
      current.application = std::move(application);
      markPinned();
      invalidate();
    }
  }

  // Follows what the windows say they are doing, which the bar and the workspaces' buttons show.
  // See services/status.md.
  base::Task followStatuses() {
    Work held(*this);
    uint32_t generation = 0;
    while (running_) {
      auto request = compositorClient_->statusesRequest();
      request.setSince(generation);
      auto answered = co_await request.send();
      if (!running_) {
        co_return;
      }
      if (!answered.ok()) {
        base::logError("Following the windows' statuses failed with %ld.",
                       static_cast<long>(answered.status()));
        windowStatuses_.clear();
        gatherStatuses();
        invalidate();
        co_return;
      }
      generation = answered.results().getGeneration();
      windowStatuses_.clear();
      for (auto each : answered.results().getStatuses()) {
        Reported reported;
        reported.window = each.getWindow();
        reported.application = each.getApplication().cStr();
        reported.title = each.getTitle().cStr();
        reported.workspace = each.getWorkspace();
        reported.shown = each.getShown();
        reported.serial = each.getSerial();
        reported.since = each.getSince();
        reported.status = window::read(each.getStatus());
        windowStatuses_.push_back(std::move(reported));
      }
      gatherStatuses();
      invalidate();
    }
  }

  // Follows the windows whose programs are not running, opening the programs of those a person can
  // see. See services/restore.md.
  base::Task followAsleep() {
    Work held(*this);
    uint32_t generation = 0;
    while (running_) {
      auto request = compositorClient_->asleepRequest();
      request.setSince(generation);
      auto answered = co_await request.send();
      if (!running_) {
        co_return;
      }
      if (!answered.ok()) {
        base::logError("Following the sleeping windows failed with %ld.",
                       static_cast<long>(answered.status()));
        co_return;
      }
      generation = answered.results().getGeneration();
      asleep_.take(answered.results().getWindows(), *compositorClient_);
    }
  }

  // Everything with a status, the windows and the bar items, ranked, each window's with the name of
  // the workspace it is in. An item left off the bar has nowhere to show one but the toast. The
  // list closes with the mark it hangs from.
  void gatherStatuses() {
    auto statuses = windowStatuses_;
    for (auto &each : statuses) {
      each.place = model_.nameOf(each.workspace);
    }
    for (const auto &item : items_) {
      auto status = statusOf(*item, letsInterrupt(item->application));
      if (status.state == window::StatusState::kNone ||
          (hidden(*item) && status.state != window::StatusState::kCritical)) {
        continue;
      }
      Reported reported;
      reported.item = item->service;
      reported.application = item->application;
      reported.title = item->application.empty() ? item->state.name : item->label;
      reported.shown = true;
      reported.since = item->since;
      reported.status = std::move(status);
      statuses.push_back(std::move(reported));
    }
    rankStatuses(statuses);
    model_.statuses = std::move(statuses);
    if (shown_ == Surface::Statuses &&
        summarize(model_.statuses).state == window::StatusState::kNone) {
      closeSurface();
    }
    gatherToasts();
  }

  // What the toast shows of them. One that was not time-critical before lights a dark screen, and
  // brings the toast to the display in use. See services/status.md#the-toast.
  void gatherToasts() {
    std::set<std::string> critical;
    auto fresh = false;
    for (const auto &each : model_.statuses) {
      if (each.status.state == window::StatusState::kCritical) {
        fresh = !critical_.contains(each.key()) || fresh;
        critical.insert(each.key());
        keepInterrupter(each.application);
      }
    }
    critical_ = std::move(critical);

    toasts_.clear();
    for (auto &each : toastsOf(model_.statuses)) {
      Toast toast;
      if (const auto *item = itemOf(each.item)) {
        toast.name = each.title;
        toast.picture = itemPicture(*item);
        if (item->application.empty() && item->state.icon.set.empty()) {
          toast.icon = item->state.icon;
        }
      } else {
        toast.name = catalog_.titleOf(each.application);
        toast.picture = iconOfProgram(each.application);
      }
      toast.reported = std::move(each);
      toasts_.push_back(std::move(toast));
    }
    if (toasts_.empty()) {
      toastFocused_ = false;
    }
    if (auto arrangement = arrangementOf(toasts_); arrangement != toastArrangement_) {
      toastArrangement_ = std::move(arrangement);
      toastReady_ = std::chrono::steady_clock::now() + kToastPause;
    }
    if (fresh) {
      toastOutput_ = barFor(currentOutput_);
      executor_.spawn(lightScreen());
    }
  }

  base::Task lightScreen() {
    Work held(*this);
    if (!compositorClient_) {
      co_return;
    }
    auto answered = co_await compositorClient_->lightRequest().send();
    if (running_ && !answered.ok()) {
      base::logError("Lighting the screen failed with %ld.", static_cast<long>(answered.status()));
    }
  }

  // Follows whether the session is locked, when the toast says less and the lock screen keeps the
  // keyboard.
  base::Task followLocked() {
    Work held(*this);
    uint32_t generation = 0;
    while (running_) {
      auto request = compositorClient_->lockedRequest();
      request.setSince(generation);
      auto answered = co_await request.send();
      if (!running_) {
        co_return;
      }
      if (!answered.ok()) {
        base::logError("Following whether the session is locked failed with %ld.",
                       static_cast<long>(answered.status()));
        co_return;
      }
      generation = answered.results().getGeneration();
      locked_ = answered.results().getLocked();
      toastFocused_ = false;
      toastReady_ = std::chrono::steady_clock::now() + kToastPause;
      invalidate();
    }
  }

  // Super+;: the toast, if one is up and has not the keyboard; and otherwise the most urgent
  // status, or from the window or the open menu of one, the next. See
  // services/status.md#the-status-key.
  void goToNextStatus() {
    if (!toasts_.empty() && !toastFocused_ && !locked_) {
      executor_.spawn(focusToast());
      return;
    }
    auto item = shown_ == Surface::Menu || shown_ == Surface::Level ? shownItem_ : std::string();
    if (const auto *next = nextStatus(model_.statuses, model_.current.window, item)) {
      goTo(*next);
    }
  }

  // Brings forward the window whose status was chosen, or opens the item's menu.
  void goTo(Reported chosen) {
    closeSurface();
    if (chosen.item.empty()) {
      executor_.spawn(answerStatus(std::move(chosen), ::StatusAnswer::SHOW));
    } else if (auto *item = itemOf(chosen.item); item && !hidden(*item)) {
      pressItem(*item);
    }
  }

  // Goes to a window by its status, or tells its program the button a person pressed on the toast
  // or that they dismissed it.
  base::Task answerStatus(Reported chosen, ::StatusAnswer answer, std::string action = {}) {
    Work held(*this);
    auto request = compositorClient_->showStatusRequest();
    request.setWindow(chosen.window);
    request.setSerial(chosen.serial);
    request.setAnswer(answer);
    request.setAction(action.c_str());
    auto answered = co_await request.send();
    // One that ended meanwhile has nowhere to go.
    if (running_ && !answered.ok() && answered.status() != SystemCallError::kNotFound) {
      base::logError("Answering a window's status failed with %ld.",
                     static_cast<long>(answered.status()));
    }
  }

  base::Task dismissItemStatus(Item &item, std::string line) {
    Work held(*this);
    auto connection = connectionOf(item);
    if (!connection) {
      co_return;
    }
    auto request = connection->client.dismissedRequest();
    request.setLine(line.c_str());
    auto answered = co_await request.send();
    if (running_ && !answered.ok() && answered.status() != SystemCallError::kNotFound) {
      base::logError("Dismissing the status of the bar item %s failed with %ld.",
                     item.service.c_str(), static_cast<long>(answered.status()));
    }
  }

  // The toast: every time-critical status there is room for, on the bar of the display in use when
  // the last came, or over the lock screen. It takes the pointer, and the keyboard only from the
  // status key, and nothing pressed within kToastPause of a change to what is where in it counts.
  // See services/status.md#the-toast.
  static constexpr auto kToastPause = std::chrono::milliseconds(500);

  ToastHooks toastHooks() {
    auto ready = [this] { return std::chrono::steady_clock::now() >= toastReady_; };
    return {.owner = model_.lifetime.token(),
            .show =
                [this, ready](const Reported &chosen) {
                  if (ready()) {
                    goTo(chosen);
                  }
                },
            .answer =
                [this, ready](const Reported &chosen, const std::string &action) {
                  if (!ready()) {
                    return;
                  }
                  if (chosen.item.empty()) {
                    executor_.spawn(answerStatus(chosen, ::StatusAnswer::ACTION, action));
                  } else if (auto *item = itemOf(chosen.item)) {
                    executor_.spawn(activateItem(*item, action));
                  }
                },
            .dismiss =
                [this, ready](const Reported &chosen) {
                  if (ready()) {
                    dismissToast(chosen);
                  }
                }};
  }

  void dismissToast(const Reported &chosen) {
    if (chosen.item.empty()) {
      executor_.spawn(answerStatus(chosen, ::StatusAnswer::DISMISS));
    } else if (auto *item = itemOf(chosen.item)) {
      executor_.spawn(dismissItemStatus(*item, chosen.status.line));
    }
  }

  static constexpr const char *kToast = "toast";
  static constexpr const char *kLockedToast = "locked-toast";

  ui::Popup toastPopup(uint32_t output, std::optional<ui::Element> notice) {
    auto content = toastsView(toasts_, locked_, toastHooks(), model_.measure, std::move(notice));
    auto height = toastsHeight(content, model_.measure, fonts_.growth());
    auto popup = ui::hud(locked_ ? kLockedToast : kToast, std::move(content), kToastWidth, height,
                         locked_ ? ui::HudPlace::LockedToast : ui::HudPlace::Toast,
                         {model_.lifetime.token(),
                          [] { base::logError("The toast closed without being answered."); }});
    popup.title = "Toast";
    popup.padding = kPadding;
    popup.colors = surfaceColors_;
    popup.focusOn = firstControl(toasts_);
    popup.intercept = [this, output](const window::Event &event) {
      if (event.kind == window::Input::kFocused || event.kind == window::Input::kUnfocused) {
        toastFocused_ = event.kind == window::Input::kFocused;
      } else if (event.kind == window::Input::kKey &&
                 event.key == static_cast<uint16_t>(::Key::ESCAPE) &&
                 event.keyAction == static_cast<uint8_t>(::KeyAction::PRESS)) {
        if (auto *host = hostOf(output).popup(kToast)) {
          if (const auto *toast = toastAt(toasts_, host->tree().focus())) {
            dismissToast(toast->reported);
          }
        }
        return true;
      }
      return false;
    };
    return popup;
  }

  // Gives the toast the keyboard, on the first button of the newest.
  base::Task focusToast() {
    Work held(*this);
    closeSurface();
    auto *host = hostOf(barFor(toastOutput_)).popup(kToast);
    if (!host || !co_await host->window().activate() || !running_) {
      co_return;
    }
    host = hostOf(barFor(toastOutput_)).popup(kToast);
    if (!host || toasts_.empty()) {
      co_return;
    }
    if (const auto *first = host->tree().find(firstControl(toasts_))) {
      host->tree().focusOn(first->id);
      host->invalidate();
    }
  }

  // Which applications a person lets interrupt, system.panel.interrupt, which each is added to the
  // first time it does, so that Settings lists it. The compositor follows it for windows' statuses.
  static constexpr const char *kInterrupt = "interrupt";

  const settings::Value *interrupters() const {
    const auto *value = panel_ ? panel_->get(kInterrupt) : nullptr;
    return value && value->isObject() ? value : nullptr;
  }

  bool letsInterrupt(const std::string &application) const {
    const auto *listed = interrupters();
    const auto *allowed = listed && !application.empty() ? listed->find(application) : nullptr;
    return !allowed || !allowed->isBoolean() || allowed->asBoolean();
  }

  void keepInterrupter(const std::string &application) {
    const auto *listed = interrupters();
    if (application.empty() || !panel_ || (listed && listed->find(application))) {
      return;
    }
    auto programs = listed ? listed->asObject() : settings::Value::Object();
    programs.emplace_back(application, settings::Value(true));
    settings::Diagnostic error;
    if (!panel_->set(kInterrupt, settings::Value(std::move(programs)), error) ||
        !panel_->save(error)) {
      base::logError("Could not save %s.%s: %s", kPanelDomain, kInterrupt, error.format().c_str());
    }
  }

  // Tells the compositor where the workspace buttons are on `output`'s bar, so a window dragged
  // onto one goes to that workspace, whenever a new layout of the bar has moved them. One call at a
  // time for each bar, and then the latest, as a slider's moves are sent.
  void reportTargets(uint32_t output) {
    auto &host = hostOf(output);
    auto &sending = targets_[output];
    auto height = static_cast<float>(host.window().configuration().height);
    std::vector<window::WorkspaceTarget> targets;
    for (const auto &[workspace, area] : model_.workspaceTargets(host.tree(), height)) {
      auto left = static_cast<uint32_t>(std::lround(std::max(0.0f, area.x)));
      auto right = static_cast<uint32_t>(std::lround(std::max(0.0f, area.x + area.width)));
      targets.push_back(
          {workspace,
           {static_cast<int32_t>(left), 0, right - left, static_cast<uint32_t>(height)}});
    }
    if (targets == sending.wanted) {
      return;
    }
    sending.wanted = std::move(targets);
    if (!sending.busy) {
      executor_.spawn(sendTargets(output));
    }
  }
  base::Task sendTargets(uint32_t output) {
    Work held(*this);
    auto &sending = targets_[output];
    sending.busy = true;
    while (running_ && sending.sent != sending.wanted) {
      auto next = sending.wanted;
      if (!co_await hostOf(output).window().setWorkspaceTargets(next)) {
        break;
      }
      sending.sent = std::move(next);
    }
    sending.busy = false;
  }

  // Asks the compositor for the current window's menu, hanging below the button that shows it.
  base::Task openCurrentMenu() {
    Work held(*this);
    const auto *button = hostOf(barFor(currentOutput_)).tree().find("current");
    if (!compositorClient_ || !button) {
      co_return;
    }
    auto request = compositorClient_->currentMenuRequest();
    request.setLeft(static_cast<int32_t>(button->bounds.x));
    request.setWidth(static_cast<uint32_t>(button->bounds.width));
    auto answered = co_await request.send();
    if (running_ && !answered.ok() && answered.status() != SystemCallError::kNotFound) {
      base::logError("Opening the current window's menu failed with %ld.",
                     static_cast<long>(answered.status()));
    }
  }

  enum class Change { kShow, kCreate, kRename, kDelete, kReset, kMove };

  // Asks the compositor to change the workspaces, moving one to `output` for kMove. What changed
  // comes back through followWorkspaces, so only a failure is handled here.
  base::Task changeWorkspace(Change change, uint32_t identifier, uint32_t output = 0) {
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
    case Change::kMove: {
      auto request = compositorClient_->moveWorkspaceRequest();
      request.setWorkspace(identifier);
      request.setOutput(output);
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

    auto connection = co_await reachPower();
    if (!connection) {
      status_ = "No power service";
      invalidate();
      co_return;
    }

    // Returns only on failure, so the code after this is the failure path. See services/power.md.
    long error = 0;
    if (restarting) {
      auto request = connection->power.restartRequest();
      request.setReason("requested from the desktop");
      error = static_cast<long>((co_await request.send()).status());
    } else {
      auto request = connection->power.shutdownRequest();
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

  // Returns once the machine has woken, or with why it did not sleep. See services/power.md.
  // Locks the session through the Lock service, as Super+L does. See services/lock.md.
  base::Task lockSession() {
    Work held(*this);
    closeSurface();

    auto opened = co_await base::openService(executor_, "lock");
    if (!opened.ok()) {
      status_ = "No lock service";
      invalidate();
      co_return;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Lock::kInterfaceId);
    rpc::Lock::Client lock(transport);
    transport.start();
    auto answered = co_await lock.lockRequest().send();
    transport.close();
    if (!answered.ok() && running_) {
      status_ = "The session could not be locked";
      invalidate();
    }
  }

  base::Task suspendMachine() {
    Work held(*this);
    closeSurface();

    auto connection = co_await reachPower();
    if (!connection) {
      status_ = "No power service";
      invalidate();
      co_return;
    }

    auto request = connection->power.suspendRequest();
    request.setReason("requested from the desktop");
    auto answered = co_await request.send();
    auto error = answered.status();
    if (!running_) {
      co_return;
    }
    if (error == SystemCallError::kSuccess) {
      if (answered.results().getWoken().getFailed()) {
        status_ = "A device did not wake";
        invalidate();
      }
      co_return;
    }

    base::logError("Sleeping failed (%ld).", static_cast<long>(error));
    status_ =
        (error == SystemCallError::kNoCall) ? "This computer cannot sleep" : "Could not sleep";
    invalidate();
  }

  // Super+Alt+1, 2 and 3: the picture the compositor gives, saved as a PNG on a thread of its own,
  // since compressing one takes a while. See apps/shell/README.md#screenshots.
  base::Task takeScreenshot(::ScreenshotSubject subject) {
    Work held(*this);
    if (!compositorClient_) {
      co_return;
    }
    auto request = compositorClient_->screenshotRequest();
    request.setSubject(subject);
    auto answered = co_await request.send();
    if (!running_) {
      co_return;
    }
    auto status = answered.status();
    // A person who thought better of a selection, or is drawing one already, need not be told.
    if (status == SystemCallError::kInterrupted || status == SystemCallError::kBusy) {
      co_return;
    }
    if (!answered.ok()) {
      if (status != SystemCallError::kNotFound) {
        base::logError("A screenshot could not be taken (%ld).", static_cast<long>(status));
      }
      status_ = status == SystemCallError::kNotFound ? "No window to take a screenshot of"
                                                     : "Could not take the screenshot";
      invalidate();
      co_return;
    }

    // Named for when it was taken rather than when it was written.
    auto now = std::time(nullptr);
    std::tm when{};
    (void)localtime_r(&now, &when);
    auto results = answered.results();
    screenshots::Picture picture{answered.handles.pages.take(), results.getWidth(),
                                 results.getHeight(), results.getStride(),
                                 window::primariesOf(results.getColor())};
    const auto *home = std::getenv("HOME");
    base::Delivery<screenshots::Saved> delivery(executor_);
    std::thread writer(
        [picture = std::move(picture),
         folder = screenshots::folderOf(screenshotFolder_, home ? home : ""), when,
         sender = delivery.sender()] { sender(screenshots::save(picture, folder, when)); });
    auto saved = co_await delivery;
    writer.join();
    if (!running_) {
      co_return;
    }
    if (!saved || saved->error) {
      base::logError("A screenshot could not be saved: %s.",
                     std::strerror(saved ? saved->error : EIO));
      status_ = "Could not save the screenshot";
      invalidate();
      co_return;
    }
    base::logInfo("Saved %s.", saved->path.c_str());
    notify(kScreenshotNotice);
  }

  // The notification that a screenshot was saved, which `notice_` names as it names an item's.
  static constexpr const char *kScreenshotNotice = "screenshot";

  // The notification an item's announcement shows, as a key's change of a level does: its notice,
  // at the right under the bar, until kNoticeTime after the last announcement. While the toast is
  // there, it is the toast's last row. See apps/shell/README.md#notifications.
  static constexpr auto kNoticeTime = std::chrono::milliseconds(1500);
  static constexpr float kNoticeWidth = 240;

  void notify(const std::string &service) {
    notice_ = service;
    noticeOutput_ = barFor(currentOutput_);
    noticeUntil_ = std::chrono::steady_clock::now() + kNoticeTime;
    if (!noticing_) {
      noticing_ = true;
      executor_.spawn(hideNotice());
    }
    invalidate();
  }

  base::Task hideNotice() {
    Work held(*this);
    while (running_ && notice_) {
      auto now = std::chrono::steady_clock::now();
      if (now >= noticeUntil_) {
        notice_.reset();
        invalidate();
        break;
      }
      noticeTimer_.setAfter(
          std::chrono::duration_cast<std::chrono::microseconds>(noticeUntil_ - now));
      if (co_await base::Awaitable(executor_, noticeTimer_.handle()) != SystemCallError::kSuccess) {
        break;
      }
    }
    noticing_ = false;
  }

  // What the notification showing on `output` holds, if one is.
  std::optional<ui::Element> noticeContent(uint32_t output) {
    if (!notice_ || noticeOutput_ != output) {
      return std::nullopt;
    }
    if (*notice_ == kScreenshotNotice) {
      return ui::row(
          "notice",
          {ui::icon("glyph", ui::Icon::File, "Screenshot"), ui::label("text", "Screenshot saved")},
          {.gap = 10});
    }
    const auto *item = itemOf(*notice_);
    return item ? std::optional(noticeView(*item, model_.measure, itemPicture(*item)))
                : std::nullopt;
  }

  // A row of a control's height, which grows with the text.
  ui::Popup noticePopup(ui::Element content) {
    auto popup =
        ui::hud("notice", std::move(content), kNoticeWidth, 22 + fonts_.growth() + 2 * kPadding,
                ui::HudPlace::Notification, {model_.lifetime.token(), [this] {
                                               notice_.reset();
                                               invalidate();
                                             }});
    popup.title = "Notification";
    popup.padding = kPadding;
    popup.colors = surfaceColors_;
    popup.interactive = false;
    return popup;
  }

  // The items services publish on the bar: every `bar.` name the system's manifests declare,
  // each followed from its own connection. See library/bar/README.md.
  //
  // Shared, so a call keeps the connection it was made on while followItem replaces it after the
  // service ended: a call still waiting when its client is destroyed would resume into it.
  struct Connection {
    Connection(base::Executor &executor, base::Channel channel)
        : transport(executor, std::move(channel), rpc::BarItem::kInterfaceId), client(transport) {
      transport.start();
    }

    base::rpc::Client transport;
    rpc::BarItem::Client client;
  };

  void followItems() {
    for (const auto &service : catalog_.barItems()) {
      items_.push_back(std::make_unique<Item>(service.name));
      items_.back()->interrupts = service.interrupts;
      executor_.spawn(followItem(*items_.back()));
    }
  }

  Item *itemOf(std::string_view service) {
    for (auto &item : items_) {
      if (item->service == service) {
        return item.get();
      }
    }
    return nullptr;
  }

  std::shared_ptr<Connection> connectionOf(const Item &item) {
    auto found = connections_.find(item.service);
    return found == connections_.end() ? nullptr : found->second;
  }

  // Follows an item while its service runs. A service that ends after answering is opened again,
  // which starts it again (see library/loader.md#when-a-service-ends); one that cannot be opened,
  // ends before it answers, or fails a call while it runs, is taken off the bar.
  base::Task followItem(Item &item) {
    Work held(*this);
    while (running_) {
      auto opened = co_await base::openService(executor_, item.service.c_str());
      if (!running_) {
        co_return;
      }
      if (!opened.ok()) {
        base::logError("Could not open the bar item %s (%ld).", item.service.c_str(),
                       static_cast<long>(opened.status()));
        hideItem(item);
        co_return;
      }

      // Replacing any connection whose service ended, which calls still waiting on it keep.
      auto connection = std::make_shared<Connection>(executor_, opened.handles.service.take());
      connections_[item.service] = connection;
      uint64_t generation = 0;
      while (running_) {
        auto request = connection->client.stateRequest();
        request.setSince(generation);
        auto answered = co_await request.send();
        if (!running_) {
          co_return;
        }
        if (!answered.ok()) {
          if (generation && base::connectionLost(connection->transport)) {
            base::logInfo("The service behind the bar item %s ended; opening it again.",
                          item.service.c_str());
            break;
          }

          base::logError("Following the bar item %s failed with %ld.", item.service.c_str(),
                         static_cast<long>(answered.status()));
          hideItem(item);
          co_return;
        }
        generation = answered.results().getGeneration();
        receive(item, bar::read(answered.results().getState()));
      }
    }
  }

  void hideItem(Item &item) {
    item.state.shown = false;
    closeItemSurface(item);
    gatherStatuses();
    invalidate();
  }

  // The items applications put on the bar, as the compositor hands them over
  // (Compositor.nextBarItem), each followed until its channel closes. See
  // library/bar/README.md#items-of-applications.
  base::Task followApplicationItems() {
    Work held(*this);
    while (running_) {
      auto answered = co_await compositorClient_->nextBarItemRequest().send();
      if (!running_) {
        co_return;
      }
      if (!answered.ok()) {
        base::logError("Taking the items applications put on the bar failed with %ld.",
                       static_cast<long>(answered.status()));
        co_return;
      }
      auto &item = applicationItem(answered.results().getApplication().cStr());
      item.session = answered.results().getSession();
      item.interrupts = answered.results().getInterrupts();
      auto connection = std::make_shared<Connection>(executor_, answered.handles.item.take());
      connections_[item.service] = connection;
      executor_.spawn(followApplicationItem(item, std::move(connection)));
    }
  }

  // An item for an application, as the Loader names it: one of its items that has left the bar,
  // which is kept hidden for the next, or a new one, numbered among its others. Its name and
  // bundle are found again each time.
  Item &applicationItem(const std::string &application) {
    size_t count = 0;
    Item *free = nullptr;
    for (auto &each : items_) {
      if (each->application == application) {
        ++count;
        if (!free && !connections_.contains(each->service)) {
          free = each.get();
        }
      }
    }
    if (!free) {
      items_.push_back(
          std::make_unique<Item>("app:" + keyOf(application) + ":" + std::to_string(count)));
      free = items_.back().get();
      free->application = application;
    }
    auto &item = *free;
    item.reported = false;
    item.state = {};
    item.label = catalog_.titleOf(application);
    item.bundle.clear();
    auto leaf = application.substr(application.rfind('/') + 1);
    for (const auto &bundle : catalog_.bundles()) {
      if (item.bundle.empty() && application == bundle + '/' + leaf) {
        item.bundle = bundle;
      }
    }
    // A new item may come from a newer bundle, whose pictures may have changed.
    if (!item.bundle.empty()) {
      std::erase_if(itemPictures_, [&](const auto &picture) {
        return picture.first.starts_with(item.bundle + '/');
      });
    }
    return item;
  }

  base::Task followApplicationItem(Item &item, std::shared_ptr<Connection> connection) {
    Work held(*this);
    uint64_t generation = 0;
    while (running_) {
      auto request = connection->client.stateRequest();
      request.setSince(generation);
      auto answered = co_await request.send();
      if (!running_) {
        co_return;
      }
      if (!answered.ok()) {
        if (!base::connectionLost(connection->transport)) {
          base::logError("Following the bar item of %s failed with %ld.", item.application.c_str(),
                         static_cast<long>(answered.status()));
        }
        connections_.erase(item.service);
        hideItem(item);
        co_return;
      }
      generation = answered.results().getGeneration();
      receive(item, bar::read(answered.results().getState()));
    }
  }

  // Shows what an item reported: its icon, the popup open for it, its status, and its notice if it
  // announced. A popup the item no longer offers closes.
  void receive(Item &item, bar::State state) {
    if (!item.application.empty()) {
      state = forApplication(std::move(state), item.label);
    }
    // In the unit the compositor gives a window's in, since the two are ordered together.
    auto heard = std::chrono::duration_cast<std::chrono::microseconds>(
        base::MonotonicClock::now().time_since_epoch());
    if (item.receive(std::move(state), static_cast<uint64_t>(heard.count()))) {
      notify(item.service);
    }
    gatherStatuses();
    const auto &now = item.state;
    if (shownItem_ == item.service && shown_) {
      auto offered = now.shown && ((shown_ == Surface::Menu && now.menu(shownMenu_)) ||
                                   (shown_ == Surface::Level && now.popup == bar::Popup::Level));
      if (!offered && shown_ != Surface::Form) {
        closeSurface();
      }
    }
    if (notice_ == item.service && !now.shown) {
      notice_.reset();
    }
    if (item.service == kCrashItem) {
      asleep_.invalidate();
    }
    invalidate();
    startItemSmoke();
  }

  void closeItemSurface(const Item &item) {
    if (shown_ && (shownItem_ == item.service || form_.service == item.service)) {
      closeSurface();
    }
  }

  // The icon was pressed: its first menu or its slider opens, or the item acts.
  void pressItem(Item &item) {
    const auto &state = item.state;
    switch (state.popup) {
    case bar::Popup::None:
      return;
    case bar::Popup::Action:
      closeSurface();
      executor_.spawn(activateItem(item, {}));
      return;
    case bar::Popup::Menus:
      if (state.menus.empty()) {
        return;
      }
      shownItem_ = item.service;
      shownMenu_ = state.menus.front().identifier;
      openSurface(Surface::Menu);
      break;
    case bar::Popup::Level:
      shownItem_ = item.service;
      shownMenu_.clear();
      openSurface(Surface::Level);
      break;
    }
    executor_.spawn(itemOpened(item, shownMenu_));
  }

  // Tells the item which of its menus it showed, or with no menu, that its slider opened.
  base::Task itemOpened(Item &item, std::string menu) {
    Work held(*this);
    if (auto connection = connectionOf(item)) {
      auto request = connection->client.openedRequest();
      request.setMenu(menu.c_str());
      auto answered = co_await request.send();
      if (running_ && !answered.ok()) {
        base::logError("Telling the bar item %s it opened failed with %ld.", item.service.c_str(),
                       static_cast<long>(answered.status()));
      }
    }
  }

  // An entry of the item's menu was chosen: one opening another menu shows it in place, and an
  // action is sent, the menu closing first unless the entry stays.
  void chooseEntry(Item &item, const bar::Entry &entry) {
    if (entry.kind == bar::Entry::Kind::Menu) {
      shownMenu_ = entry.menu;
      openSurface(Surface::Menu);
      executor_.spawn(itemOpened(item, entry.menu));
      return;
    }
    if (!item.application.empty() && entry.identifier.starts_with(kShellEntry)) {
      if (entry.identifier == kHideEntry) {
        closeSurface();
        hideFromBar(item);
      }
      return;
    }
    if (entry.kind == bar::Entry::Kind::Copy) {
      executor_.spawn(copyEntry(entry.value, entry.stays));
      return;
    }
    if (entry.kind == bar::Entry::Kind::Link) {
      if (!entry.stays) {
        closeSurface();
      }
      executor_.spawn(openLink(entry.value));
      return;
    }
    if (!entry.stays) {
      closeSurface();
    }
    executor_.spawn(activateItem(item, entry.identifier));
  }

  base::Task activateItem(Item &item, std::string entry) {
    Work held(*this);
    auto connection = connectionOf(item);
    if (!connection) {
      co_return;
    }
    // A window an application opens for what was chosen, such as a file dialog, takes the focus, as
    // one the launcher opens does (services/windows.md, Activation).
    if (item.session) {
      auto allowing = compositorClient_->allowActivationRequest();
      allowing.setSession(item.session);
      auto allowed = co_await allowing.send();
      if (!running_) {
        co_return;
      }
      if (!allowed.ok()) {
        base::logWarning("%s may not bring a window forward for its bar item: %ld.",
                         item.application.c_str(), static_cast<long>(allowed.status()));
      }
    }
    auto request = connection->client.activateRequest();
    request.setEntry(entry.c_str());
    auto answered = co_await request.send();
    if (!running_) {
      co_return;
    }
    if (!answered.ok()) {
      base::logError("The bar item %s could not do %s (%ld).", item.service.c_str(),
                     entry.empty() ? "what its icon does" : entry.c_str(),
                     static_cast<long>(answered.status()));
      status_ = "Could not do that";
      invalidate();
      co_return;
    }
    auto form = bar::read(answered.results().getForm());
    if (!form.empty() && !item.application.empty()) {
      base::logWarning("The bar item of %s gave a dialog, which an application's item cannot show.",
                       item.application.c_str());
      co_return;
    }
    if (!form.empty()) {
      showForm(item, std::move(form));
    }
  }

  // Puts a copy entry's text on the clipboard, written by the bar's window while the menu it is
  // in has focus, as the compositor requires, and then closes the menu unless the entry stays.
  base::Task copyEntry(std::string text, bool stays) {
    Work held(*this);
    auto revision = surfaceRevision_;
    auto copied = co_await hostOf(surfaceOutput_).window().writeClipboard(text);
    if (!running_) {
      co_return;
    }
    if (!copied) {
      base::logError("Could not copy what a bar item offered.");
      status_ = "Could not copy that";
      invalidate();
    }
    if (!stays && surfaceRevision_ == revision) {
      closeSurface();
    }
  }

  // Opens a link entry's URL as Open.url does, in the application chosen for its scheme.
  base::Task openLink(std::string url) {
    Work held(*this);
    auto opened = co_await base::openService(executor_, "open");
    if (!running_) {
      co_return;
    }
    auto status = opened.status();
    if (opened.ok()) {
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Open::kInterfaceId);
      rpc::Open::Client broker(transport);
      transport.start();
      auto request = broker.urlRequest();
      request.setUrl(url.c_str());
      auto answer = co_await request.send();
      status = answer.status();
      transport.stop();
    }
    if (!running_ || status == SystemCallError::kSuccess || status == SystemCallError::kCanceled) {
      co_return;
    }
    base::logError("Could not open %s (%ld).", url.c_str(), static_cast<long>(status));
    status_ = "Could not open that link";
    invalidate();
  }

  // Shows an item's dialog in place of any surface.
  // The crash reporter's entries for a crash (services/crashreporter/item.h), which a window whose
  // program crashed offers too: whether it has details to show, showing them, and dismissing it.
  static constexpr std::string_view kCrashItem = "bar.crashreporter";
  static std::string crashEntry(const char *action, uint64_t crash) {
    return std::string(action) + "-" + std::to_string(crash);
  }

  bool hasDetails(uint64_t crash) {
    const auto *item = itemOf(kCrashItem);
    auto details = crashEntry("details", crash);
    return item && item->reported &&
           std::ranges::any_of(item->state.menus, [&](const bar::Menu &menu) {
             return std::ranges::contains(menu.entries, details, &bar::Entry::identifier);
           });
  }

  void showDetails(uint64_t crash) {
    if (auto *item = itemOf(kCrashItem)) {
      executor_.spawn(activateItem(*item, crashEntry("details", crash)));
    }
  }

  // Answers once the program that crashed has ended.
  base::Async<bool> dismissCrash(uint64_t crash) {
    auto *item = itemOf(kCrashItem);
    auto connection = item ? connectionOf(*item) : nullptr;
    if (!connection) {
      co_return false;
    }
    auto request = connection->client.activateRequest();
    request.setEntry(crashEntry("dismiss", crash).c_str());
    co_return (co_await request.send()).ok();
  }

  void showForm(Item &item, bar::Form form) {
    closeSurface();
    form_.reset(item.service, std::move(form));
    shownItem_.clear();
    openSurface(Surface::Form);
  }

  void submitForm() {
    auto *item = itemOf(form_.service);
    if (!item || !form_.valid()) {
      return;
    }
    auto values = form_.values();
    form_.busy = true;
    invalidate();
    executor_.spawn(submitItem(*item, form_.form.identifier, std::move(values), surfaceRevision_));
  }

  // Sends a submission. The answer closes the dialog or replaces it, if it is still the one
  // submitted; closing it meanwhile leaves the item to finish.
  base::Task submitItem(Item &item, std::string identifier, std::vector<bar::Value> values,
                        uint64_t revision) {
    Work held(*this);
    auto connection = connectionOf(item);
    if (!connection) {
      co_return;
    }
    auto request = connection->client.submitRequest();
    request.setForm(identifier.c_str());
    bar::write(values, request.initValues(static_cast<unsigned>(values.size())));
    for (auto &value : values) {
      std::ranges::fill(value.text, '\0');
    }
    auto answered = co_await request.send();
    if (!running_ || shown_ != Surface::Form || surfaceRevision_ != revision) {
      co_return;
    }
    if (!answered.ok()) {
      base::logError("The bar item %s refused a submission (%ld).", item.service.c_str(),
                     static_cast<long>(answered.status()));
      form_.busy = false;
      form_.form.message = "Could not do that";
      invalidate();
      co_return;
    }
    auto next = bar::read(answered.results().getForm());
    if (next.empty()) {
      closeSurface();
      co_return;
    }
    // In place, keeping the dialog open, with focus on its first field again, since a disabled
    // field lost it while the submission was answered.
    form_.reset(item.service, std::move(next));
    invalidate();
    if (auto *dialog = hostOf(surfaceOutput_).popup(formId());
        dialog && dialog->tree().focus().empty()) {
      dialog->tree().key(ui::Key::Tab);
    }
  }

  std::string formId() const { return "form:" + form_.service + ":" + form_.form.identifier; }

  // The slider moved, a toggle changed or a choice was selected: the change is sent, after any
  // being sent.
  void levelMoved(Item &item) {
    item.unsentLevel = item.level.get();
    sendChanges(item);
  }

  void toggled(Item &item, const std::string &toggle) {
    auto on = item.toggle(toggle).get();
    std::erase_if(item.unsentToggles, [&](const auto &each) { return each.first == toggle; });
    item.unsentToggles.emplace_back(toggle, on);
    item.touched.insert(toggle);
    sendChanges(item);
  }

  void chose(Item &item) {
    item.unsentChoice = item.chosen.get();
    item.choiceTouched = true;
    sendChanges(item);
  }

  void sendChanges(Item &item) {
    invalidate();
    if (!item.sending) {
      item.sending = true;
      executor_.spawn(sendItemChanges(item));
    }
  }

  // One call at a time, the latest level first, since a toggle or choice still waiting was chosen
  // after it, then the toggles, then the choice; then the state is read again, since what was heard
  // meanwhile is behind the controls.
  base::Task sendItemChanges(Item &item) {
    Work held(*this);
    auto connection = connectionOf(item);
    while (running_ && connection &&
           (item.unsentLevel || !item.unsentToggles.empty() || item.unsentChoice)) {
      SystemCallError status;
      if (item.unsentLevel) {
        auto request = connection->client.setLevelRequest();
        request.setValue(*item.unsentLevel);
        item.unsentLevel.reset();
        status = (co_await request.send()).status();
      } else if (!item.unsentToggles.empty()) {
        auto [toggle, on] = item.unsentToggles.front();
        item.unsentToggles.erase(item.unsentToggles.begin());
        auto request = connection->client.setToggleRequest();
        request.setToggle(toggle.c_str());
        request.setOn(on);
        status = (co_await request.send()).status();
      } else {
        auto choice = std::move(*item.unsentChoice);
        item.unsentChoice.reset();
        auto request = connection->client.chooseRequest();
        request.setChoice(choice.c_str());
        status = (co_await request.send()).status();
      }
      if (status != SystemCallError::kSuccess) {
        base::logError("Changing the bar item %s failed with %ld.", item.service.c_str(),
                       static_cast<long>(status));
        item.unsentLevel.reset();
        item.unsentToggles.clear();
        item.unsentChoice.reset();
        break;
      }
    }
    item.sending = false;
    item.touched.clear();
    item.choiceTouched = false;
    if (running_ && connection) {
      // Since 0 reads now, even while the follower's call waits on this connection.
      auto answered = co_await connection->client.stateRequest().send();
      if (running_ && !item.sending && answered.ok()) {
        receive(item, bar::read(answered.results().getState()));
      }
    }
  }

  // The order system.panel.items gives the items in.
  static constexpr const char *kItemOrder = "items";

  void readOrder() {
    order_.clear();
    const auto *value = panel_ ? panel_->get(kItemOrder) : nullptr;
    if (value && value->isArray()) {
      for (const auto &each : value->asArray()) {
        if (each.isString()) {
          order_.push_back(each.asString());
        }
      }
    }
  }

  // The items system.panel.hidden leaves off the bar, named as system.panel.items names them, which
  // Hide from the Bar adds an application's item to.
  static constexpr const char *kHiddenItems = "hidden";

  void readHidden() {
    hidden_.clear();
    const auto *value = panel_ ? panel_->get(kHiddenItems) : nullptr;
    if (value && value->isArray()) {
      for (const auto &each : value->asArray()) {
        if (each.isString()) {
          hidden_.push_back(each.asString());
        }
      }
    }
    for (auto &item : items_) {
      if (hidden(*item)) {
        closeItemSurface(*item);
      }
    }
    gatherStatuses();
  }

  bool hidden(const Item &item) const {
    return std::ranges::find(hidden_, item.named()) != hidden_.end();
  }

  void hideFromBar(Item &item) {
    if (hidden(item)) {
      return;
    }
    settings::Diagnostic error;
    settings::Value::Array list;
    for (const auto &each : hidden_) {
      list.emplace_back(each);
    }
    list.emplace_back(item.named());
    if (!panel_ || !panel_->set(kHiddenItems, settings::Value(std::move(list)), error) ||
        !panel_->save(error)) {
      base::logError("Could not save %s.%s: %s", kPanelDomain, kHiddenItems,
                     error.format().c_str());
      status_ = "Could not hide that";
    }
    readHidden();
    invalidate();
  }

  // An item's picture, or null for the generic one: for a service's item, one of a set's file in
  // /Desktop/Icons, named without a directory, and for an application's, the one it drew, one of
  // its bundle's own set, or the application's icon.
  std::shared_ptr<const drawing::Icon> itemPicture(const Item &item) {
    const auto &icon = item.state.icon;
    if (!item.application.empty()) {
      auto picture = icon.side ? drawnPicture(item) : nullptr;
      if (!picture && !item.bundle.empty() && !icon.name.empty()) {
        picture = setPicture(item.bundle + '/' + applications::kBundleIcons, icon.name);
      }
      return picture ? picture : iconOfProgram(item.application);
    }
    if (icon.set.empty() || icon.set.find('/') != std::string::npos || icon.set.starts_with(".")) {
      return nullptr;
    }
    return setPicture("/Desktop/Icons/" + icon.set, icon.name);
  }

  // The picture an application's item drew, made again when it draws another.
  std::shared_ptr<const drawing::Icon> drawnPicture(const Item &item) {
    const auto &icon = item.state.icon;
    auto &drawn = drawnPictures_[item.service];
    if (drawn.pixels != icon.pixels) {
      drawn.pixels = icon.pixels;
      drawn.picture = nullptr;
      const drawing::Picture picture = {icon.side, icon.side, icon.pixels};
      auto bytes = drawing::Icons::pictured("item", SkSize::Make(16, 16), {&picture, 1});
      if (auto set = bytes.empty() ? nullptr : drawing::Icons::copy(bytes)) {
        if (auto found = set->find("item")) {
          drawn.picture = std::make_shared<const drawing::Icon>(std::move(*found));
        }
      }
    }
    return drawn.picture;
  }

  // The picture `name` of the icon set at `path`, or null.
  std::shared_ptr<const drawing::Icon> setPicture(const std::string &path,
                                                  const std::string &name) {
    auto key = path + '/' + name;
    auto found = itemPictures_.find(key);
    if (found == itemPictures_.end()) {
      std::shared_ptr<const drawing::Icon> picture;
      struct stat about{};
      if (::stat(path.c_str(), &about) == 0) {
        if (auto set = drawing::Icons::openPath(path)) {
          if (auto each = set->find(name)) {
            picture = std::make_shared<const drawing::Icon>(std::move(*each));
          }
        }
      }
      found = itemPictures_.emplace(std::move(key), std::move(picture)).first;
    }
    return found->second;
  }

  // The icons of the items on the bar, in order.
  std::vector<ui::Element> itemIcons() {
    std::vector<ui::Element> icons;
    for (auto *item : ordered(items_, order_)) {
      if (!item->shown() || hidden(*item)) {
        continue;
      }
      auto status = std::ranges::find(model_.statuses, item->service, &Reported::item);
      icons.push_back(itemIcon(*item, {model_.lifetime.token(), [this, item] { pressItem(*item); }},
                               itemPicture(*item),
                               status == model_.statuses.end() ? "" : lineOf(status->status)));
    }
    return icons;
  }

  // A smoke run naming an item opens its popup once it is on the bar and the bar is drawn, then
  // chooses the entry it names once that is enabled, and stops once what that shows is drawn.
  void startItemSmoke() {
    if (smokeItem_.empty() || !presented_ || smokeOpened_) {
      return;
    }
    auto *item = itemOf(smokeItem_);
    if (item && item->shown()) {
      smokeOpened_ = true;
      pressItem(*item);
    }
  }

  void itemDrawn(Surface kind) {
    if (smokeItem_.empty()) {
      return;
    }
    auto *item = itemOf(smokeItem_);
    if (kind == Surface::Form || smokeEntry_.empty()) {
      base::logInfo("The bar item %s's %s is drawn.", smokeItem_.c_str(),
                    kind == Surface::Form ? "dialog" : "popup");
      stop();
      return;
    }
    if (smokeChosen_ || !item || kind != Surface::Menu) {
      return;
    }
    if (const auto *menu = item->state.menu(shownMenu_)) {
      for (const auto &entry : menu->entries) {
        if (entry.identifier == smokeEntry_ && entry.enabled) {
          smokeChosen_ = true;
          chooseEntry(*item, entry);
          return;
        }
      }
    }
  }

  // The emoji picker, which types what is chosen into the window it opened over, beside its caret.
  // See emoji.md.
  void togglePicker() {
    if (pickerOpen_) {
      closePicker();
    } else {
      openPicker();
    }
  }

  void openPicker() {
    closeSurface();
    closeLauncher();
    picker_.open();
    pickerOpen_ = true;
    pickerOutput_ = barFor(activeOutput_);
    invalidate();
  }

  void closePicker() {
    if (pickerOpen_) {
      pickerOpen_ = false;
      invalidate();
    }
  }

  base::Task insertText(std::string text) {
    Work held(*this);
    if (!compositorClient_) {
      co_return;
    }
    auto request = compositorClient_->insertTextRequest();
    request.setText(text);
    auto answered = co_await request.send();
    if (running_ && !answered.ok()) {
      status_ = answered.status() == SystemCallError::kNotFound ? "No window to type in"
                                                                : "Could not type the emoji";
      invalidate();
    }
  }

  // The launcher: a tree of menus and actions, searched as it is typed in, shown as a HUD surface
  // the compositor places. See apps/shell/launcher.md.

  void toggleLauncher() {
    if (launcherOpen_) {
      closeLauncher();
    } else {
      openLauncher();
    }
  }

  // Opens the launcher at the top, or at the top level's menu `at` names, as Super+Shift+V opens it
  // at the clipboard's history; already open, it goes there.
  void openLauncher(std::string_view at = {}) {
    if (launcherOpen_) {
      launcher_.reset(at);
      invalidate();
      return;
    }
    closeSurface();
    closePicker();
    // The current window's commands are asked for each time, since they change as it is used.
    if (windowMenu_) {
      windowMenu_.reset();
    }
    rebuildLauncher();
    if (at.empty()) {
      launcher_.reset();
    } else {
      launcher_.reset(at);
    }
    launcherOpen_ = true;
    launcherOutput_ = barFor(activeOutput_);
    invalidate();
    executor_.spawn(findWindowCommands());
    executor_.spawn(followClipboard(++clipboardEpoch_));
  }

  // The clipboard's history, as the Clipboard menu, followed while the launcher is open and
  // forgotten once it closes. See apps/shell/launcher.md#the-clipboard-menu.
  base::Task followClipboard(uint64_t epoch) {
    Work held(*this);
    if (!compositorClient_) {
      co_return;
    }
    uint64_t since = 0;
    while (running_ && launcherOpen_ && (epoch == clipboardEpoch_)) {
      auto request = compositorClient_->clipboardHistoryRequest();
      request.setSince(since);
      auto answered = co_await request.send();
      if (!running_ || !launcherOpen_ || (epoch != clipboardEpoch_)) {
        co_return;
      }
      if (!answered.ok()) {
        base::logWarning("Reading the clipboard's history failed with %ld.",
                         static_cast<long>(answered.status()));
        co_return;
      }
      auto results = answered.results();
      since = results.getGeneration();
      clipboardEntries_.clear();
      for (auto entry : results.getEntries()) {
        clipboardEntries_.push_back({entry.getId(), entry.getKind(), entry.getSummary().cStr(),
                                     entry.getWidth(), entry.getHeight(), entry.getCount(),
                                     entry.getApplication().cStr(), entry.getCopied(),
                                     entry.getPinned(), entry.getCurrent(), entry.getTransient()});
      }
      clipboardNow_ = results.getNow();
      rebuildLauncher();
    }
  }

  // What the Clipboard menu shows of an entry: its name, and beside it who copied it and when, or
  // that it is pinned.
  struct ClipboardRow {
    uint64_t id = 0;
    ::ClipboardEntryKind kind = ::ClipboardEntryKind::TEXT;
    std::string summary;
    uint32_t width = 0, height = 0, count = 0;
    std::string application;
    int64_t copied = 0;
    bool pinned = false, current = false, transient = false;
  };

  static std::string clipboardName(const ClipboardRow &entry) {
    switch (entry.kind) {
    case ::ClipboardEntryKind::TEXT:
      return entry.summary.empty() ? "Empty text" : entry.summary;
    case ::ClipboardEntryKind::IMAGE: {
      std::string format = entry.summary;
      for (auto &c : format) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      }
      auto name = format + " image";
      if (entry.width && entry.height) {
        name += ", " + std::to_string(entry.width) + " × " + std::to_string(entry.height);
      }
      return name;
    }
    case ::ClipboardEntryKind::FILES:
      return entry.count > 1 ? entry.summary + " and " + std::to_string(entry.count - 1) +
                                   (entry.count == 2 ? " other" : " others")
                             : entry.summary;
    case ::ClipboardEntryKind::SECRET:
      return "Secret";
    case ::ClipboardEntryKind::OTHER:
      break;
    }
    return entry.summary;
  }

  std::string clipboardDetail(const ClipboardRow &entry) const {
    if (entry.pinned) {
      return "Pinned";
    }
    const auto *program =
        entry.application.empty() ? nullptr : catalog_.forProgram(entry.application);
    auto who = program ? program->name : entry.application.substr(entry.application.rfind('/') + 1);
    auto age = std::max<int64_t>(0, clipboardNow_ - entry.copied);
    auto when = age < 60      ? std::string("now")
                : age < 3600  ? std::to_string(age / 60) + " min"
                : age < 86400 ? std::to_string(age / 3600) + " h"
                              : std::to_string(age / 86400) + (age < 2 * 86400 ? " day" : " days");
    return who.empty() ? when : who + ", " + when;
  }

  // The Clipboard menu: the pinned entries, then the rest newest first, and Clear History.
  // Choosing an entry pastes it into the window the launcher opened over; Ctrl+Shift+P pins or
  // unpins it and Shift+Delete forgets it. Kept out of search from elsewhere, so what was copied is
  // shown only to someone who opens it, and of usage history, since its rows are copies.
  launcher::Item clipboardMenu() {
    launcher::Item menu;
    menu.kind = launcher::Item::Kind::kMenu;
    menu.name = "Clipboard";
    menu.identity = "clipboard";
    menu.keywords = {"copied", "paste", "history"};
    menu.searched = false;
    menu.recorded = false;
    clipboardIcons_.clear();
    auto add = [&](const ClipboardRow &entry) {
      auto identity = "clipboard/" + std::to_string(entry.id);
      auto item = action(clipboardName(entry), identity, {}, false,
                         [this, id = entry.id] { executor_.spawn(useClipboardEntry(id)); });
      item.recorded = false;
      item.shortcut = clipboardDetail(entry);
      if (entry.current) {
        item.checked = true;
        item.radio = true;
      }
      if (!entry.transient && (entry.kind != ::ClipboardEntryKind::SECRET)) {
        item.pin = [this, id = entry.id, pinned = entry.pinned] {
          executor_.spawn(pinClipboardEntry(id, !pinned));
        };
      }
      item.forget = [this, id = entry.id] { executor_.spawn(removeClipboardEntry(id)); };
      if (const auto *program =
              entry.application.empty() ? nullptr : catalog_.forProgram(entry.application)) {
        clipboardIcons_[identity] = iconOf(*program);
      }
      menu.children.push_back(std::move(item));
    };
    for (const auto &entry : clipboardEntries_) {
      if (entry.pinned) {
        add(entry);
      }
    }
    auto pinned = !menu.children.empty();
    auto before = menu.children.size();
    for (const auto &entry : clipboardEntries_) {
      if (!entry.pinned) {
        if (pinned && menu.children.size() == before) {
          menu.children.push_back(launcher::Item::separator());
        }
        add(entry);
      }
    }
    if (clipboardEntries_.empty()) {
      auto none = action("Nothing copied", "clipboard/none", {}, false, {});
      none.enabled = false;
      none.recorded = false;
      menu.children.push_back(std::move(none));
    }
    menu.children.push_back(launcher::Item::separator());
    auto clear = action("Clear History", "clipboard/clear", {"forget"}, true,
                        [this] { executor_.spawn(clearClipboardHistory()); });
    clear.recorded = false;
    clear.enabled = std::ranges::any_of(clipboardEntries_, [](const ClipboardRow &entry) {
      return !entry.pinned && !entry.current;
    });
    menu.children.push_back(std::move(clear));
    return menu;
  }

  base::Task useClipboardEntry(uint64_t id) {
    Work held(*this);
    if (!compositorClient_) {
      co_return;
    }
    auto request = compositorClient_->useClipboardEntryRequest();
    request.setEntry(id);
    request.setPaste(true);
    auto answered = co_await request.send();
    if (running_ && !answered.ok()) {
      status_ = "Could not paste what was copied";
      invalidate();
    }
  }

  base::Task pinClipboardEntry(uint64_t id, bool pinned) {
    Work held(*this);
    if (!compositorClient_) {
      co_return;
    }
    auto request = compositorClient_->pinClipboardEntryRequest();
    request.setEntry(id);
    request.setPinned(pinned);
    auto answered = co_await request.send();
    if (running_ && !answered.ok()) {
      status_ = answered.status() == SystemCallError::kOutOfBounds ? "Unpin a copy to pin another"
                                                                   : "This copy cannot be pinned";
      invalidate();
    }
  }

  base::Task removeClipboardEntry(uint64_t id) {
    Work held(*this);
    if (compositorClient_) {
      auto request = compositorClient_->removeClipboardEntryRequest();
      request.setEntry(id);
      (void)co_await request.send();
    }
  }

  base::Task clearClipboardHistory() {
    Work held(*this);
    if (compositorClient_) {
      (void)co_await compositorClient_->clearClipboardHistoryRequest().send();
    }
  }

  // The current window's commands, as a menu named for its application, which the launcher lists
  // first. See apps/shell/launcher.md#the-current-windows-commands.
  base::Task findWindowCommands() {
    Work held(*this);
    if (!compositorClient_) {
      co_return;
    }
    auto answered = co_await compositorClient_->currentCommandsRequest().send();
    if (!running_ || !launcherOpen_) {
      co_return;
    }
    if (!answered.ok()) {
      base::logWarning("Reading the current window's commands failed with %ld.",
                       static_cast<long>(answered.status()));
      co_return;
    }
    auto results = answered.results();
    auto window = results.getWindow();
    if (!window || results.getCommands().size() == 0) {
      co_return;
    }
    std::string application(results.getApplication().cStr());
    const auto *entry = application.empty() ? nullptr : catalog_.forProgram(application);
    launcher::Item menu;
    menu.kind = launcher::Item::Kind::kMenu;
    menu.name = entry ? entry->name : application.substr(application.rfind('/') + 1);
    menu.identity = "window";
    menu.keywords = {"commands", "window"};
    for (auto command : results.getCommands()) {
      std::string id(command.getId().cStr());
      launcher::Item item;
      item.name = command.getTitle().cStr();
      // Remembered for the application, wherever its windows are.
      item.identity = "window/" + application + "/" + id;
      for (auto keyword : command.getKeywords()) {
        item.keywords.emplace_back(keyword.cStr());
      }
      item.shortcut = command.getKeys().cStr();
      item.enabled = command.getEnabled();
      if (command.getToggle()) {
        item.checked = command.getChecked();
        item.radio = command.getRadio();
      }
      item.destructive = command.getDestructive();
      item.run = [this, window, id] { executor_.spawn(runWindowCommand(window, id)); };
      // In the submenus its menu has.
      launcher::place(menu, std::move(item), command.getMenu().cStr(), command.getSeparated(),
                      "window/" + application + "/");
    }
    windowMenu_ = std::move(menu);
    windowIcon_ = entry ? iconOf(*entry) : nullptr;
    rebuildLauncher();
  }

  // The guide to the keys, shown while a Super key is held alone: the current window's commands
  // that have keys, under its application's name, beside the desktop's own keys. Not over the
  // launcher. See apps/shell/README.md#the-guide-to-the-keys.
  void showGuide() {
    if (launcherOpen_ || pickerOpen_) {
      return;
    }
    guideWanted_ = true;
    guideOutput_ = barFor(activeOutput_);
    executor_.spawn(findGuide());
  }

  void hideGuide() {
    guideWanted_ = false;
    if (guide_) {
      guide_.reset();
      invalidate();
    }
  }

  base::Task findGuide() {
    Work held(*this);
    if (!compositorClient_) {
      co_return;
    }
    // The desktop's keys do not change while the compositor runs, so they are read once.
    if (desktopKeys_.empty()) {
      auto answered = co_await compositorClient_->desktopKeysRequest().send();
      if (!running_) {
        co_return;
      }
      if (!answered.ok()) {
        base::logWarning("Reading the desktop's keys failed with %ld.",
                         static_cast<long>(answered.status()));
      } else {
        for (auto key : answered.results().getKeys()) {
          desktopKeys_.push_back({key.getTitle().cStr(), key.getKeys().cStr(), true});
        }
      }
    }
    auto answered = co_await compositorClient_->currentCommandsRequest().send();
    if (!running_ || !guideWanted_) {
      co_return;
    }
    Guide guide;
    if (answered.ok()) {
      std::string application(answered.results().getApplication().cStr());
      const auto *entry = application.empty() ? nullptr : catalog_.forProgram(application);
      guide.application = entry ? entry->name : application.substr(application.rfind('/') + 1);
      for (auto command : answered.results().getCommands()) {
        if (command.getKeys().size()) {
          guide.window.push_back(
              {command.getTitle().cStr(), command.getKeys().cStr(), command.getEnabled()});
        }
      }
    }
    guide_ = std::move(guide);
    invalidate();
  }

  // Two columns, the window's keys and the desktop's, each a title at the left and its keys at the
  // right, the window's left out when it has none.
  ui::Popup guidePopup() {
    constexpr float kColumn = 296, kGap = 16, kRow = 18;
    auto column = [&](std::string key, const std::string &heading,
                      const std::vector<GuideKey> &keys) {
      std::vector<ui::Element> rows{ui::label("heading", heading, ui::LabelStyle::Heading)};
      for (size_t index = 0; index < keys.size(); ++index) {
        const auto &each = keys[index];
        auto title = ui::label("title", each.title,
                               each.enabled ? ui::LabelStyle::Normal : ui::LabelStyle::Secondary);
        auto written = ui::label("keys", each.keys, ui::LabelStyle::Secondary);
        written.width = ui::content();
        rows.push_back(ui::row("key-" + std::to_string(index),
                               {std::move(title), std::move(written)}, {.gap = 12}));
      }
      auto built = ui::column(std::move(key), std::move(rows), {.gap = 0});
      built.width = kColumn;
      return built;
    };
    std::vector<ui::Element> columns;
    size_t rows = desktopKeys_.size();
    if (!guide_->window.empty()) {
      columns.push_back(column("window", guide_->application, guide_->window));
      rows = std::max(rows, guide_->window.size());
    }
    columns.push_back(column("desktop", "Desktop", desktopKeys_));
    auto count = static_cast<float>(columns.size());
    auto content = ui::row("guide", std::move(columns), {.gap = kGap, .alignTop = true});
    auto popup =
        ui::hud("guide", std::move(content), count * kColumn + (count - 1) * kGap + 2 * kPadding,
                static_cast<float>(rows + 1) * (kRow + fonts_.growth()) + 2 * kPadding,
                ui::HudPlace::Launcher, {model_.lifetime.token(), [this] { hideGuide(); }});
    popup.title = "Keys";
    popup.padding = kPadding;
    popup.colors = surfaceColors_;
    popup.interactive = false;
    return popup;
  }

  // Keyboard hints: a label over each control of the focused window a person could press or type
  // into, read over automation, which typing the label activates or focuses. Super+J shows them and
  // hides them again. See apps/shell/README.md#keyboard-hints.
  void toggleHints() {
    if (hints_ || hintsWanted_) {
      closeHints();
      return;
    }
    if (launcherOpen_) {
      return;
    }
    closeSurface();
    hintsWanted_ = true;
    hintsOutput_ = barFor(activeOutput_);
    executor_.spawn(findHints());
  }

  void closeHints() {
    hintsWanted_ = false;
    if (!hints_) {
      return;
    }
    retire(std::move(hints_->controls));
    hints_.reset();
    invalidate();
  }

  // Lets go of a window's controls once nothing waits on them and their reader has ended.
  void retire(std::shared_ptr<automation::Controls> controls) {
    if (controls) {
      controls->stop();
      retiredControls_.push_back(std::move(controls));
    }
    std::erase_if(retiredControls_, [](const std::shared_ptr<automation::Controls> &each) {
      return each.use_count() == 1 && each->finished();
    });
  }

  // Reads the focused window's controls, or the current window's while the panel has focus, and
  // shows labels over those it can act on, if it offers its controls and has any.
  base::Task findHints() {
    Work held(*this);
    if (!desktopOpened_) {
      desktopOpened_ = co_await desktop_.open() == SystemCallError::kSuccess;
    }
    std::vector<automation::Window> windows;
    if (!running_ || !hintsWanted_ || !desktopOpened_ ||
        co_await desktop_.windows(windows) != SystemCallError::kSuccess || !hintsWanted_) {
      hintsWanted_ = false;
      co_return;
    }
    const automation::Window *target = nullptr;
    for (const auto &window : windows) {
      if (window.focused && window.kind != automation::Kind::Panel &&
          window.kind != automation::Kind::Hud) {
        target = &window;
      }
    }
    for (const auto &window : windows) {
      if (!target && window.current) {
        target = &window;
      }
    }
    base::Channel channel;
    if (!target || !target->automatable ||
        co_await desktop_.automate(target->identifier, channel) != SystemCallError::kSuccess) {
      hintsWanted_ = false;
      co_return;
    }
    auto identifier = target->identifier;
    auto controls = std::make_shared<automation::Controls>(executor_, std::move(channel));
    description::Node tree;
    auto status = co_await controls->get("", tree);
    auto found =
        status == SystemCallError::kSuccess ? hints::hintsFor(tree) : std::vector<hints::Hint>{};
    if (!running_ || !hintsWanted_ || found.empty()) {
      hintsWanted_ = false;
      retire(std::move(controls));
      co_return;
    }
    hintsWanted_ = false;
    hints_ = Hints{identifier, std::move(controls), std::move(found), {}};
    invalidate();
  }

  // A transparent HUD surface over the window, taking the keys, on which the labels are drawn.
  ui::Popup hintsPopup() {
    auto popup = ui::hud("hints", ui::column("labels", {}), 1, 1, ui::HudPlace::Over,
                         {model_.lifetime.token(), [this] { closeHints(); }});
    popup.over = hints_->window;
    popup.title = "Hints";
    popup.padding = 0;
    popup.colors = hintColors_;
    popup.escape = true;
    popup.intercept = [this](const window::Event &event) { return hintKey(event); };
    popup.decorate = [this](SkCanvas &canvas, ui::Faces &faces, const window::Configuration &) {
      paintHints(canvas, faces);
    };
    return popup;
  }

  // A letter narrows the labels to those it begins, and acts on the control whose label it
  // finishes; one no label goes on with starts over. Backspace takes the last back. A press
  // anywhere takes the labels away.
  bool hintKey(const window::Event &event) {
    if (!hints_) {
      return false;
    }
    if (event.kind == window::Input::kButton) {
      closeHints();
      return true;
    }
    if (event.kind != window::Input::kKey ||
        event.keyAction == static_cast<uint8_t>(::KeyAction::RELEASE)) {
      return event.kind == window::Input::kKey;
    }
    auto &typed = hints_->typed;
    if (event.key == static_cast<uint16_t>(::Key::BACKSPACE)) {
      if (!typed.empty()) {
        typed.pop_back();
      }
    } else if (event.text.size() == 1) {
      auto letter = event.text[0];
      typed += static_cast<char>(letter >= 'A' && letter <= 'Z' ? letter - 'A' + 'a' : letter);
      auto narrowed = hints::narrow(hints_->hints, typed);
      if (narrowed.chosen) {
        auto chosen = *narrowed.chosen;
        auto window = hints_->window;
        auto controls = hints_->controls;
        closeHints();
        executor_.spawn(actOnHint(window, std::move(controls), std::move(chosen)));
        return true;
      }
      if (narrowed.matching == 0) {
        typed.clear();
      }
    }
    invalidate();
    return true;
  }

  // Once the labels' surface has given focus back to the window, which a popup the action opens
  // needs, asks the control for what its label stands for.
  base::Task actOnHint(uint32_t window, std::shared_ptr<automation::Controls> controls,
                       hints::Hint hint) {
    Work held(*this);
    uint32_t generation = 0;
    for (int changes = 0; changes < 8 && running_; ++changes) {
      std::vector<automation::Window> windows;
      if (co_await desktop_.windows(windows, generation, &generation) !=
          SystemCallError::kSuccess) {
        break;
      }
      auto found = std::ranges::find(windows, window, &automation::Window::identifier);
      if (found == windows.end() || found->focused) {
        break;
      }
    }
    if (running_) {
      auto status = co_await controls->execute(hint.path, hint.action);
      if (status != SystemCallError::kSuccess) {
        base::logInfo("A keyboard hint's %s was refused with %ld.", hint.path.c_str(),
                      static_cast<long>(status));
      }
    }
    retire(std::move(controls));
  }

  // Each label still matching what was typed, at the top left of its control: the letters typed
  // gray and the rest in black, in the bold face, on yellow inside a dark rule.
  void paintHints(SkCanvas &canvas, ui::Faces &faces) {
    if (!hints_) {
      return;
    }
    constexpr float kInset = 3;
    constexpr uint32_t kFace = 0x00ffe375, kRule = 0x00404040, kInk = 0x00000000,
                       kTyped = 0x00807050;
    // 16 units tall, growing with the text.
    const float kHeight = 16 + faces.growth();
    SkAutoCanvasRestore restore(&canvas, true);
    float scale = static_cast<float>(faces.scale()) / window::kUnitScale;
    canvas.scale(scale, scale);
    const auto &colors = *hintColors_;
    ui::Painter painter(canvas, faces, pictures_, colors);
    const auto &typed = hints_->typed;
    for (const auto &hint : hints_->hints) {
      if (!hint.label.starts_with(typed)) {
        continue;
      }
      std::string shown;
      for (auto letter : hint.label) {
        shown += static_cast<char>(letter - 'a' + 'A');
      }
      auto done = shown.substr(0, typed.size());
      auto rest = shown.substr(typed.size());
      auto width = std::ceil(painter.width(shown)) + 2 * kInset;
      ui::Rect box{std::floor(hint.area.x), std::floor(hint.area.y), width, kHeight};
      painter.box(box, kFace);
      painter.ring(box, kRule, kRule);
      auto x = box.x + kInset;
      painter.styled(done, x, box.y, kHeight, kTyped, ui::LabelStyle::Heading);
      painter.styled(rest, x + painter.width(done), box.y, kHeight, kInk, ui::LabelStyle::Heading);
    }
  }

  // Asks the window to run a command its menu in the launcher chose. A window that has closed or is
  // no longer current since, or no longer has the command, is not asked.
  base::Task runWindowCommand(uint32_t window, std::string id) {
    Work held(*this);
    if (!compositorClient_) {
      co_return;
    }
    auto request = compositorClient_->runCommandRequest();
    request.setWindow(window);
    request.setId(id);
    auto answered = co_await request.send();
    if (running_ && !answered.ok()) {
      base::logInfo("The window's command %s was not run (%ld).", id.c_str(),
                    static_cast<long>(answered.status()));
    }
  }

  void closeLauncher() {
    if (!launcherOpen_) {
      return;
    }
    launcherOpen_ = false;
    // What was copied is not kept once the launcher no longer shows it.
    clipboardEntries_.clear();
    rebuildLauncher();
    invalidate();
  }

  // The names of every program in the system's Apps and Tools directories, which are sealed, so
  // they are read once: a name the Run row starts with puts it first.
  void findInstalled() {
    for (const char *path : {"/Desktop/Apps", "/Desktop/Tools"}) {
      if (DIR *directory = ::opendir(path)) {
        while (auto *entry = ::readdir(directory)) {
          std::string name = entry->d_name;
          if (name != "." && name != "..") {
            installed_.push_back(folded(std::move(name)));
          }
        }
        ::closedir(directory);
      }
    }
    launcher_.model().setInstalled([this](std::string_view name) {
      auto wanted = folded(std::string(name));
      if (std::ranges::find(installed_, wanted) != installed_.end()) {
        return true;
      }
      // A bundle on the user volume, which bare names reach first.
      return std::ranges::any_of(catalog_.bundles(), [&](const std::string &bundle) {
        return folded(bundle.substr(bundle.rfind('/') + 1)) == wanted;
      });
    });
  }

  // An entry's own icon, from the system's Apps set or the bundle's, or null for the generic
  // picture. A bundle need not have a set of its own, which is not worth a logged failure.
  std::shared_ptr<const drawing::Icon> iconOf(const applications::Entry &entry) {
    auto source = catalog_.iconOf(entry);
    if (source.set.empty()) {
      return nullptr;
    }
    auto set = iconSets_.find(source.set);
    if (set == iconSets_.end()) {
      struct stat about{};
      std::unique_ptr<drawing::Icons> opened;
      if (::stat(source.set.c_str(), &about) == 0) {
        opened = drawing::Icons::openPath(source.set);
      }
      set = iconSets_.emplace(source.set, std::move(opened)).first;
    }
    if (!set->second) {
      return nullptr;
    }
    auto found = set->second->find(source.name);
    return found ? std::make_shared<const drawing::Icon>(std::move(*found)) : nullptr;
  }

  // Quick Launch and the items' order, from system.panel, followed so a change saved by the
  // Settings window or the `Settings` command reaches the bar. See
  // apps/shell/README.md#quick-launch.
  static constexpr const char *kPanelDomain = "system.panel";
  static constexpr const char *kQuickLaunch = "quickLaunch";

  void followPanel() {
    settings::Diagnostic error;
    panel_ = settings::domain::open({}, kPanelDomain, error);
    if (!panel_) {
      base::logError("Could not read the %s settings (%s); Quick Launch is empty.", kPanelDomain,
                     error.format().c_str());
      return;
    }
    if (!error.message.empty()) {
      base::logError("The %s settings were not usable (%s); using their defaults.", kPanelDomain,
                     error.format().c_str());
    }
    readPinned();
    readOrder();
    readHidden();
    panel_->subscribe(kHiddenItems,
                      [this](std::string_view, const settings::Value *, const settings::Value *) {
                        readHidden();
                        invalidate();
                      });
    panel_->subscribe(kInterrupt,
                      [this](std::string_view, const settings::Value *, const settings::Value *) {
                        gatherStatuses();
                        invalidate();
                      });
    panel_->subscribe(kQuickLaunch,
                      [this](std::string_view, const settings::Value *, const settings::Value *) {
                        readPinned();
                        resolvePinned();
                        invalidate();
                      });
    panel_->subscribe(kItemOrder,
                      [this](std::string_view, const settings::Value *, const settings::Value *) {
                        readOrder();
                        invalidate();
                      });
    panelWatcher_ = std::make_unique<settings::Watcher>(
        executor_, *panel_, settings::Roots{}, kPanelDomain, [](const settings::Diagnostic &error) {
          base::logError("The %s settings were not applied: %s.", kPanelDomain,
                         error.format().c_str());
        });
  }

  // The applications Apps leaves out, from system.launcher, followed likewise.
  void followLauncher() {
    constexpr auto kDomain = settings::launching::kDomain;
    const std::string domain(kDomain);
    settings::Diagnostic error;
    hiddenApps_ = settings::domain::open({}, kDomain, error);
    if (!error.message.empty()) {
      base::logError("The %s settings were not usable (%s); using their defaults.", domain.c_str(),
                     error.format().c_str());
    }
    if (!hiddenApps_) {
      return;
    }
    // Once for each entry of the list that changes, so the menu is built again after them all.
    hiddenApps_->subscribe(
        std::string(settings::launching::kHidden),
        [this](std::string_view, const settings::Value *, const settings::Value *) {
          if (!std::exchange(appsStale_, true)) {
            executor_.spawn(refreshApps());
          }
        });
    hiddenAppsWatcher_ = std::make_unique<settings::Watcher>(
        executor_, *hiddenApps_, settings::Roots{}, domain,
        [domain](const settings::Diagnostic &error) {
          base::logError("The %s settings were not applied: %s.", domain.c_str(),
                         error.format().c_str());
        });
  }

  base::Task refreshApps() {
    Work held(*this);
    appsStale_ = false;
    if (running_) {
      rebuildApps();
    }
    co_return;
  }

  // Leaves an entry out of Apps, as Shift+Delete on its row does, until the Settings window's
  // Launcher page shows it again.
  void hideApp(const applications::Entry &entry) {
    settings::Diagnostic error;
    if (hiddenApps_ && settings::launching::show(*hiddenApps_, entry.identity(), false, error) &&
        hiddenApps_->save(error)) {
      status_ = "Hid " + entry.name + ". Show it in Launcher settings.";
    } else {
      base::logError("Could not hide %s from the launcher: %s", entry.identity().c_str(),
                     error.format().c_str());
      status_ = "Could not hide " + entry.name;
    }
    invalidate();
  }

  // Where screenshots go, from system.screenshots, followed likewise.
  static constexpr const char *kScreenshotsDomain = "system.screenshots";
  static constexpr const char *kFolder = "folder";

  void followScreenshots() {
    settings::Diagnostic error;
    screenshots_ = settings::domain::open({}, kScreenshotsDomain, error);
    if (!error.message.empty()) {
      base::logError("The %s settings were not usable (%s); using their defaults.",
                     kScreenshotsDomain, error.format().c_str());
    }
    if (!screenshots_) {
      return;
    }
    readScreenshotFolder();
    screenshots_->subscribe(kFolder, [this](std::string_view, const settings::Value *,
                                            const settings::Value *) { readScreenshotFolder(); });
    screenshotsWatcher_ = std::make_unique<settings::Watcher>(
        executor_, *screenshots_, settings::Roots{}, kScreenshotsDomain,
        [](const settings::Diagnostic &error) {
          base::logError("The %s settings were not applied: %s.", kScreenshotsDomain,
                         error.format().c_str());
        });
  }

  void readScreenshotFolder() {
    const auto *value = screenshots_->get(kFolder);
    screenshotFolder_ = value && value->isString() ? value->asString() : std::string();
  }

  void readPinned() {
    pinned_.clear();
    const auto *value = panel_ ? panel_->get(kQuickLaunch) : nullptr;
    if (!value || !value->isArray()) {
      return;
    }
    for (const auto &each : value->asArray()) {
      if (each.isString() && std::ranges::find(pinned_, each.asString()) == pinned_.end()) {
        pinned_.push_back(each.asString());
      }
    }
  }

  // What Quick Launch shows: each program the setting names that has a launcher entry.
  void resolvePinned() {
    model_.quickLaunch.clear();
    for (const auto &program : pinned_) {
      if (const auto *entry = pinnedEntry(program)) {
        model_.quickLaunch.push_back({program, entry->name, iconOf(*entry)});
      }
    }
    markPinned();
  }

  void markPinned() {
    auto &current = model_.current;
    current.pinnable = !current.application.empty() && pinnedEntry(current.application);
    current.pinned = std::ranges::any_of(model_.quickLaunch, [&](const Model::Pinned &each) {
      return each.program == current.application;
    });
  }

  // The clock's conventions, from system.region, followed so a change saved by the Settings window
  // or the `Settings` command reaches the bar. See library/locale.md.
  void followRegion() {
    region_ = std::make_unique<locale::Follower>(executor_, [this] { invalidate(); });
    model_.locale = &region_->locale();
  }

  // Saves Quick Launch, which the store's subscriber then shows.
  void savePinned() {
    settings::Diagnostic error;
    settings::Value::Array list;
    for (const auto &program : pinned_) {
      list.emplace_back(program);
    }
    if (!panel_ || !panel_->set(kQuickLaunch, settings::Value(std::move(list)), error) ||
        !panel_->save(error)) {
      base::logError("Could not save %s.%s: %s", kPanelDomain, kQuickLaunch,
                     error.format().c_str());
      status_ = "Could not change Quick Launch";
      readPinned();
    }
    resolvePinned();
    invalidate();
  }

  // The entry Quick Launch opens for an application as the setting names it: a program's own, or
  // for an entry's identity (applications::entryIdentity) the entry its program keeps, and none
  // once the program keeps it no longer, rather than the program in its place.
  const applications::Entry *pinnedEntry(std::string_view application) const {
    const auto *entry = catalog_.forProgram(application);
    auto kept = application.find(applications::kEntrySeparator) != std::string_view::npos;
    return (entry && (kept != entry->kept.empty())) ? entry : nullptr;
  }

  // The icon of a program as the Loader names it, by its launcher entries, or null for the generic
  // one.
  std::shared_ptr<const drawing::Icon> iconOfProgram(std::string_view application) {
    const auto *entry = application.empty() ? nullptr : catalog_.forProgram(application);
    return entry ? iconOf(*entry) : nullptr;
  }

  static std::string folded(std::string name) {
    for (auto &character : name) {
      character = launcher::fold(character);
    }
    return name;
  }

  // The system's settings domains, by title, which the Settings menu lists. Their schemas are on
  // the sealed system volume, so they are read once; the values the registry loads with them are
  // not kept.
  void findSettings() {
    settings::Registry registry({}, settings::Registry::Scope::kSystem);
    std::vector<settings::Diagnostic> diagnostics;
    registry.load(diagnostics);
    for (const auto &name : registry.domains()) {
      const auto *store = registry.domain(name);
      if (!store) {
        continue;
      }
      const auto *title = store->schema().document().find("title");
      settingsDomains_.push_back({name, title && title->isString()
                                            ? title->asString()
                                            : name.substr(name.rfind('.') + 1)});
    }
  }

  // The Apps menu, from the catalog but for the entries hidden, and the Settings application's
  // icon, which the Settings menu shows too. Rebuilt when either changes.
  void rebuildApps() {
    apps_ = {};
    apps_.kind = launcher::Item::Kind::kMenu;
    apps_.name = "Apps";
    apps_.identity = "apps";
    apps_.keywords = {"applications", "programs"};
    // A bundle's icons may have changed with it, so every set is opened again.
    iconSets_.clear();
    appIcons_.clear();
    const auto hidden = settings::launching::hidden(hiddenApps_.get());
    for (const auto &entry : catalog_.entries()) {
      if (std::ranges::contains(hidden, entry.identity())) {
        continue;
      }
      launcher::Item app;
      app.name = entry.name;
      // As services/windows.md identifies a program: its name under /Desktop, its path in a bundle.
      app.identity = "apps/" + (entry.bundle.empty() ? entry.program : entry.path);
      for (const auto &argument : entry.arguments) {
        app.identity += ' ' + argument;
      }
      if (auto icon = iconOf(entry)) {
        appIcons_.emplace(app.identity, std::move(icon));
      }
      app.keywords = entry.keywords;
      app.application = true;
      app.run = [this, entry] {
        status_.clear();
        executor_.spawn(open({.path = entry.path, .entry = entry.name, .kept = entry.kept}));
      };
      app.forget = [this, entry] { hideApp(entry); };
      apps_.children.push_back(std::move(app));
    }
    const auto *settings = catalog_.forProgram("Settings");
    settingsIcon_ = settings ? iconOf(*settings) : nullptr;
    model_.current.icon = iconOfProgram(model_.current.application);
    resolvePinned();
    rebuildLauncher();
    asleep_.invalidate();
    invalidate();
  }

  static launcher::Item action(std::string name, std::string identity,
                               std::vector<std::string> keywords, bool destructive,
                               std::function<void()> run) {
    launcher::Item item;
    item.name = std::move(name);
    item.identity = std::move(identity);
    item.keywords = std::move(keywords);
    item.destructive = destructive;
    item.run = std::move(run);
    return item;
  }

  // The workspaces, to show one, and what the bar's workspace menu does to the one shown. Absent
  // until the compositor answers, as the bar's buttons are.
  std::optional<launcher::Item> workspacesMenu() {
    if (model_.workspaces.empty()) {
      return std::nullopt;
    }
    launcher::Item menu;
    menu.kind = launcher::Item::Kind::kMenu;
    menu.name = "Workspaces";
    menu.identity = "workspaces";
    menu.keywords = {"desktops", "spaces"};
    for (size_t index = 0; index < model_.workspaces.size(); ++index) {
      const auto &workspace = model_.workspaces[index];
      auto item =
          action(workspace.name, "workspaces/" + std::to_string(workspace.identifier), {}, false,
                 [this, identifier = workspace.identifier] { model_.showWorkspace(identifier); });
      if (index < 9) {
        item.shortcut = "Super+" + std::to_string(index + 1);
      }
      item.checked = workspace.identifier == model_.shownWorkspace;
      item.radio = true;
      menu.children.push_back(std::move(item));
    }
    auto made = action("New Workspace", "workspaces/new", {"add", "create"}, false,
                       [this] { model_.newWorkspace(); });
    made.shortcut = "Super+Ctrl+D";
    menu.children.push_back(std::move(made));
    menu.children.push_back(action("Rename Workspace…", "workspaces/rename", {}, false,
                                   [this] { model_.renameWorkspace(model_.shownWorkspace); }));
    // The last workspace cannot be deleted, since every window must be in one.
    auto deleted = action("Delete Workspace", "workspaces/delete", {"remove"}, true,
                          [this] { model_.deleteWorkspace(model_.shownWorkspace); });
    deleted.shortcut = "Super+Ctrl+Delete";
    deleted.enabled = model_.workspaces.size() > 1;
    menu.children.push_back(std::move(deleted));
    menu.children.push_back(action("Reset Arrangement", "workspaces/reset", {"layout"}, true,
                                   [this] { model_.resetWorkspace(model_.shownWorkspace); }));
    return menu;
  }

  // The system's settings domains and the Settings window's own pages, in alphabetical order, each
  // opening the window on itself. A page that stands in for a domain is listed as that domain.
  launcher::Item settingsMenu() {
    launcher::Item menu;
    menu.kind = launcher::Item::Kind::kMenu;
    menu.name = "Settings";
    menu.identity = "settings";
    menu.keywords = {"preferences", "control panel"};
    auto page = [this](std::string title, std::string name, std::vector<std::string> keywords) {
      return action(std::move(title), "settings/" + name, std::move(keywords), false, [this, name] {
        status_.clear();
        executor_.spawn(open(
            {.path = catalog_.roots().system + "/Settings", .url = open::kSettingsScheme + name}));
      });
    };
    for (const auto &domain : settingsDomains_) {
      menu.children.push_back(page(domain.title, domain.name, {}));
    }
    for (const auto &own : settings::pages::kAll) {
      if (!own.replaces.empty()) {
        continue;
      }
      std::vector<std::string> keywords;
      for (auto keyword : own.keywords) {
        if (!keyword.empty()) {
          keywords.emplace_back(keyword);
        }
      }
      menu.children.push_back(
          page(std::string(own.heading), std::string(own.name), std::move(keywords)));
    }
    std::ranges::stable_sort(menu.children,
                             [](const launcher::Item &left, const launcher::Item &right) {
                               return folded(left.name) < folded(right.name);
                             });
    return menu;
  }

  // The tree the launcher shows: the current window's commands, Apps, Clipboard, Workspaces,
  // Settings and Power.
  void rebuildLauncher() {
    launcher::Item root;
    root.kind = launcher::Item::Kind::kMenu;
    if (windowMenu_) {
      root.children.push_back(*windowMenu_);
    }
    root.children.push_back(apps_);
    root.children.push_back(clipboardMenu());
    if (auto workspaces = workspacesMenu()) {
      root.children.push_back(std::move(*workspaces));
    }
    root.children.push_back(settingsMenu());

    launcher::Item power;
    power.kind = launcher::Item::Kind::kMenu;
    power.name = "Power";
    power.identity = "power";
    power.children.push_back(action("Lock", "power/lock", {"lock screen"}, false,
                                    [this] { executor_.spawn(lockSession()); }));
    power.children.push_back(action("Sleep", "power/sleep", {"suspend"}, false,
                                    [this] { executor_.spawn(suspendMachine()); }));
    power.children.push_back(action("Shut Down", "power/shutdown",
                                    {"power off", "turn off", "halt"}, true,
                                    [this] { executor_.spawn(stopMachine(false)); }));
    power.children.push_back(action("Restart", "power/restart", {"reboot"}, true,
                                    [this] { executor_.spawn(stopMachine(true)); }));
    root.children.push_back(std::move(power));

    launcher_.model().setRoot(std::move(root));
    if (launcherOpen_) {
      invalidate();
    }
  }

  static launcher::Panel::Options launcherOptions() {
    return {.padding = kPadding,
            .history = settings::state::file("Shell", "Launcher.json"),
            .commands = true};
  }

  // Closing it, and the commands and pictures it shows. Applications get their own icons, as does
  // the current window's menu, its application's, the Apps menu the launcher's, the Clipboard menu
  // the clipboard picture and each copy the icon of the program that copied it, the Workspaces menu
  // the workspaces picture, the Settings menu and its rows the Settings application's icon, and
  // Power's rows the power picture. The shown workspace's check and the current copy's are their
  // rows' own.
  launcher::Panel::Hooks launcherHooks() {
    return {.invalidate = [this] { invalidate(); },
            .close = [this] { closeLauncher(); },
            .command =
                [this](std::vector<std::string> command) {
                  status_.clear();
                  executor_.spawn(open({.command = std::move(command)}));
                },
            .look =
                [this](const launcher::Row &row, launcher::Look &look) {
                  if (row.item && row.item->application) {
                    look.picture = launcher::Picture::kApplication;
                    if (auto found = appIcons_.find(row.identity); found != appIcons_.end()) {
                      look.icon = found->second;
                    }
                  } else if (row.identity == "window") {
                    look.picture = launcher::Picture::kApplication;
                    look.icon = windowIcon_;
                  } else if (row.identity == "clipboard") {
                    look.picture = launcher::Picture::kClipboard;
                  } else if (auto found = clipboardIcons_.find(row.identity);
                             found != clipboardIcons_.end()) {
                    // A copy, with the icon of the program that copied it.
                    look.picture = launcher::Picture::kApplication;
                    look.icon = found->second;
                  } else if (row.identity == "apps") {
                    look.picture = launcher::Picture::kLauncher;
                  } else if (row.identity == "workspaces") {
                    look.picture = launcher::Picture::kWorkspaces;
                  } else if (row.identity == "settings" || row.identity.starts_with("settings/")) {
                    look.icon = settingsIcon_;
                  } else if (row.identity.starts_with("power")) {
                    look.picture = launcher::Picture::kPower;
                  }
                }};
  }

  // The launcher asks to be as tall as its rows, and scrolls them in what the compositor grants,
  // which ends above the bottom of the screen.
  ui::Popup launcherPopup(ui::WindowHost &bar) {
    auto *shown = bar.popup("launcher");
    launcher_.textGrowth(fonts_.growth());
    auto content = launcher_.content(shown ? shown->window().configuration().height : 0);
    auto popup =
        ui::hud("launcher", std::move(content), launcher_.width(), launcher_.height(),
                ui::HudPlace::Launcher, {model_.lifetime.token(), [this] { closeLauncher(); }});
    popup.title = "Launcher";
    popup.padding = kPadding;
    popup.colors = surfaceColors_;
    popup.focus = true;
    popup.intercept = [this](const window::Event &event) { return launcher_.accept(event); };
    popup.failed = {model_.lifetime.token(), [this] {
                      launcherOpen_ = false;
                      status_ = "Could not open the launcher";
                    }};
    if (smoke_) {
      popup.presented = [this] {
        base::logInfo("The launcher is drawn.");
        stop();
      };
    }
    return popup;
  }

  // The emoji picker asks for room for as many lines as it shows, and shows the ones that fit in
  // what it is granted.
  ui::Popup pickerPopup(ui::WindowHost &bar) {
    auto *shown = bar.popup("emoji");
    picker_.textGrowth(fonts_.growth());
    auto content = picker_.content(shown ? shown->window().configuration().height : 0);
    auto popup = ui::hud("emoji", std::move(content), picker_.width(), picker_.height(),
                         ui::HudPlace::Caret, {model_.lifetime.token(), [this] { closePicker(); }});
    popup.title = "Emoji";
    popup.padding = emoji::Panel::kPadding;
    popup.colors = surfaceColors_;
    popup.focus = true;
    popup.intercept = [this](const window::Event &event) { return picker_.accept(event); };
    popup.failed = {model_.lifetime.token(), [this] {
                      pickerOpen_ = false;
                      status_ = "Could not open the emoji";
                    }};
    return popup;
  }

  // Shows a surface, in place of any other: the bar's view declares it as a popup for as long as it
  // is shown.
  void openSurface(Surface kind) {
    if (shown_ == Surface::Form && kind != Surface::Form) {
      form_.clear();
    }
    shown_ = kind;
    surfaceOutput_ = barFor(activeOutput_);
    ++surfaceRevision_;
    invalidate();
  }

  void closeSurface() {
    if (!shown_) {
      return;
    }
    if (shown_ == Surface::Form) {
      form_.clear();
    }
    shown_.reset();
    shownItem_.clear();
    invalidate();
  }

  // `output`'s bar, with the surfaces it opened declared on the elements they hang from, and the
  // current window where it is on that output. Closing a surface releases its window and tree,
  // which takes the field history with it, including a secret field's undo snapshots.
  ui::Element view(uint32_t output) {
    const auto *own = barOn(output);
    measuringScale_ = own ? own->host->window().configuration().scale : 0;
    auto camera = cameras_.find(output);
    auto bar = model_.view(itemIcons(), output, barFor(currentOutput_) == output,
                           camera != cameras_.end() ? camera->second : Camera{});
    auto notice = noticeContent(output);
    if (!toasts_.empty() && barFor(toastOutput_) == output) {
      bar.popups.push_back(toastPopup(output, std::move(notice)));
    } else if (notice) {
      bar.popups.push_back(noticePopup(std::move(*notice)));
    }
    if (guide_ && !launcherOpen_ && !pickerOpen_ && guideOutput_ == output) {
      bar.popups.push_back(guidePopup());
    }
    if (hints_ && hintsOutput_ == output) {
      bar.popups.push_back(hintsPopup());
    }
    if (pickerOpen_ && pickerOutput_ == output) {
      bar.popups.push_back(pickerPopup(hostOf(output)));
    }
    // Declared on the launcher's icon, so a click there that dismisses it does not open it again.
    if (launcherOpen_ && launcherOutput_ == output) {
      attach(bar, "launcher", launcherPopup(hostOf(output)));
    }
    if (!shown_ || surfaceOutput_ != output) {
      return bar;
    }
    auto shown = surface(*shown_);
    if (!shown) {
      return bar;
    }
    attach(bar, shown->first, std::move(shown->second));
    return bar;
  }

  // Declares a popup on the element of `within` whose key is `anchor`, if there is one.
  static bool attach(ui::Element &within, std::string_view anchor, ui::Popup &&popup) {
    if (within.key == anchor) {
      within.popups.push_back(std::move(popup));
      return true;
    }
    return std::ranges::any_of(within.children, [&](ui::Element &child) {
      return attach(child, anchor, std::move(popup));
    });
  }

  // A surface's popup, and the element it is declared on, or nothing for an item's surface whose
  // item has gone.
  std::optional<std::pair<ui::Id, ui::Popup>> surface(Surface kind) {
    float width = 0;
    float height = 0;
    std::string title;
    std::string id;
    ui::Id anchor = "bar";
    ui::Element content;
    auto *item = itemOf(kind == Surface::Form ? form_.service : shownItem_);
    // Rows and controls grow with the text, and the surfaces holding them with them.
    const float growth = fonts_.growth();
    switch (kind) {
    case Surface::Workspaces:
      content = model_.workspacesView(menuWorkspace_);
      width = std::max(Model::kWorkspacesWidth, ui::menuWidth(content, model_.measure));
      height = ui::menuHeight(content, growth);
      title = "Workspaces";
      id = "workspace-menu";
      anchor = Model::workspaceKey(menuWorkspace_);
      break;
    case Surface::Statuses:
      content = model_.statusesView();
      std::tie(width, height) = statusListSize(model_.statuses, model_.measure, growth);
      title = "Status";
      id = "status-list";
      anchor = "statuses";
      break;
    case Surface::Rename:
      width = Model::kRenameWidth;
      height = Model::kRenameHeight + 2 * growth;
      title = "Rename Workspace";
      id = "rename";
      content = model_.renameView();
      break;
    case Surface::Menu: {
      const auto *menu = item ? item->state.menu(shownMenu_) : nullptr;
      if (!menu) {
        return std::nullopt;
      }
      content = menuView(*menu, model_.lifetime.token(),
                         [this, item](const bar::Entry &entry) { chooseEntry(*item, entry); },
                         {model_.lifetime.token(), [this] { closeSurface(); }});
      std::tie(width, height) = menuSize(*menu, content, model_.measure, growth);
      title = item->state.name;
      id = item->service + ":" + menu->identifier;
      anchor = item->service;
      break;
    }
    case Surface::Level:
      if (!item) {
        return std::nullopt;
      }
      content = levelView(
          *item, model_.lifetime.token(), [this, item] { levelMoved(*item); },
          [this, item](const std::string &toggle) { toggled(*item, toggle); },
          [this, item] { chose(*item); }, model_.measure);
      std::tie(width, height) = levelSize(item->state.level, model_.measure, growth);
      title = item->state.name;
      id = item->service + ":level";
      anchor = item->service;
      break;
    case Surface::Form:
      if (!item) {
        return std::nullopt;
      }
      content = formView(
          form_, model_.lifetime.token(), [this] { submitForm(); }, [this] { closeSurface(); },
          [this] { invalidate(); });
      width = kFormWidth;
      height = formHeight(content, model_.measure, growth);
      title = form_.form.title;
      id = formId();
      break;
    }

    // Closing a surface some other way leaves the bar's state saying it is shown, unless this
    // forgets it. A newer surface has replaced it if the revision no longer matches.
    ui::Action dismissed{model_.lifetime.token(), [this, revision = surfaceRevision_] {
                           if (surfaceRevision_ == revision) {
                             closeSurface();
                           }
                         }};

    // The dialogs are the panel's, which the compositor centers over the screen and frames; the
    // menus and sliders hang from the bar below the icon that opened them. A dialog's close button
    // is Cancel, as Escape is in an item's.
    auto dialog = kind == Surface::Rename || kind == Surface::Form;
    auto popup =
        dialog ? ui::dialog(id, title, std::move(content), width, height, std::move(dismissed))
               : ui::popup(id, std::move(content), width, height, std::move(dismissed));
    popup.title = title;
    popup.padding = kPadding;
    popup.colors =
        dialog ? std::make_shared<const ui::Colors>(appearance_.current().colors) : surfaceColors_;
    popup.belowWindow = true;
    popup.align = kind == Surface::Workspaces ? ui::PopupAlign::Start : ui::PopupAlign::Center;
    popup.escape = kind == Surface::Form;

    // Sliders and a dialog's first field take the keys at once, so arrows adjust a level and
    // typing edits without a click first.
    popup.focus = kind == Surface::Level || dialog;
    // The name being replaced is selected, so typing replaces it.
    popup.selectText = kind == Surface::Rename;
    popup.failed = {model_.lifetime.token(), [this, kind, title] {
                      if (shown_ == kind) {
                        shown_.reset();
                      }
                      status_ = "Could not open the " + title;
                    }};

    if (!smokeItem_.empty()) {
      popup.presented = [this, kind] { itemDrawn(kind); };
    }
    return std::pair{std::move(anchor), std::move(popup)};
  }

  // A saved change to the appearance: a new family reopens the font, a new size resizes the face at
  // the next frame, and the bar and its surface redraw in the new colors. A family that will not
  // open keeps the old one.
  void restyle() {
    fonts_.restyle(appearance_.current());
    barColors_ = ui::hudColors(appearance_.current().colors, ui::HudSurface::Bar);
    surfaceColors_ = std::make_shared<const ui::Colors>(
        ui::hudColors(appearance_.current().colors, ui::HudSurface::Popup));
    asleep_.invalidate();
    invalidate();
  }

  // The panel is 22-unit controls, which grow with the text, with 3 above and below, then a
  // one-unit rule along its bottom edge. Its height is the compositor's to give, which reserves
  // that much; see apps/shell/README.md.
  static constexpr float kRule = 1;
  static constexpr float kBarPadding = 3;

  base::Executor &executor_;
  bool smoke_, running_ = true, presented_ = false;
  // The item a smoke run opens and the entry it chooses, and how far it has gone.
  std::string smokeItem_, smokeEntry_;
  bool smokeOpened_ = false, smokeChosen_ = false;
  bool clockPointed_ = false;
  // The scale of the bar whose view is being built, which Model::measure measures at.
  uint32_t measuringScale_ = 0;
  unsigned work_ = 0;
  base::Timer timer_;

  // Each bar's workspace targets, by output: what its layout calls for and what the compositor
  // last accepted, and whether a call is telling it.
  struct Targets {
    std::vector<window::WorkspaceTarget> wanted, sent;
    bool busy = false;
  };
  std::map<uint32_t, Targets> targets_;

  // What a camera takes of the bar on each output whose display has one.
  std::map<uint32_t, Camera> cameras_;

  // The outputs in use; the output whose bar was used last, which the surfaces it opens hang from;
  // the output the current window is on, whose bar shows it; and the bar each popup is on.
  std::set<uint32_t> inUse_;
  uint32_t activeOutput_ = 0;
  uint32_t currentOutput_ = 0;
  uint32_t surfaceOutput_ = 0;
  uint32_t launcherOutput_ = 0;
  uint32_t guideOutput_ = 0;
  uint32_t hintsOutput_ = 0;
  uint32_t noticeOutput_ = 0;
  uint32_t toastOutput_ = 0;
  // The workspace whose menu its button opened.
  uint32_t menuWorkspace_ = 0;

  bool powerReached_ = false;
  std::shared_ptr<PowerConnection> power_;
  std::unique_ptr<base::rpc::Client> compositorTransport_;
  std::unique_ptr<rpc::Compositor::Client> compositorClient_;

  // The bar items, in the order the catalog lists them, each never removed while the Shell runs,
  // since tasks hold them; their connections, by service; the order system.panel.items gives them;
  // and the pictures of icon sets they name.
  std::vector<std::unique_ptr<Item>> items_;
  std::map<std::string, std::shared_ptr<Connection>> connections_;
  std::vector<std::string> order_;
  std::vector<std::string> hidden_;
  std::map<std::string, std::shared_ptr<const drawing::Icon>> itemPictures_;
  struct DrawnPicture {
    std::vector<uint8_t> pixels;
    std::shared_ptr<const drawing::Icon> picture;
  };
  std::map<std::string, DrawnPicture> drawnPictures_;

  // What the bar and its surfaces draw, declared before them so it outlives them.
  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();
  Model model_;
  std::string status_;
  // The bar is dark and translucent, a HUD palette, and so is every surface it opens but the
  // dialogs, in the denser, outlined palette of what opens over windows. See apps/shell/README.md.
  ui::Colors barColors_ = ui::hudColors(appearance_.current().colors, ui::HudSurface::Bar);
  std::shared_ptr<const ui::Colors> surfaceColors_ = std::make_shared<const ui::Colors>(
      ui::hudColors(appearance_.current().colors, ui::HudSurface::Popup));
  // A bar for each output that has been in use, the first opened first.
  std::vector<std::unique_ptr<Bar>> bars_;

  // The windows whose programs are not running, which look as a window does.
  Asleep asleep_{
      executor_,
      fonts_,
      pictures_,
      appearance_.current().colors,
      {.installed =
           [this](const std::string &application) {
             auto program = applications::programOf(application);
             return catalog_.forProgram(application) ||
                    (applications::isLinux(program) ? access(applications::kLinuxKernel, F_OK) == 0
                                                    : catalog_.readLinuxTool(program).has_value());
           },
       .titleOf = [this](const std::string &application) { return catalog_.titleOf(application); },
       .iconOf = [this](const std::string &application) { return iconOfProgram(application); },
       .hasDetails = [this](uint64_t crash) { return hasDetails(crash); },
       .showDetails = [this](uint64_t crash) { showDetails(crash); },
       .dismiss = [this](uint64_t crash) { return dismissCrash(crash); },
       .idle = [this] { stopIfIdle(); }}};

  // The menu, slider or dialog showing, if any, and how many have been shown. One at a time: the
  // menus and the slider are overlays, surfaces above the tiled windows that take no space, and the
  // dialogs are the panel's. See services/windows.md.
  std::optional<Surface> shown_;
  uint64_t surfaceRevision_ = 0;

  // The item whose menu or slider is shown, and which of its menus; and the dialog an item gave.
  std::string shownItem_;
  std::string shownMenu_;
  FormState form_;

  // The item whose notification is showing, if any, or kScreenshotNotice, until when, and whether a
  // task is waiting to hide it.
  std::optional<std::string> notice_;
  std::chrono::steady_clock::time_point noticeUntil_;
  bool noticing_ = false;
  base::Timer noticeTimer_;

  // What the windows say they are doing, in the order the compositor lists them; the keys of the
  // time-critical statuses; those the toast shows; the arrangement of its controls and when a press
  // on one counts; whether it has the keyboard; and whether the session is locked.
  std::vector<Reported> windowStatuses_;
  std::set<std::string> critical_;
  std::vector<Toast> toasts_;
  std::string toastArrangement_;
  std::chrono::steady_clock::time_point toastReady_;
  bool toastFocused_ = false;
  bool locked_ = false;

  // The launcher: whether it is open, what it shows, the installed programs and settings domains it
  // lists, and their icons.
  bool launcherOpen_ = false;
  bool pickerOpen_ = false;
  uint32_t pickerOutput_ = 0;
  launcher::Panel launcher_{launcherOptions(), launcherHooks()};
  emoji::Panel picker_{
      settings::state::file("Shell", "Emoji.json"),
      {.invalidate = [this] { invalidate(); },
       .close = [this] { closePicker(); },
       .insert = [this](std::string text) { executor_.spawn(insertText(std::move(text))); }}};
  std::vector<std::string> installed_;
  applications::Catalog catalog_;
  std::unique_ptr<applications::Watcher> catalogWatcher_;
  launcher::Item apps_;
  struct SettingsDomain {
    std::string name;
    std::string title;
  };
  std::vector<SettingsDomain> settingsDomains_;
  std::map<std::string, std::unique_ptr<drawing::Icons>> iconSets_;
  std::map<std::string, std::shared_ptr<const drawing::Icon>> appIcons_;
  std::shared_ptr<const drawing::Icon> settingsIcon_;
  // The current window's commands as the launcher's first menu, while it has any, and the icon of
  // its application.
  std::optional<launcher::Item> windowMenu_;
  std::shared_ptr<const drawing::Icon> windowIcon_;

  // The clipboard's history while the launcher shows it, as the compositor last answered, the time
  // it answered at, the icons of the programs that copied each, and which opening of the launcher
  // the task following it is for.
  std::vector<ClipboardRow> clipboardEntries_;
  int64_t clipboardNow_ = 0;
  std::map<std::string, std::shared_ptr<const drawing::Icon>> clipboardIcons_;
  uint64_t clipboardEpoch_ = 0;

  // The guide to the keys: whether Super is held alone for it, what it shows, and the desktop's
  // keys, read the first time.
  struct GuideKey {
    std::string title;
    std::string keys;
    bool enabled = true;
  };
  struct Guide {
    std::string application;
    std::vector<GuideKey> window;
  };
  bool guideWanted_ = false;
  std::optional<Guide> guide_;
  std::vector<GuideKey> desktopKeys_;

  // Keyboard hints: whether Super+J asked for them and they are being read, and while they are
  // shown, the window, its controls, the labels and what has been typed of one. Windows' controls
  // no longer used are kept until their readers end. The labels' surface is transparent.
  struct Hints {
    uint32_t window = 0;
    std::shared_ptr<automation::Controls> controls;
    std::vector<hints::Hint> hints;
    std::string typed;
  };
  bool hintsWanted_ = false;
  std::optional<Hints> hints_;
  automation::Desktop desktop_{executor_};
  bool desktopOpened_ = false;
  std::vector<std::shared_ptr<automation::Controls>> retiredControls_;
  std::shared_ptr<const ui::Colors> hintColors_ = [] {
    ui::Colors colors;
    colors.faceOpacity = 0;
    return std::make_shared<const ui::Colors>(colors);
  }();

  // The system.panel settings, and the programs Quick Launch names, as the setting lists them.
  std::unique_ptr<settings::Store> panel_;
  std::unique_ptr<settings::Watcher> panelWatcher_;
  std::vector<std::string> pinned_;

  // The system.launcher settings, and whether Apps is about to be built again for a change to them.
  std::unique_ptr<settings::Store> hiddenApps_;
  std::unique_ptr<settings::Watcher> hiddenAppsWatcher_;
  bool appsStale_ = false;

  // The system.screenshots settings, and the folder they name, empty for the default.
  std::unique_ptr<settings::Store> screenshots_;
  std::unique_ptr<settings::Watcher> screenshotsWatcher_;
  std::string screenshotFolder_;

  // The system.region settings, followed for the clock.
  std::unique_ptr<locale::Follower> region_;
};
} // namespace desktop::shell
int main(int argc, char **argv, char **) {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  // --smoke, or --smoke-item with an item's service and optionally an entry of its menu; see
  // apps/shell/README.md.
  auto smoke = argc == 2 && std::string_view(argv[1]) == "--smoke";
  auto item = argc >= 3 && std::string_view(argv[1]) == "--smoke-item";
  desktop::shell::Application app(executor, smoke, item ? argv[2] : "",
                                  item && argc >= 4 ? argv[3] : "");
  executor.spawn(app.start());
  executor.run();
  app.close();
  return app.result;
}
