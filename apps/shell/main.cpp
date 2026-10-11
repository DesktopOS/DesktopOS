#include "model.h"
#include <algorithm>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <cstdio>
#include <ctime>
#include <drawing/skia.h>
#include <keyboard.capnp.h>
#include <loader.rpc.h>
#include <optional>
#include <playback.rpc.h>
#include <power.capnp.h>
#include <power.rpc.h>
#include <service_registry.rpc.h>
#include <string>
#include <ui/host.h>
#include <utility>
#include <vector>
#include <window.rpc.h>
#include <window/window.h>
#include <wirelessnetworks.capnp.h>
#include <wirelessnetworks.rpc.h>

namespace desktop::shell {

// What a surface the bar opens holds: the power menu, the brightness and volume sliders, workspace
// controls, or Wi-Fi controls.
enum class Surface { Menu, Brightness, Volume, Workspaces, Rename, Wireless, Saved, Join };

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
                                           executor, [this] { return model_.view(); }, fonts_,
                                           pictures_, appearance_.current().colors, barOptions()) {
    // Buttons and menus are as wide as their labels, measured with the faces the windows draw with.
    model_.measure = [this](std::string_view value) {
      auto *current = fonts_.current();
      return current ? current->measure(value) : 0.0f;
    };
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
    model_.sleep = [this] { executor_.spawn(suspendMachine()); };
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
    auto &wifi = model_.wireless;
    wifi.open = [this] {
      executor_.spawn(openSurface(Surface::Wireless));
      executor_.spawn(scanWireless());
    };
    wifi.dismiss = [this] { closeSurface(); };
    wifi.toggle = [this] { beginWireless(WirelessAction::Toggle); };
    wifi.scan = [this] { executor_.spawn(scanWireless()); };
    wifi.leave = [this] { beginWireless(WirelessAction::Leave); };
    wifi.saved = [this] { executor_.spawn(openSurface(Surface::Saved)); };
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
    bar_.stop();
    timer_.close();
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
    releasedSurface();

    // Otherwise the coroutine parked in Power.watch is never answered -- that call does not return
    // until there has been an event -- and the Work it holds keeps the executor running for ever.
    if (powerTransport_) {
      powerTransport_->stop();
    }
    stopIfIdle();
  }
  void close() {
    if (surface_) {
      surface_->close();
      surface_.reset();
    }
    bar_.close();
  }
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
    // The launcher's field takes the keys at once.
    bar_.tree().key(ui::Key::Tab);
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
    options.handled = [this](const window::Event &, bool changed) {
      if (changed) {
        status_.clear();
      }
      // The clock's tooltip shows the seconds, so it ticks every second while it is pointed at.
      auto clock = bar_.tooltipTarget() == "clock";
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
      // After the Launch button, which the workspace name before the field moves along.
      if (const auto *launch = bar_.tree().find("launch");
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

      // A smoke run then opens the power menu and stops once it has drawn, so it covers everything
      // the bar does: the panel, the overlay under the icon that opens it, and both painted.
      // Stopping at the bar would leave the overlay path untested. See apps/shell/README.md.
      if (smoke_) {
        executor_.spawn(openSurface(Surface::Menu));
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
  base::Task launch(std::string name) {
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
    // A command-line program gets a Terminal window of its own, since the bar has no terminal to
    // give it.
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
      auto seconds = bar_.tooltipTarget() == "clock" ? 1 : 60 - std::time(nullptr) % 60;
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
  void invalidateWireless() {
    invalidate();
    if (surface_ && (surfaceKind_ == Surface::Wireless || surfaceKind_ == Surface::Saved ||
                     surfaceKind_ == Surface::Join)) {
      invalidateSurface();
    }
  }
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
    executor_.spawn(openSurface(Surface::Join));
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
    if (action == WirelessAction::Join && wifi.message.empty() && surfaceKind_ == Surface::Join &&
        surfaceRevision_ == revision) {
      closeSurface();
    } else if (surface_ && surfaceKind_ == Surface::Join && surfaceRevision_ == revision &&
               surface_->tree().focus().empty()) {
      surface_->tree().key(ui::Key::Tab);
      invalidateSurface();
    }
    if (action == WirelessAction::Toggle && wifi.available() && surface_ &&
        surfaceKind_ == Surface::Wireless) {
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

  // One surface at a time. A second request waits for the showing surface's input and render loops
  // to finish before replacing it.
  base::Task openSurface(Surface kind) {
    Work held(*this);
    bar_.quietTooltips(true);

    // The surface showing is released once its host is idle, and destroying it before then would
    // leave its loops a dangling window.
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
    if (kind == Surface::Brightness || kind == Surface::Volume) {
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
    } else if (kind == Surface::Wireless || kind == Surface::Saved) {
      width = WirelessModel::kWidth;
      height = kind == Surface::Wireless
                   ? 360
                   : std::min(360.0f, ui::menuHeight(model_.wireless.savedView()));
      title = kind == Surface::Wireless ? "Wi-Fi" : "Saved Networks";
    } else if (kind == Surface::Join) {
      width = WirelessModel::kWidth;
      height = WirelessModel::joinHeight(model_.wireless.manual);
      title = "Connect to Wi-Fi";
    }

    // The dialogs are the panel's, which the compositor centers over the screen and frames; the
    // menus and sliders are anchored popups whose contents draw their own edges.
    auto dialog = kind == Surface::Rename || kind == Surface::Join;
    if (kind == Surface::Menu || kind == Surface::Workspaces) {
      auto menu = kind == Surface::Menu ? model_.menuView() : model_.workspacesView();
      width = std::max(width, ui::menuWidth(menu, model_.measure));
    }
    // Owner-relative anchors keep popups attached to the panel and give dismissal/focus
    // restoration the same compositor contract as combo lists.
    int32_t x = 0;
    const char *anchor = kind == Surface::Menu                                 ? "power"
                         : kind == Surface::Workspaces                         ? "workspace"
                         : kind == Surface::Volume                             ? "volume"
                         : kind == Surface::Wireless || kind == Surface::Saved ? "wireless"
                                                                               : "brightness";
    if (const auto *node = bar_.tree().find(anchor)) {
      x = static_cast<int32_t>(kind == Surface::Menu ? node->bounds.x + node->bounds.width - width
                               : kind == Surface::Workspaces
                                   ? node->bounds.x
                                   : std::round(node->bounds.x + (node->bounds.width - width) / 2));
    }
    surface_ = std::make_unique<ui::WindowHost>(
        executor_, [this] { return surfaceView(); }, fonts_, pictures_,
        appearance_.current().colors, surfaceOptions(kind, title));
    if (!dialog) {
      bar_.popupTrigger(anchor);
    }
    surfaceOpening_ = true;
    auto opened = dialog
                      ? co_await bar_.window().openDialog(surface_->window(), title)
                      : co_await bar_.window().openPopup(
                            surface_->window(),
                            {x, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(kBarHeight)},
                            static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    if (opened && dialog && surface_->running()) {
      opened = co_await surface_->window().setSize(static_cast<uint32_t>(width),
                                                   static_cast<uint32_t>(height));
    }
    surfaceOpening_ = false;

    // Closed while it was opening, or never opened. Nothing has started, so it goes at once.
    if (!opened || !surface_->running()) {
      surface_->stop();
      surface_->close();
      surface_.reset();
      releasedSurface();
      if (!opened && running_) {
        status_ = std::string("Could not open the ") + title;
        invalidate();
      }
      co_return;
    }

    ++surfaceRevision_;
    surfaceKind_ = kind;
    if (!surface_->start()) {
      co_return;
    }

    // Sliders and the dialog's first field take the keys at once, so arrows adjust a level and
    // typing edits without a click first.
    if (kind == Surface::Brightness || kind == Surface::Volume || kind == Surface::Rename ||
        kind == Surface::Join) {
      surface_->tree().key(ui::Key::Tab);
    }
  }

  ui::WindowHost::Options surfaceOptions(Surface kind, const char *title) {
    ui::WindowHost::Options options;
    options.name = title;
    options.padding = Model::kPadding;

    // Losing focus dismisses a menu or a slider. A press elsewhere focuses that window, which the
    // compositor decides and reports here. A dialog stays until it is answered or its close button
    // pressed, which is Cancel, as Escape is in the Wi-Fi one.
    auto dialog = kind == Surface::Rename || kind == Surface::Join;
    options.intercept = [this, kind, dialog](const window::Event &event) {
      auto escape = kind == Surface::Join && event.kind == window::Input::kKey &&
                    event.key == static_cast<uint16_t>(::Key::ESCAPE) &&
                    event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE);
      if ((event.kind == window::Input::kUnfocused && !dialog) || escape) {
        closeSurface();
        return true;
      }
      return false;
    };
    options.ended = [this](ui::WindowHost::End) { closeSurface(); };

    // An overlay draws its own edge, since overlays have no compositor frame; otherwise a slider
    // would be an unbounded patch of the panel's color. Menus draw theirs, and the dialogs have
    // frames.
    options.decorate = [this, kind](SkCanvas &canvas, ui::Faces &, const window::Configuration &) {
      if (kind == Surface::Brightness || kind == Surface::Volume) {
        auto size = canvas.getBaseLayerSize();
        SkPaint outline;
        outline.setColor(drawing::opaque(appearance_.current().colors.shadow));
        outline.setStyle(SkPaint::kStroke_Style);
        canvas.drawRect(
            SkRect::MakeWH(static_cast<float>(size.width()), static_cast<float>(size.height())),
            outline);
      }
    };
    options.presented = [this, kind] {
      if (smoke_) {
        // Both surfaces have drawn, which is all a smoke run checks.
        base::logInfo("The power menu is drawn.");
        stop();
      } else if (wirelessSmoke_) {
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
    };
    return options;
  }

  // A saved change to the appearance: a new family reopens the font, a new size resizes the face at
  // the next frame, and both windows redraw in the new colors. A family that will not open keeps
  // the old one.
  void restyle() {
    fonts_.restyle(appearance_.current());
    invalidate();
    invalidateSurface();
  }

  void closeSurface() {
    if (!surface_ || surfaceReleasing_) {
      return;
    }
    if (surfaceKind_ == Surface::Join) {
      model_.wireless.password.set("");
    }
    surface_->stop();

    // One still opening is released by openSurface once its open call returns.
    if (surfaceOpening_) {
      return;
    }
    surfaceReleasing_ = true;
    executor_.spawn(releaseSurface());
  }

  // Waits for the surface's drawing, input and popups to finish, then releases its window and tree,
  // which takes the field history with it, including a password's undo snapshots.
  base::Task releaseSurface() {
    Work held(*this);
    co_await surface_->drain();
    surface_->close();
    surface_.reset();
    surfaceReleasing_ = false;
    releasedSurface();
  }

  ui::Element surfaceView() {
    switch (surfaceKind_) {
    case Surface::Volume:
      return model_.volumeView();
    case Surface::Brightness:
      return model_.brightnessView();
    case Surface::Workspaces:
      return model_.workspacesView();
    case Surface::Rename:
      return model_.renameView();
    case Surface::Wireless:
      return model_.wireless.menuView();
    case Surface::Saved:
      return model_.wireless.savedView();
    case Surface::Join:
      return model_.wireless.joinView();
    case Surface::Menu:
      break;
    }
    return model_.menuView();
  }

  void invalidateSurface() {
    if (surface_) {
      surface_->invalidate();
    }
  }

  // Wakes the openSurface calls waiting for the surface showing to go.
  void releasedSurface() {
    bar_.quietTooltips(false);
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

  // The menu, slider or dialog, when one is showing. One at a time: the menus and the slider are
  // overlays, surfaces above the tiled windows that take no space, and the dialogs are the
  // panel's. See services/windows.md. Declared after the bar, which it is opened from.
  std::unique_ptr<ui::WindowHost> surface_;
  Surface surfaceKind_ = Surface::Menu;
  uint64_t surfaceRevision_ = 0;
  bool surfaceOpening_ = false, surfaceReleasing_ = false;
  std::vector<std::coroutine_handle<>> releaseWaiters_;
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
