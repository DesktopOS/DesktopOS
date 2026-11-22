/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The bar's meters
 *   Desktop Meters
 **********************************************************/
#include "item.h"
#include <algorithm>
#include <bar/publisher.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <chrono>
#include <exception>
#include <memory>
#include <open.capnp.h>
#include <open.rpc.h>
#include <reader.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <vector>

// The meters on the bar: the processors', memory's and GPU's use as graphs, each under its own
// bar. name while system.meters shows it, read and reckoned as Activity does. See
// services/meters.md.
namespace desktop::meters {
namespace {

// Seconds between readings, as system.meters.interval allows.
constexpr double kDefaultInterval = 2, kShortest = 1, kLongest = 10;

class Meters {
public:
  explicit Meters(base::Executor &executor) : executor_(executor), changed_(executor) {
    for (auto meter : kMeters) {
      items_.push_back(std::make_unique<Item>(*this, meter));
    }
  }

  // A connection the Shell opened to one of the meters' names. The first one starts the meters
  // following their settings, after the provider has answered, since nothing here calls out before
  // its first connection is answered.
  void connect(std::string_view service, base::Channel client) {
    for (auto &item : items_) {
      if (serviceOf(item->meter) == service) {
        item->publisher.connect(std::move(client));
      }
    }
    if (!started_) {
      started_ = true;
      executor_.spawn(follow());
    }
  }

private:
  struct Item : bar::Actions {
    Item(Meters &owner, Meter meter) : owner(owner), meter(meter) {}

    base::Async<bar::Form> activate(std::string entry) override {
      if (entry == kOpen) {
        co_await owner.openActivity(keyOf(meter));
      } else if (entry == kHide) {
        owner.save(keyOf(meter), false);
      }
      co_return bar::Form{};
    }

    Meters &owner;
    Meter meter;
    bar::Publisher publisher{owner.executor_, *this};
  };

  // Opens system.meters and follows it, then reads while any meter is shown, and waits for a
  // change while none is.
  base::Task follow() {
    settings::Diagnostic error;
    settings_ = settings::domain::open({}, "system.meters", error);
    if (!settings_ || !error.message.empty()) {
      base::logWarning("The meters' settings could not be read: %s.", error.format().c_str());
    }
    if (settings_) {
      settings_->subscribe("", [this](std::string_view, const settings::Value *,
                                      const settings::Value *) { settingsChanged(); });
      watcher_ = std::make_unique<settings::Watcher>(
          executor_, *settings_, settings::Roots{}, "system.meters",
          [](const settings::Diagnostic &failure) {
            base::logWarning("The meters' settings were not applied: %s.",
                             failure.format().c_str());
          });
    }
    publish();

    timer_ = base::Timer::create();
    for (;;) {
      if (!anyShown()) {
        // Nothing to draw: no readings, and a fresh history once a meter is shown again.
        reader_->stop();
        reader_ = std::make_unique<activity::Reader>();
        model_ = activity::Model();
        co_await changed_;
        continue;
      }
      reader_->start();
      auto sample = co_await reader_->read(executor_, {.processes = false, .power = false});
      if (!sample) {
        continue;
      }
      model_.add(std::move(*sample));
      publish();
      timer_.setAfter(std::chrono::microseconds(static_cast<int64_t>(interval() * 1e6)));
      // A settings change ends the wait early (settingsChanged), so a meter turned on is drawn at
      // once.
      if (co_await base::Awaitable(executor_, timer_.handle()) != SystemCallError::kSuccess) {
        co_return;
      }
    }
  }

  bool shown(Meter meter) const {
    if (!settings_) {
      return false;
    }
    const auto *value = settings_->get(keyOf(meter));
    return value && value->isBoolean() && value->asBoolean();
  }
  bool anyShown() const {
    return std::any_of(std::begin(kMeters), std::end(kMeters),
                       [this](Meter meter) { return shown(meter); });
  }
  double interval() const {
    const auto *value = settings_ ? settings_->get("interval") : nullptr;
    return value && value->isNumber() ? std::clamp(value->asNumber(), kShortest, kLongest)
                                      : kDefaultInterval;
  }

  void publish() {
    for (auto &item : items_) {
      item->publisher.publish(stateOf(item->meter, shown(item->meter), model_));
    }
  }

  // Shows or hides what the settings now say, and reads again at once.
  void settingsChanged() {
    publish();
    changed_.notify();
    if (timer_.handle().isValid()) {
      timer_.setAfter(std::chrono::nanoseconds(0));
    }
  }

  // Keeps a meter's setting, which the watcher then brings back here.
  void save(const char *key, bool on) {
    if (!settings_) {
      return;
    }
    settings::Diagnostic error;
    if (!settings_->set(key, settings::Value(on), error) || !settings_->save(error)) {
      base::logError("The meter setting %s was not saved: %s", key, error.format().c_str());
      return;
    }
    settingsChanged();
  }

  // Opens Activity on a meter's page, through the Open service as an activity: URL, as the launcher
  // would open it.
  base::Async<bool> openActivity(std::string page) {
    auto opened = co_await base::openService(executor_, "open");
    if (!opened.ok()) {
      base::logError("The Open service is unavailable (%ld).", static_cast<long>(opened.status()));
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    transport.start();
    auto request = broker.urlRequest();
    auto url = "activity:" + page;
    request.setUrl(url.c_str());
    auto answer = co_await request.send();
    transport.stop();
    if (!answer.ok()) {
      base::logError("Could not open Activity (%ld).", static_cast<long>(answer.status()));
      co_return false;
    }
    co_return true;
  }

  base::Executor &executor_;
  base::Waiters changed_;
  bool started_ = false;
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> watcher_;
  std::unique_ptr<activity::Reader> reader_ = std::make_unique<activity::Reader>();
  activity::Model model_;
  base::Timer timer_;
  std::vector<std::unique_ptr<Item>> items_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  explicit ProviderImplementation(Meters &meters) : meters_(meters) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::string service = context.params().getService().cStr();
    auto client = context.paramHandles.client.take();
    context.reply();
    meters_.connect(service, std::move(client));
    co_return;
  }

private:
  Meters &meters_;
};
} // namespace
} // namespace desktop::meters

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();
  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  try {
    desktop::meters::Meters meters(executor);
    desktop::meters::ProviderImplementation provided(meters);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The meters stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
