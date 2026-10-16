/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The system's time zone
 *   Desktop Time Service
 **********************************************************/
#include <base/executor.h>
#include <base/log.h>
#include <base/memory.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/zone.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <time.rpc.h>
#include <unistd.h>
#include <vector>

// Publishes the zone the system.time settings name in a page every program's C library reads, and
// rewrites it whenever the setting changes. See services/time.md.
namespace desktop::time {
namespace {
// The installed zones; see ports/tz.
constexpr char kZoneDirectory[] = "/Desktop/Data/Zoneinfo/";

// Whether `name` can only name a file under the zone directory: letters, digits and _ + - . /,
// not absolute and with no .. component.
bool plausible(const std::string &name) {
  if (name.empty() || name.size() >= sizeof(base::PublishedZone::name) || name.front() == '/' ||
      name.find("..") != std::string::npos) {
    return false;
  }
  for (char c : name) {
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
          c == '+' || c == '-' || c == '.' || c == '/')) {
      return false;
    }
  }
  return true;
}

// A zone's TZif file, or nothing if it is not installed or is not one. The C library checks the
// rest of it; this keeps a file that is plainly something else off the page.
std::vector<uint8_t> readZone(const std::string &name) {
  std::vector<uint8_t> data;
  if (!plausible(name)) {
    return data;
  }

  auto path = kZoneDirectory + name;
  int descriptor = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) {
    return data;
  }

  data.resize(sizeof(base::PublishedZone::data) + 1);
  size_t size = 0;
  for (;;) {
    auto count = read(descriptor, data.data() + size, data.size() - size);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      break;
    }
    size += static_cast<size_t>(count);
    if (size == data.size()) {
      break;
    }
  }
  close(descriptor);

  if (size > sizeof(base::PublishedZone::data) || size < 44 || memcmp(data.data(), "TZif", 4)) {
    data.clear();
  } else {
    data.resize(size);
  }
  return data;
}

// The page, mapped writable here and shared read-only.
class Published {
public:
  Published() {
    // Allocated here, since a reader may not allocate pages and the page must exist before one
    // reads it.
    pages_ = base::Pageset::create(sizeof(base::PublishedZone));
    pages_.alloc(0, sizeof(base::PublishedZone));
    vmar_ = base::Vmar::reserve(kCurrentAddressSpace, sizeof(base::PublishedZone));
    zone_ = reinterpret_cast<base::PublishedZone *>(
        vmar_.map(pages_, sizeof(base::PublishedZone), MemoryPermissions::kReadWrite,
                  MemoryCache::kWriteBack, 0, vmar_.start()));
  }

  // Replaces the zone, under the sequence count.
  void publish(const std::string &name, const std::vector<uint8_t> &data) {
    auto sequence = __atomic_load_n(&zone_->sequence, __ATOMIC_RELAXED);
    __atomic_store_n(&zone_->sequence, sequence + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);

    memset(zone_->name, 0, sizeof(zone_->name));
    memcpy(zone_->name, name.data(), name.size());
    memcpy(zone_->data, data.data(), data.size());
    zone_->length = static_cast<uint32_t>(data.size());

    __atomic_store_n(&zone_->sequence, sequence + 2, __ATOMIC_RELEASE);
  }

  base::Pageset share() const {
    return pages_.duplicate(PagesetRights::kTransfer | PagesetRights::kRead |
                            PagesetRights::kObserve);
  }

private:
  base::Pageset pages_;
  base::Vmar vmar_;
  base::PublishedZone *zone_ = nullptr;
};

class TimeImplementation : public rpc::Time::Service {
public:
  explicit TimeImplementation(base::Executor &executor) {
    settings::Diagnostic error;
    settings_ = settings::domain::open({}, "system.time", error);
    if (!settings_ || !error.message.empty()) {
      base::logWarning("The time settings could not be read: %s.", error.format().c_str());
    }

    apply();
    if (settings_) {
      settings_->subscribe("zone", [this](std::string_view, const settings::Value *,
                                          const settings::Value *) { apply(); });
      watcher_ = std::make_unique<settings::Watcher>(
          executor, *settings_, settings::Roots{}, "system.time",
          [](const settings::Diagnostic &error) {
            base::logWarning("The time settings were not applied: %s.", error.format().c_str());
          });
    }
  }

  base::rpc::Handled zone(ZoneContext context) override {
    context.results().setName(name_);
    context.handles.pages = page_.share();
    context.reply();
    co_return;
  }

private:
  // Publishes the zone the settings name, or UTC if they name none that is installed.
  void apply() {
    std::string wanted = "UTC";
    if (const auto *value = settings_ ? settings_->get("zone") : nullptr;
        value && value->isString()) {
      wanted = value->asString();
    }

    auto data = readZone(wanted);
    if (data.empty() && wanted != "UTC") {
      base::logWarning("The time zone %s is not installed; using UTC.", wanted.c_str());
      wanted = "UTC";
    }
    if (wanted == name_) {
      return;
    }

    name_ = wanted;
    page_.publish(name_, data);
    base::logInfo("The time zone is %s.", name_.c_str());
  }

  Published page_;
  std::string name_;
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> watcher_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, TimeImplementation &service)
      : executor_(executor), service_(service) {}

  base::rpc::Handled connect(ConnectContext context) override {
    // Every program asks once and closes its connection, so the callers that have gone are swept
    // as each new one arrives.
    std::erase_if(callers_,
                  [](const auto &caller) { return caller->finished() && caller->idle(); });

    auto server = std::make_unique<rpc::Time::Server>(executor_, context.paramHandles.client.take(),
                                                      service_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  TimeImplementation &service_;
  std::vector<std::unique_ptr<rpc::Time::Server>> callers_;
};
} // namespace
} // namespace desktop::time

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
    desktop::time::TimeImplementation service(executor);
    desktop::time::ProviderImplementation provided(executor, service);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();

    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The time service stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
