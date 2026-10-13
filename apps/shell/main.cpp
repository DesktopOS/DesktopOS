#include "launcher.h"
#include "launcher_view.h"
#include "model.h"
#include "notice.h"
#include <algorithm>
#include <applications/catalog.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <dirent.h>
#include <drawing/icons.h>
#include <drawing/skia.h>
#include <fcntl.h>
#include <keyboard.capnp.h>
#include <loader.rpc.h>
#include <map>
#include <optional>
#include <playback.rpc.h>
#include <power.capnp.h>
#include <power.rpc.h>
#include <service_registry.rpc.h>
#include <settings/json.h>
#include <string>
#include <sys/stat.h>
#include <ui/host.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <window.rpc.h>
#include <window/window.h>
#include <wirelessnetworks.capnp.h>
#include <wirelessnetworks.rpc.h>

namespace desktop::shell {

// What a surface the bar opens holds: the brightness and volume sliders, workspace controls, or
// Wi-Fi controls. The launcher is apart from these; see apps/shell/launcher.md.
enum class Surface { Brightness, Volume, Workspaces, Rename, Wireless, Saved, Join };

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
  Application(base::Executor &executor, char **environment, bool smoke, bool wirelessSmoke)
      : executor_(executor), environment_(environment), smoke_(smoke),
        wirelessSmoke_(wirelessSmoke), bar_(
                                           executor, [this] { return view(); }, fonts_, pictures_,
                                           appearance_.current().colors, barOptions()) {
    // Buttons and menus are as wide as their labels, measured with the faces the windows draw with.
    model_.measure = [this](std::string_view value) {
      auto *current = fonts_.current();
      return current ? current->measure(value) : 0.0f;
    };
    model_.launcher = [this] { toggleLauncher(); };
    model_.brightnessMenu = [this] { openSurface(Surface::Brightness); };
    model_.brightened = [this] { brightened(); };
    model_.volumeMenu = [this] { openSurface(Surface::Volume); };
    model_.volumeChanged = [this] { volumeChanged(); };
    model_.dismiss = [this] { closeSurface(); };
    model_.workspaceMenu = [this] { openSurface(Surface::Workspaces); };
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
      openSurface(Surface::Rename);
    };
    model_.renamed = [this] {
      closeSurface();
      if (!model_.draft.get().empty()) {
        executor_.spawn(changeWorkspace(Change::kRename, model_.shownWorkspace));
      }
    };
    auto &wifi = model_.wireless;
    wifi.open = [this] {
      openSurface(Surface::Wireless);
      executor_.spawn(scanWireless());
    };
    wifi.dismiss = [this] { closeSurface(); };
    wifi.toggle = [this] { beginWireless(WirelessAction::Toggle); };
    wifi.scan = [this] { executor_.spawn(scanWireless()); };
    wifi.leave = [this] { beginWireless(WirelessAction::Leave); };
    wifi.saved = [this] { openSurface(Surface::Saved); };
    wifi.other = [this] { joinDialog({}, true); };
    wifi.selectRadio = [this](std::string name) {
      model_.wireless.selected = std::move(name);
      model_.wireless.networks.clear();
      model_.wireless.scanned = false;
      executor_.spawn(scanWireless());
    };
    wifi.choose = [this](WirelessModel::Network network) {
      if (model_.wireless.remembered(network)) {
        beginWireless(WirelessAction::JoinKnown, std::move(network));
      } else if (network.security == WirelessModel::Security::Open) {
        beginWireless(WirelessAction::Join, std::move(network));
      } else {
        joinDialog(std::move(network), false);
      }
    };
    wifi.forget = [this](std::string ssid) {
      WirelessModel::Network network;
      network.ssid = std::move(ssid);
      beginWireless(WirelessAction::Forget, std::move(network));
    };
    wifi.submit = [this] {
      auto &wifi = model_.wireless;
      if (!wifi.validJoin()) {
        return;
      }
      auto network = wifi.joining;
      if (wifi.manual) {
        network.ssid = wifi.ssid.get();
        network.security =
            wifi.unprotected.get() ? WirelessModel::Security::Open : WirelessModel::Security::Wpa2;
        network.hidden = wifi.hidden.get();
      }
      beginWireless(WirelessAction::Join, network,
                    network.security == WirelessModel::Security::Open ? "" : wifi.password.get());
      wifi.password.set("");
      invalidateWireless();
    };
  }
  void stop() {
    running_ = false;
    model_.lifetime.cancel();
    model_.wireless.lifetime.cancel();
    model_.wireless.password.set("");
    closeSurface();
    closeLauncher();
    // Following the catalog keeps directory watches waiting.
    catalogWatcher_.reset();
    bar_.stop();
    timer_.close();
    noticeTimer_.close();
    // These service watches wait for a change.
    if (compositorTransport_) {
      compositorTransport_->stop();
    }
    if (audioTransport_) {
      audioTransport_->stop();
    }
    if (wirelessTransport_) {
      wirelessTransport_->stop();
    }

    // Otherwise the coroutine parked in Power.watch is never answered -- that call does not return
    // until there has been an event -- and the Work it holds keeps the executor running for ever.
    if (powerTransport_) {
      powerTransport_->stop();
    }
    stopIfIdle();
  }
  void close() { bar_.close(); }
  int result = 0;
  base::Task start() {
    Work held(*this);
    if (!co_await bar_.window().open("Desktop", window::Role::kPanel)) {
      fail("Could not open desktop panel");
      co_return;
    }
    if (!fonts_.open(appearance_.current())) {
      fail("Could not open desktop font");
      co_return;
    }
    appearance_.follow(executor_, [this] { restyle(); });
    if (!bar_.start()) {
      co_return;
    }
    // The catalog is read now and followed from here on, so the launcher opens at once.
    catalogWatcher_ =
        std::make_unique<applications::Watcher>(executor_, catalog_, [this] { rebuildLauncher(); });
    findInstalled();
    rebuildLauncher();
    noticeTimer_ = base::Timer::create();
    executor_.spawn(clock());
    executor_.spawn(power());
    executor_.spawn(followVolume());
    executor_.spawn(followWireless());
  }

private:
  ui::WindowHost::Options barOptions() {
    ui::WindowHost::Options options;
    options.name = "desktop bar";
    // The bar is one row: the launcher on the left, a spacer, then the icons and clock at the right
    // edge. The row is the panel less its rule, so its 22-unit controls have 3 above and below.
    options.padding = kBarPadding;
    options.footer = kRule;
    options.tooltips = true;
    // The compositor's events for the panel: Super+Space, and the brightness and volume keys.
    options.intercept = [this](const window::Event &event) {
      if (event.kind == window::Input::kLauncher) {
        toggleLauncher();
        return true;
      }
      if (event.kind == window::Input::kBrightnessKey || event.kind == window::Input::kVolumeKey) {
        notify(event.kind == window::Input::kBrightnessKey ? Notice::kBrightness : Notice::kVolume);
        return true;
      }
      return false;
    };
    options.handled = [this](const window::Event &, bool changed) {
      if (changed) {
        status_.clear();
      }
      // The clock's tooltip shows the seconds, so it ticks every second while it is pointed at.
      auto clock = ui::names(bar_.tooltipTarget(), "clock");
      if (clock && !clockPointed_ && timer_.handle().isValid()) {
        timer_.setAfter(std::chrono::microseconds(1000000));
        invalidate();
      }
      clockPointed_ = clock;
    };
    options.decorate = [this](SkCanvas &canvas, ui::Faces &faces,
                              const window::Configuration &configuration) {
      float scale = faces.scale() / 120.0f;
      const auto &colors = appearance_.current().colors;
      auto rule = static_cast<float>(configuration.height) - kRule;
      SkPaint edge;
      edge.setColor(drawing::opaque(colors.shadow));
      canvas.drawRect(SkRect::MakeXYWH(0, rule * scale, configuration.width * scale, kRule * scale),
                      edge);
      // After the launcher's icon, which the workspace name before it moves along.
      if (const auto *launch = bar_.tree().find("launcher");
          launch && !status_.empty() && configuration.width > 500) {
        auto x = static_cast<int>(launch->bounds.x + launch->bounds.width) + 8;
        faces.text().draw(canvas, status_, x * scale, 19 * scale, drawing::opaque(colors.text));
      }
    };
    options.presented = [this] {
      if (presented_) {
        return;
      }
      presented_ = true;
      base::logInfo("Desktop shell is ready.");

      // A smoke run then opens the launcher with text typed in it and stops once it has drawn, so
      // it covers the panel, the HUD surface the launcher is, and both painted. See
      // apps/shell/README.md.
      if (smoke_) {
        openLauncher();
        query_.set("s");
        invalidate();
        return;
      }
      startWirelessSmoke();
    };
    options.ended = [this](ui::WindowHost::End end) {
      if (end == ui::WindowHost::End::Failed) {
        result = 1;
      }
      stop();
    };
    options.idle = [this] { stopIfIdle(); };
    return options;
  }
  void stopIfIdle() {
    if (!running_ && !work_ && bar_.idle()) {
      executor_.stop();
    }
  }
  void fail(const char *message) {
    base::logError("%s", message);
    result = 1;
    stop();
  }
  void invalidate() { bar_.invalidate(); }
  // Starts a program through the Loader: `name` resolves as a bare name or an absolute path, and
  // `arguments` begins with the program's own name.
  base::Task launch(std::string name, std::vector<std::string> arguments) {
    Work held(*this);
    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok()) {
      status_ = "Loader unavailable";
      invalidate();
      co_return;
    }
    base::Channel channel = opened.handles.service.take();
    base::rpc::Client transport(executor_, std::move(channel), rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(transport);
    transport.start();
    auto request = loader.launchRequest();
    request.setName(name.c_str());
    auto list = request.initArguments(static_cast<unsigned>(arguments.size()));
    for (unsigned index = 0; index < arguments.size(); ++index) {
      list.set(index, arguments[index].c_str());
    }
    unsigned count = 0;
    while (environment_ && environment_[count]) {
      ++count;
    }
    auto environment = request.initEnvironment(count);
    for (unsigned i = 0; i < count; ++i) {
      environment.set(i, environment_[i]);
    }
    // A command-line program gets a Terminal window of its own, since the launcher has no terminal
    // to give it.
    request.setTerminal(true);
    auto launched = co_await request.send();
    transport.stop();
    if (launched.ok()) {
      base::Process child = launched.handles.process.take();
      status_.clear();
    } else {
      status_ = "Could not launch " + name;
      base::logError("%s (%ld)", status_.c_str(), static_cast<long>(launched.status()));
    }
    invalidate();
  }
  base::Task clock() {
    Work held(*this);
    timer_ = base::Timer::create();
    while (running_) {
      auto seconds = ui::names(bar_.tooltipTarget(), "clock") ? 1 : 60 - std::time(nullptr) % 60;
      timer_.setAfter(std::chrono::microseconds(seconds * 1000000));
      auto outcome = co_await base::Awaitable(executor_, timer_.handle());
      if (!running_ || outcome != SystemCallError::kSuccess) {
        co_return;
      }
      invalidate();
    }
  }
  // The power service, opened once and kept. Absent on a machine without one, meaning no battery
  // reading, and nothing the menu asks for can be done.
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

    auto powerChannel = opened.handles.service.take();
    powerTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(powerChannel),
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

    auto compositorChannel = opened.handles.service.take();
    compositorTransport_ = std::make_unique<base::rpc::Client>(
        executor_, std::move(compositorChannel), rpc::Compositor::kInterfaceId);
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
    auto audioChannel = opened.handles.service.take();
    audioTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(audioChannel),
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

  static WirelessModel::Security securityOf(::Wireless::Security security) {
    switch (security) {
    case ::Wireless::Security::OPEN:
      return WirelessModel::Security::Open;
    case ::Wireless::Security::WPA2_PERSONAL:
      return WirelessModel::Security::Wpa2;
    case ::Wireless::Security::WEP:
      return WirelessModel::Security::Wep;
    case ::Wireless::Security::WPA3_PERSONAL:
      return WirelessModel::Security::Wpa3;
    case ::Wireless::Security::ENTERPRISE:
      return WirelessModel::Security::Enterprise;
    }
    return WirelessModel::Security::Enterprise;
  }
  static std::string ssidOf(capnp::Data::Reader bytes) {
    if (bytes.size() == 0) {
      return {};
    }
    return std::string(reinterpret_cast<const char *>(bytes.begin()), bytes.size());
  }
  static capnp::Data::Reader dataOf(const std::string &bytes) {
    return capnp::Data::Reader(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size());
  }
  static std::string failureText(::Wireless::Failure failure, uint16_t reason) {
    switch (failure) {
    case ::Wireless::Failure::NONE:
      return {};
    case ::Wireless::Failure::NOT_FOUND:
      return "Network not found";
    case ::Wireless::Failure::REJECTED:
      return "Access point refused the connection (" + std::to_string(reason) + ")";
    case ::Wireless::Failure::NO_ANSWER:
      return "Access point stopped answering";
    case ::Wireless::Failure::WRONG_KEY:
      return "Incorrect password";
    case ::Wireless::Failure::DEAUTHENTICATED:
      return "Access point disconnected Wi-Fi (" + std::to_string(reason) + ")";
    case ::Wireless::Failure::LOST:
      return "Lost the access point";
    }
    return "Could not connect";
  }
  void invalidateWireless() { invalidate(); }
  void showWireless(::WirelessNetworks::StatusResults::Reader status) {
    auto &wifi = model_.wireless;
    auto previous = wifi.selected;
    wifi.off = status.getOff();
    wifi.radios.clear();
    for (auto entry : status.getRadios()) {
      WirelessModel::Radio radio;
      radio.name = entry.getName().cStr();
      radio.managed = entry.getManaged();
      radio.paused = entry.getPaused();
      radio.off = entry.getRadioOff();
      radio.ssid = ssidOf(entry.getSsid());
      switch (entry.getState()) {
      case ::Wireless::State::IDLE:
        radio.state = WirelessModel::State::Idle;
        break;
      case ::Wireless::State::JOINING:
        radio.state = WirelessModel::State::Joining;
        break;
      case ::Wireless::State::JOINED:
        radio.state = WirelessModel::State::Joined;
        break;
      }
      radio.failure = failureText(entry.getFailure(), entry.getReason());
      radio.signal = entry.getSignal();
      radio.channel = entry.getChannel().getNumber();
      radio.bitsPerSecond = entry.getBitsPerSecond();
      wifi.radios.push_back(std::move(radio));
    }
    wifi.reconcile();
    wifi.known.clear();
    for (auto entry : status.getKnown()) {
      wifi.known.push_back(
          {ssidOf(entry.getSsid()), securityOf(entry.getSecurity()), 0, entry.getHidden()});
    }
    if (previous != wifi.selected || !wifi.available()) {
      wifi.networks.clear();
      wifi.scanned = false;
    }
    invalidateWireless();
    startWirelessSmoke();
  }
  void startWirelessSmoke() {
    if (wirelessSmoke_ && presented_ && !wirelessSmokeStarted_ && !model_.wireless.radios.empty()) {
      wirelessSmokeStarted_ = true;
      model_.wireless.open();
    }
  }
  base::Async<bool> readWireless() {
    if (!wirelessClient_ || !running_) {
      co_return false;
    }
    auto response = co_await wirelessClient_->statusRequest().send();
    if (!response.ok() || !running_) {
      co_return false;
    }
    showWireless(response.results());
    co_return true;
  }
  base::Task followWireless() {
    Work held(*this);
    auto opened = co_await base::openService(executor_, "wireless");
    if (!opened.ok() || !running_) {
      co_return;
    }
    auto wirelessChannel = opened.handles.service.take();
    wirelessTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(wirelessChannel),
                                                             rpc::WirelessNetworks::kInterfaceId);
    wirelessClient_ = std::make_unique<rpc::WirelessNetworks::Client>(*wirelessTransport_);
    wirelessTransport_->start();
    uint64_t generation = 0;
    while (running_) {
      auto request = wirelessClient_->statusRequest();
      request.setSince(generation);
      auto response = co_await request.send();
      if (!running_) {
        co_return;
      }
      if (!response.ok()) {
        model_.wireless.radios.clear();
        model_.wireless.message = "Wi-Fi service unavailable";
        invalidateWireless();
        co_return;
      }
      generation = response.results().getGeneration();
      showWireless(response.results());
    }
  }
  base::Task scanWireless() {
    Work held(*this);
    auto &wifi = model_.wireless;
    if (!wirelessClient_ || wifi.scanning || wifi.busy) {
      co_return;
    }
    wifi.scanning = true;
    wifi.message.clear();
    invalidateWireless();
    auto read = co_await readWireless();
    if (read && running_ && wifi.available()) {
      auto radio = wifi.selected;
      auto request = wirelessClient_->scanRequest();
      request.setRadio(radio.c_str());
      auto response = co_await request.send();
      if (!running_) {
        co_return;
      }
      if (radio == wifi.selected && wifi.available()) {
        wifi.networks.clear();
        wifi.scanned = response.ok();
        if (response.ok()) {
          for (auto entry : response.results().getNetworks()) {
            wifi.networks.push_back({ssidOf(entry.getSsid()), securityOf(entry.getSecurity()),
                                     entry.getSignal(), false});
          }
        } else {
          wifi.message = "Could not scan for networks";
        }
      }
    }
    if (running_ && !read) {
      wifi.message = "Wi-Fi service unavailable";
    }
    wifi.scanning = false;
    invalidateWireless();
  }
  void joinDialog(WirelessModel::Network network, bool manual) {
    auto &wifi = model_.wireless;
    if (wifi.busy) {
      return;
    }
    wifi.joining = std::move(network);
    wifi.manual = manual;
    wifi.ssid.set("");
    wifi.password.set("");
    wifi.unprotected.set(false);
    wifi.hidden.set(manual);
    wifi.message.clear();
    openSurface(Surface::Join);
  }
  enum class WirelessAction { Toggle, Leave, Forget, JoinKnown, Join };
  void beginWireless(WirelessAction action, WirelessModel::Network network = {},
                     std::string password = {}) {
    if (!wirelessClient_ || model_.wireless.busy) {
      return;
    }
    model_.wireless.busy = true;
    model_.wireless.message.clear();
    invalidateWireless();
    executor_.spawn(changeWireless(action, std::move(network), std::move(password),
                                   model_.wireless.selected, !model_.wireless.off,
                                   surfaceRevision_));
  }
  base::Task changeWireless(WirelessAction action, WirelessModel::Network network,
                            std::string password, std::string radio, bool off, uint64_t revision) {
    Work held(*this);
    SystemCallError error = SystemCallError::kSuccess;
    std::string failure;
    switch (action) {
    case WirelessAction::Toggle: {
      auto request = wirelessClient_->setOffRequest();
      request.setOff(off);
      error = (co_await request.send()).status();
      break;
    }
    case WirelessAction::Leave: {
      auto request = wirelessClient_->leaveRequest();
      request.setRadio(radio.c_str());
      error = (co_await request.send()).status();
      break;
    }
    case WirelessAction::Forget: {
      auto request = wirelessClient_->forgetRequest();
      request.setSsid(dataOf(network.ssid));
      error = (co_await request.send()).status();
      break;
    }
    case WirelessAction::JoinKnown: {
      auto request = wirelessClient_->joinKnownRequest();
      request.setRadio(radio.c_str());
      request.setSsid(dataOf(network.ssid));
      auto response = co_await request.send();
      error = response.status();
      if (response.ok()) {
        failure = failureText(response.results().getFailure(), response.results().getReason());
      }
      break;
    }
    case WirelessAction::Join: {
      auto request = wirelessClient_->joinRequest();
      request.setRadio(radio.c_str());
      request.setSsid(dataOf(network.ssid));
      request.setSecurity(network.security == WirelessModel::Security::Open
                              ? ::Wireless::Security::OPEN
                              : ::Wireless::Security::WPA2_PERSONAL);
      request.setPassphrase(password.c_str());
      request.setHidden(network.hidden);
      std::fill(password.begin(), password.end(), '\0');
      auto response = co_await request.send();
      error = response.status();
      if (response.ok()) {
        failure = failureText(response.results().getFailure(), response.results().getReason());
      }
      break;
    }
    }
    if (!running_) {
      co_return;
    }
    auto &wifi = model_.wireless;
    if (error != SystemCallError::kSuccess) {
      failure = error == SystemCallError::kNotReady   ? "Wi-Fi is unavailable"
                : error == SystemCallError::kNotFound ? "Radio or saved network not found"
                : error == SystemCallError::kInvalid  ? "Check the network name and password"
                                                      : "Could not change Wi-Fi";
    }
    wifi.message = std::move(failure);
    (void)co_await readWireless();
    if (!running_) {
      co_return;
    }
    wifi.busy = false;
    invalidateWireless();
    auto joining = shown_ == Surface::Join && surfaceRevision_ == revision;
    if (action == WirelessAction::Join && wifi.message.empty() && joining) {
      closeSurface();
    } else if (auto *dialog = bar_.popup("join");
               dialog && joining && dialog->tree().focus().empty()) {
      dialog->tree().key(ui::Key::Tab);
      invalidate();
    }
    if (action == WirelessAction::Toggle && wifi.available() && shown_ == Surface::Wireless) {
      executor_.spawn(scanWireless());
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

  // Returns once the machine has woken, or with why it did not sleep. See services/power.md.
  base::Task suspendMachine() {
    Work held(*this);
    closeSurface();

    auto *power = co_await reachPower();
    if (!power) {
      status_ = "No power service";
      invalidate();
      co_return;
    }

    auto request = power->suspendRequest();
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
    status_ = (error == SystemCallError::kNoCall) ? "This machine cannot sleep" : "Could not sleep";
    invalidate();
  }

  // The notification a brightness or volume key shows: the level, at the right under the bar, until
  // kNoticeTime after the last such key. Only the keys show one; see apps/shell/launcher.md.
  enum class Notice { kBrightness, kVolume };
  static constexpr auto kNoticeTime = std::chrono::milliseconds(1500);
  static constexpr float kNoticeWidth = 240;

  void notify(Notice kind) {
    // A key for a level the shell cannot show, as on a display without a backlight.
    if ((kind == Notice::kBrightness && !model_.backlight) ||
        (kind == Notice::kVolume && !model_.audio)) {
      return;
    }
    notice_ = kind;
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

  ui::Popup noticePopup(Notice kind) {
    auto brightness = kind == Notice::kBrightness;
    auto percent = brightness ? model_.brightness.get() : model_.volume.get();
    auto text = std::to_string(std::lround(percent)) + "%";
    auto shown = ui::label("percent", text);
    shown.width = model_.measure ? std::ceil(model_.measure("100%")) : 32.0f;
    auto content = ui::row("notice",
                           {ui::icon("glyph", brightness ? ui::Icon::Brightness : ui::Icon::Volume,
                                     brightness ? "Brightness" : "Volume"),
                            notice::meter("meter", percent), std::move(shown)},
                           {.gap = 10});
    auto popup = ui::hud("notice", std::move(content), kNoticeWidth, 22 + 2 * Model::kPadding,
                         ui::HudPlace::Notification);
    popup.title = brightness ? "Brightness" : "Volume";
    popup.padding = Model::kPadding;
    popup.interactive = false;
    popup.colors = hudColors_;
    return popup;
  }

  // The launcher: a tree of menus and actions, searched as it is typed in, shown as a HUD surface
  // the compositor places. See apps/shell/launcher.md.

  static int64_t seconds() { return static_cast<int64_t>(std::time(nullptr)); }

  void toggleLauncher() {
    if (launcherOpen_) {
      closeLauncher();
    } else {
      openLauncher();
    }
  }

  void openLauncher() {
    closeSurface();
    loadHistory();
    launcher_.reset(seconds());
    query_.set("");
    first_ = 0;
    launcherOpen_ = true;
    invalidate();
  }

  void closeLauncher() {
    if (!launcherOpen_) {
      return;
    }
    launcherOpen_ = false;
    query_.set("");
    invalidate();
  }

  // The names of every program in the system's Apps directory, which is sealed, so it is read once:
  // a name the Run row starts with puts it first.
  void findInstalled() {
    if (DIR *directory = ::opendir("/Desktop/Apps")) {
      while (auto *entry = ::readdir(directory)) {
        std::string name = entry->d_name;
        if (name != "." && name != "..") {
          installed_.push_back(folded(std::move(name)));
        }
      }
      ::closedir(directory);
    }
    launcher_.setInstalled([this](std::string_view name) {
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

  static std::string folded(std::string name) {
    for (auto &character : name) {
      character = launcher::fold(character);
    }
    return name;
  }

  // The tree the launcher shows: Apps, from the catalog, and Power.
  void rebuildLauncher() {
    launcher::Item root;
    root.kind = launcher::Item::Kind::kMenu;

    launcher::Item apps;
    apps.kind = launcher::Item::Kind::kMenu;
    apps.name = "Apps";
    apps.identity = "apps";
    apps.keywords = {"applications", "programs"};
    // A bundle's icons may have changed with it, so every set is opened again.
    iconSets_.clear();
    appIcons_.clear();
    for (const auto &entry : catalog_.entries()) {
      launcher::Item app;
      app.name = entry.name;
      // As workspaces.md identifies a program: its name under /Desktop, its path in a bundle.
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
        std::vector<std::string> arguments{entry.program};
        arguments.insert(arguments.end(), entry.arguments.begin(), entry.arguments.end());
        status_.clear();
        executor_.spawn(launch(entry.path, std::move(arguments)));
      };
      apps.children.push_back(std::move(app));
    }
    root.children.push_back(std::move(apps));

    launcher::Item power;
    power.kind = launcher::Item::Kind::kMenu;
    power.name = "Power";
    power.identity = "power";
    auto action = [](std::string name, std::string identity, std::vector<std::string> keywords,
                     bool destructive, std::function<void()> run) {
      launcher::Item item;
      item.name = std::move(name);
      item.identity = std::move(identity);
      item.keywords = std::move(keywords);
      item.destructive = destructive;
      item.run = std::move(run);
      return item;
    };
    power.children.push_back(action("Sleep", "power/sleep", {"suspend"}, false,
                                    [this] { executor_.spawn(suspendMachine()); }));
    power.children.push_back(action("Shut Down", "power/shutdown",
                                    {"power off", "turn off", "halt"}, true,
                                    [this] { executor_.spawn(stopMachine(false)); }));
    power.children.push_back(action("Restart", "power/restart", {"reboot"}, true,
                                    [this] { executor_.spawn(stopMachine(true)); }));
    root.children.push_back(std::move(power));

    launcher_.setRoot(std::move(root));
    if (launcherOpen_) {
      invalidate();
    }
  }

  // History is kept with the person's other settings, on the user volume, which may attach after
  // the shell starts; until it has been read, nothing is written over it.
  static constexpr const char *kHistoryFile = "/User/Settings/Launcher.json";

  void loadHistory() {
    if (historyRead_) {
      return;
    }
    struct stat user{};
    if (::stat("/User", &user) != 0 || !S_ISDIR(user.st_mode)) {
      return;
    }
    historyRead_ = true;
    std::string text;
    const int descriptor = ::open(kHistoryFile, O_RDONLY);
    if (descriptor < 0) {
      return;
    }
    char buffer[4096];
    for (;;) {
      auto count = ::read(descriptor, buffer, sizeof(buffer));
      if (count <= 0) {
        break;
      }
      text.append(buffer, static_cast<size_t>(count));
    }
    ::close(descriptor);

    settings::Value value;
    settings::Diagnostic error;
    const settings::Value *uses = nullptr;
    if (!settings::parseJson(text, value, error) || !(uses = value.find("uses")) ||
        !uses->isObject()) {
      base::logWarning("%s is not the launcher's history; it is started again.", kHistoryFile);
      return;
    }
    std::map<std::string, launcher::History::Use> restored;
    for (const auto &[identity, use] : uses->asObject()) {
      const auto *count = use.find("count");
      const auto *last = use.find("last");
      if (count && count->isInteger() && count->asInteger() > 0 && last && last->isInteger()) {
        restored[identity] = {static_cast<uint32_t>(count->asInteger()), last->asInteger()};
      }
    }
    launcher_.history().restore(std::move(restored));
  }

  void saveHistory() {
    if (!historyRead_) {
      return;
    }
    settings::Value::Object uses;
    for (const auto &[identity, use] : launcher_.history().uses()) {
      uses.emplace_back(identity, settings::Value(settings::Value::Object{
                                      {"count", settings::Value(static_cast<int64_t>(use.count))},
                                      {"last", settings::Value(use.last)}}));
    }
    std::string text;
    settings::Diagnostic error;
    if (!settings::formatJson(
            settings::Value(settings::Value::Object{{"uses", settings::Value(std::move(uses))}}),
            text, error)) {
      return;
    }
    ::mkdir("/User/Settings", 0700);
    auto temporary = std::string(kHistoryFile) + ".new";
    const int descriptor = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (descriptor < 0) {
      return;
    }
    auto written = ::write(descriptor, text.data(), text.size());
    ::close(descriptor);
    if (written != static_cast<ssize_t>(text.size()) ||
        ::rename(temporary.c_str(), kHistoryFile) != 0) {
      base::logWarning("Could not keep the launcher's history in %s.", kHistoryFile);
      ::unlink(temporary.c_str());
    }
  }

  // Carries out what the model asked for after a key or a click.
  void apply(const launcher::Outcome &outcome, bool chose) {
    auto run = outcome.action ? outcome.action->run : std::function<void()>();
    auto command = outcome.command;
    if (outcome.query) {
      query_.set(*outcome.query);
      first_ = 0;
    }
    if (chose) {
      saveHistory();
    }
    if (outcome.close) {
      closeLauncher();
    }
    if (run) {
      run();
    }
    if (!command.empty()) {
      status_.clear();
      auto name = command.front();
      executor_.spawn(launch(std::move(name), std::move(command)));
    }
    invalidate();
  }

  // The launcher's keys, before its search field sees them: what moves the selection, chooses,
  // goes into and out of menus, and closes it. Right and Backspace are the field's unless nothing
  // is typed.
  bool launcherKey(const window::Event &event) {
    if (event.kind != window::Input::kKey ||
        event.keyAction == static_cast<uint8_t>(::KeyAction::RELEASE)) {
      return false;
    }
    launcher::Key key;
    switch (static_cast<::Key>(event.key)) {
    case ::Key::UP:
      key = launcher::Key::kUp;
      break;
    case ::Key::DOWN:
      key = launcher::Key::kDown;
      break;
    case ::Key::ENTER:
    case ::Key::KP_ENTER:
      key = launcher::Key::kEnter;
      break;
    case ::Key::RIGHT:
      key = launcher::Key::kRight;
      break;
    case ::Key::BACKSPACE:
      key = launcher::Key::kBackspace;
      break;
    case ::Key::ESCAPE:
      key = launcher::Key::kEscape;
      break;
    default:
      return false;
    }
    auto now = seconds();
    launcher_.type(query_.get(), now);
    auto outcome = launcher_.key(key, now);
    auto taken = key == launcher::Key::kUp || key == launcher::Key::kDown ||
                 key == launcher::Key::kEnter || key == launcher::Key::kEscape || outcome.changed ||
                 outcome.close;
    apply(outcome, key == launcher::Key::kEnter);
    return taken;
  }

  // The rows shown, at most kLauncherRows, scrolled so the selected one is among them.
  static constexpr size_t kLauncherRows = 10;
  static constexpr float kLauncherWidth = 520;
  static constexpr float kLauncherGap = 6;

  ui::Popup launcherPopup() {
    auto now = seconds();
    if (launcher_.type(query_.get(), now)) {
      first_ = 0;
    }
    const auto &rows = launcher_.rows();
    auto selected = launcher_.selected();
    if (selected < first_) {
      first_ = selected;
    } else if (selected >= first_ + kLauncherRows) {
      first_ = selected + 1 - kLauncherRows;
    }
    first_ = std::min(first_, rows.size() > kLauncherRows ? rows.size() - kLauncherRows : 0);

    auto path = launcher_.path();
    std::string hint = "Search";
    if (!path.empty()) {
      hint = path.front();
      for (size_t index = 1; index < path.size(); ++index) {
        hint += " › " + path[index];
      }
    }
    auto field = ui::field("search", hint, query_.bind(), {.compact = true, .maxLength = 256});
    std::vector<ui::Element> children;

    auto wheel = [this](float distance) {
      auto count = launcher_.rows().size();
      if (count <= kLauncherRows) {
        return false;
      }
      auto by = static_cast<int64_t>(std::lround(distance / launcher::RowControl::kHeight));
      by = by ? by : (distance > 0 ? 1 : -1);
      auto next = std::clamp<int64_t>(static_cast<int64_t>(first_) + by, 0,
                                      static_cast<int64_t>(count - kLauncherRows));
      if (static_cast<size_t>(next) == first_) {
        return false;
      }
      first_ = static_cast<size_t>(next);
      // The selection stays shown, so scrolling past it moves it.
      auto selected = launcher_.selected();
      if (selected < first_ || selected >= first_ + kLauncherRows) {
        launcher_.selectIndex(selected < first_ ? first_ : first_ + kLauncherRows - 1);
      }
      invalidate();
      return true;
    };

    auto shown = std::min(rows.size(), first_ + kLauncherRows);
    for (size_t index = first_; index < shown; ++index) {
      const auto &row = rows[index];
      launcher::Look look;
      look.name = row.name;
      look.detail = row.path;
      look.menu = row.kind == launcher::Row::Kind::kMenu;
      look.selected = index == selected;
      look.confirming = look.selected && launcher_.confirming() == row.identity;
      if (row.item && row.item->application) {
        look.picture = launcher::Picture::kApplication;
        if (auto found = appIcons_.find(row.identity); found != appIcons_.end()) {
          look.icon = found->second;
        }
      } else if (row.identity == "apps") {
        look.picture = launcher::Picture::kLauncher;
      } else if (row.identity.starts_with("power")) {
        look.picture = launcher::Picture::kPower;
      }
      children.push_back(
          launcher::row("row-" + std::to_string(index), std::move(look),
                        {model_.lifetime.token(),
                         [this, index] { apply(launcher_.choose(index, seconds()), true); }},
                        wheel));
    }
    if (rows.empty()) {
      auto empty = ui::label("empty", "Nothing here", ui::LabelStyle::Secondary);
      empty.height = launcher::RowControl::kHeight;
      children.push_back(std::move(empty));
    }

    // The field, then the rows touching one another, as a list's are.
    auto count = static_cast<float>(std::max<size_t>(1, shown - first_));
    auto height = 2 * Model::kPadding + 22 + kLauncherGap + count * launcher::RowControl::kHeight;
    auto content = ui::column(
        "launcher", {std::move(field), ui::column("rows", std::move(children), {.gap = 0})},
        {.gap = kLauncherGap});
    auto popup =
        ui::hud("launcher", std::move(content), kLauncherWidth, height, ui::HudPlace::Launcher,
                {model_.lifetime.token(), [this] { closeLauncher(); }});
    popup.title = "Launcher";
    popup.padding = Model::kPadding;
    popup.focus = true;
    popup.colors = hudColors_;
    popup.intercept = [this](const window::Event &event) { return launcherKey(event); };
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

  // Shows a surface, in place of any other: the bar's view declares it as a popup for as long as it
  // is shown.
  void openSurface(Surface kind) {
    if (shown_ == Surface::Join) {
      model_.wireless.password.set("");
    }
    shown_ = kind;
    ++surfaceRevision_;
    invalidate();
  }

  void closeSurface() {
    if (!shown_) {
      return;
    }
    if (shown_ == Surface::Join) {
      model_.wireless.password.set("");
    }
    shown_.reset();
    invalidate();
  }

  // The bar, with the surface showing declared on the element it hangs from. Closing the surface
  // releases its window and tree, which takes the field history with it, including a password's
  // undo snapshots.
  ui::Element view() {
    auto bar = model_.view();
    if (notice_) {
      bar.popups.push_back(noticePopup(*notice_));
    }
    // Declared on the launcher's icon, so a click there that dismisses it does not open it again.
    if (launcherOpen_) {
      for (auto &child : bar.children) {
        if (child.key == "launcher") {
          child.popups.push_back(launcherPopup());
        }
      }
    }
    if (!shown_) {
      return bar;
    }
    auto [anchor, popup] = surface(*shown_);
    auto attach = [&](auto &&self, ui::Element &element) -> bool {
      if (element.key == anchor) {
        element.popups.push_back(std::move(popup));
        return true;
      }
      for (auto &child : element.children) {
        if (self(self, child)) {
          return true;
        }
      }
      return false;
    };
    attach(attach, bar);
    return bar;
  }

  // A surface's popup, and the element it is declared on.
  std::pair<ui::Id, ui::Popup> surface(Surface kind) {
    float width = 0;
    float height = 0;
    const char *title = "";
    ui::Element content;
    switch (kind) {
    case Surface::Brightness:
    case Surface::Volume:
      width = Model::kLevelWidth;
      height = Model::kLevelHeight;
      title = kind == Surface::Volume ? "Volume" : "Brightness";
      content = kind == Surface::Volume ? model_.volumeView() : model_.brightnessView();
      break;
    case Surface::Workspaces:
      width = Model::kWorkspacesWidth;
      height = Model::workspacesHeight(model_.workspaces.size());
      title = "Workspaces";
      content = model_.workspacesView();
      break;
    case Surface::Rename:
      width = Model::kRenameWidth;
      height = Model::kRenameHeight;
      title = "Rename Workspace";
      content = model_.renameView();
      break;
    case Surface::Wireless:
      width = WirelessModel::kWidth;
      height = 360;
      title = "Wi-Fi";
      content = model_.wireless.menuView();
      break;
    case Surface::Saved:
      width = WirelessModel::kWidth;
      content = model_.wireless.savedView();
      height = std::min(360.0f, ui::menuHeight(content));
      title = "Saved Networks";
      break;
    case Surface::Join:
      width = WirelessModel::kWidth;
      height = WirelessModel::joinHeight(model_.wireless.manual);
      title = "Connect to Wi-Fi";
      content = model_.wireless.joinView();
      break;
    }
    if (kind == Surface::Workspaces) {
      width = std::max(width, ui::menuWidth(content, model_.measure));
    }

    // Closing a surface some other way leaves the bar's state saying it is shown, unless this
    // forgets it. A newer surface has replaced it if the kind no longer matches.
    ui::Action dismissed{model_.lifetime.token(), [this, kind] {
                           if (shown_ == kind) {
                             closeSurface();
                           }
                         }};

    // The dialogs are the panel's, which the compositor centers over the screen and frames; the
    // menus and sliders hang from the bar below the icon that opened them. A dialog's close button
    // is Cancel, as Escape is in the Wi-Fi one.
    auto dialog = kind == Surface::Rename || kind == Surface::Join;
    auto popup = dialog ? ui::dialog(surfaceId(kind), title, std::move(content), width, height,
                                     std::move(dismissed))
                        : ui::popup(surfaceId(kind), std::move(content), width, height,
                                    std::move(dismissed));
    popup.title = title;
    popup.padding = Model::kPadding;
    popup.belowWindow = true;
    popup.align = kind == Surface::Workspaces ? ui::PopupAlign::Start : ui::PopupAlign::Center;
    popup.escape = kind == Surface::Join;

    // Sliders and the dialog's first field take the keys at once, so arrows adjust a level and
    // typing edits without a click first.
    popup.focus = kind == Surface::Brightness || kind == Surface::Volume ||
                  kind == Surface::Rename || kind == Surface::Join;
    popup.failed = {model_.lifetime.token(), [this, kind, title] {
                      if (shown_ == kind) {
                        shown_.reset();
                      }
                      status_ = std::string("Could not open the ") + title;
                    }};

    // An overlay draws its own edge, since overlays have no compositor frame; otherwise a slider
    // would be an unbounded patch of the panel's color. Menus draw theirs, and the dialogs have
    // frames.
    if (kind == Surface::Brightness || kind == Surface::Volume) {
      popup.decorate = [this](SkCanvas &canvas, ui::Faces &, const window::Configuration &) {
        auto size = canvas.getBaseLayerSize();
        SkPaint outline;
        outline.setColor(drawing::opaque(appearance_.current().colors.shadow));
        outline.setStyle(SkPaint::kStroke_Style);
        canvas.drawRect(
            SkRect::MakeWH(static_cast<float>(size.width()), static_cast<float>(size.height())),
            outline);
      };
    }
    if (smoke_ || wirelessSmoke_) {
      popup.presented = [this, kind] { surfaceDrawn(kind); };
    }
    const char *anchor = dialog                                                ? "bar"
                         : kind == Surface::Workspaces                         ? "workspace"
                         : kind == Surface::Volume                             ? "volume"
                         : kind == Surface::Wireless || kind == Surface::Saved ? "wireless"
                                                                               : "brightness";
    return {anchor, std::move(popup)};
  }

  static const char *surfaceId(Surface kind) {
    switch (kind) {
    case Surface::Brightness:
      return "brightness-level";
    case Surface::Volume:
      return "volume-level";
    case Surface::Workspaces:
      return "workspace-menu";
    case Surface::Rename:
      return "rename";
    case Surface::Wireless:
      return "wireless-menu";
    case Surface::Saved:
      return "saved-networks";
    case Surface::Join:
      return "join";
    }
    return "surface";
  }

  // A smoke run checks only that the surfaces it opens are drawn.
  void surfaceDrawn(Surface kind) {
    if (kind == Surface::Wireless && !model_.wireless.scanning) {
      if (!model_.wireless.scanned) {
        fail("The Wi-Fi picker could not scan");
      } else {
        base::logInfo("The Wi-Fi picker is drawn after scanning.");
        joinDialog({}, true);
      }
    } else if (kind == Surface::Join) {
      base::logInfo("The Wi-Fi connection dialog is drawn.");
      stop();
    }
  }

  // A saved change to the appearance: a new family reopens the font, a new size resizes the face at
  // the next frame, and the bar and its surface redraw in the new colors. A family that will not
  // open keeps the old one.
  void restyle() {
    fonts_.restyle(appearance_.current());
    hudColors_ = std::make_shared<const ui::Colors>(ui::hudColors(appearance_.current().colors));
    invalidate();
  }

  // The panel height, the compositor's reservation; see apps/shell/README.md. The panel is 22-unit
  // controls with 3 above and below, then a one-unit rule along its bottom edge.
  static constexpr float kBarHeight = 29;
  static constexpr float kRule = 1;
  static constexpr float kBarPadding = 3;

  base::Executor &executor_;
  char **environment_;
  bool smoke_, running_ = true, presented_ = false;
  bool wirelessSmoke_ = false, wirelessSmokeStarted_ = false;
  bool clockPointed_ = false;
  unsigned work_ = 0;
  base::Timer timer_;

  bool powerReached_ = false;
  std::unique_ptr<base::rpc::Client> powerTransport_;
  std::unique_ptr<rpc::Power::Client> powerClient_;
  // The compositor, for the brightness, and the slider's latest value while it is being sent.
  std::unique_ptr<base::rpc::Client> compositorTransport_;
  std::unique_ptr<rpc::Compositor::Client> compositorClient_;
  std::optional<double> unsentBrightness_;
  bool sendingBrightness_ = false;

  std::unique_ptr<base::rpc::Client> audioTransport_;
  std::unique_ptr<rpc::Audio::Client> audioClient_;
  std::optional<double> unsentVolume_;
  bool sendingVolume_ = false;

  std::unique_ptr<base::rpc::Client> wirelessTransport_;
  std::unique_ptr<rpc::WirelessNetworks::Client> wirelessClient_;

  // What the bar and its surfaces draw, declared before them so it outlives them.
  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();
  Model model_;
  std::string status_;
  ui::WindowHost bar_;

  // The menu, slider or dialog showing, if any, and how many have been shown. One at a time: the
  // menus and the slider are overlays, surfaces above the tiled windows that take no space, and the
  // dialogs are the panel's. See services/windows.md.
  std::optional<Surface> shown_;
  uint64_t surfaceRevision_ = 0;

  // The notification showing, if any, until when, and whether a task is waiting to hide it.
  std::optional<Notice> notice_;
  std::chrono::steady_clock::time_point noticeUntil_;
  bool noticing_ = false;
  base::Timer noticeTimer_;

  // The launcher: whether it is open, what is typed in it, the first row shown, its model, and the
  // installed programs it lists. Its colors are the HUD's.
  bool launcherOpen_ = false;
  ui::State<std::string> query_{""};
  size_t first_ = 0;
  launcher::Launcher launcher_;
  bool historyRead_ = false;
  std::vector<std::string> installed_;
  applications::Catalog catalog_;
  std::unique_ptr<applications::Watcher> catalogWatcher_;
  std::map<std::string, std::unique_ptr<drawing::Icons>> iconSets_;
  std::map<std::string, std::shared_ptr<const drawing::Icon>> appIcons_;
  std::shared_ptr<const ui::Colors> hudColors_ =
      std::make_shared<const ui::Colors>(ui::hudColors(appearance_.current().colors));
};
} // namespace desktop::shell
int main(int argc, char **argv, char **envp) {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  desktop::shell::Application app(executor, envp,
                                  argc == 2 && std::string_view(argv[1]) == "--smoke",
                                  argc == 2 && std::string_view(argv[1]) == "--smoke-wireless");
  executor.spawn(app.start());
  executor.run();
  app.close();
  return app.result;
}
