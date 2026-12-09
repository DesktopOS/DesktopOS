/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The system's time zone, locale, host name and user name
 *   Desktop Time Service
 **********************************************************/
#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/memory.h>
#include <base/process.h>
#include <base/region.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/username.h>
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
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// Publishes the zone the system.time settings name, the locale the system.region settings name, the
// host name the system.network settings give and the user name the user volume's label makes in a
// page every program's C library reads, and rewrites it whenever the settings or the label change.
// See services/time.md, services/network.md#the-host-name and services/storage.md#the-user-name.
namespace desktop::time {
namespace {
// The installed zones; see ports/tz.
constexpr char kZoneDirectory[] = "/Desktop/Data/Zoneinfo/";

// The host name while the network settings give none, as their schema's default does.
constexpr char kDefaultHost[] = "desktop";

// Whether `name` can only name a file under the zone directory: letters, digits and _ + - . /,
// not absolute and with no .. component.
bool plausible(const std::string &name) {
  if (name.empty() || name.size() >= sizeof(base::PublishedRegion::name) || name.front() == '/' ||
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

  data.resize(sizeof(base::PublishedRegion::data) + 1);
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

  if (size > sizeof(base::PublishedRegion::data) || size < 44 || memcmp(data.data(), "TZif", 4)) {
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
    pages_ = base::Pageset::create(sizeof(base::PublishedRegion));
    pages_.alloc(0, sizeof(base::PublishedRegion));
    vmar_ = base::Vmar::reserve(kCurrentAddressSpace, sizeof(base::PublishedRegion));
    zone_ = reinterpret_cast<base::PublishedRegion *>(
        vmar_.map(pages_, sizeof(base::PublishedRegion), MemoryPermissions::kReadWrite,
                  MemoryCache::kWriteBack, 0, vmar_.start()));
  }

  // Replaces the zone, under the sequence count.
  void publish(const std::string &name, const std::vector<uint8_t> &data) {
    rewrite([&] {
      memset(zone_->name, 0, sizeof(zone_->name));
      memcpy(zone_->name, name.data(), name.size());
      memcpy(zone_->data, data.data(), data.size());
      zone_->length = static_cast<uint32_t>(data.size());
    });
  }

  // Replaces the locale, under the sequence count. `name` is shorter than the field.
  void publishLocale(const std::string &name) {
    rewrite([&] {
      memset(zone_->locale, 0, sizeof(zone_->locale));
      memcpy(zone_->locale, name.data(), name.size());
    });
  }

  // Replaces the host name, under the sequence count. `name` is shorter than the field.
  void publishHost(const std::string &name) {
    rewrite([&] {
      memset(zone_->host, 0, sizeof(zone_->host));
      memcpy(zone_->host, name.data(), name.size());
    });
  }

  // Replaces the user name, under the sequence count. `name` is shorter than the field.
  void publishUser(const std::string &name) {
    rewrite([&] {
      memset(zone_->user, 0, sizeof(zone_->user));
      memcpy(zone_->user, name.data(), name.size());
    });
  }

  base::Pageset share() const {
    return pages_.duplicate(PagesetRights::kTransfer | PagesetRights::kRead |
                            PagesetRights::kObserve);
  }

private:
  template <typename Writes> void rewrite(Writes writes) {
    auto sequence = __atomic_load_n(&zone_->sequence, __ATOMIC_RELAXED);
    __atomic_store_n(&zone_->sequence, sequence + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    writes();
    __atomic_store_n(&zone_->sequence, sequence + 2, __ATOMIC_RELEASE);
  }

  base::Pageset pages_;
  base::Vmar vmar_;
  base::PublishedRegion *zone_ = nullptr;
};

class TimeImplementation : public rpc::Time::Service {
public:
  explicit TimeImplementation(base::Executor &executor) : executor_(executor) {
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

    settings::Diagnostic regionError;
    region_ = settings::domain::open({}, "system.region", regionError);
    if (!region_ || !regionError.message.empty()) {
      base::logWarning("The region settings could not be read: %s.", regionError.format().c_str());
    }
    applyLocale();
    if (region_) {
      region_->subscribe("", [this](std::string_view, const settings::Value *,
                                    const settings::Value *) { applyLocale(); });
      regionWatcher_ = std::make_unique<settings::Watcher>(
          executor, *region_, settings::Roots{}, "system.region",
          [](const settings::Diagnostic &error) {
            base::logWarning("The region settings were not applied: %s.", error.format().c_str());
          });
    }

    settings::Diagnostic networkError;
    network_ = settings::domain::open({}, "system.network", networkError);
    if (!network_ || !networkError.message.empty()) {
      base::logWarning("The network settings could not be read: %s.",
                       networkError.format().c_str());
    }
    applyHost();
    if (network_) {
      network_->subscribe("hostname", [this](std::string_view, const settings::Value *,
                                             const settings::Value *) { applyHost(); });
      networkWatcher_ = std::make_unique<settings::Watcher>(
          executor, *network_, settings::Roots{}, "system.network",
          [](const settings::Diagnostic &error) {
            base::logWarning("The network settings were not applied: %s.", error.format().c_str());
          });
    }

    applyUser(std::string());
    executor.spawn(followUser());
  }

  base::rpc::Handled region(RegionContext context) override {
    context.results().setZone(name_);
    context.results().setLocale(locale_);
    context.results().setHost(host_);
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

  // Publishes the region settings' locale as the C library names it: the tag with underscores,
  // the UTF-8 codeset, and the hour cycle, if one is chosen, as the modifier the locale archive's
  // names carry. de-DE with a 24-hour clock is de_DE.UTF-8@h23. The settings' schema allows only
  // tags in the archive. See library/locale.md#the-c-library.
  void applyLocale() {
    auto text = [this](const char *key, const char *otherwise) {
      const auto *value = region_ ? region_->get(key) : nullptr;
      return value && value->isString() ? value->asString() : std::string(otherwise);
    };
    auto wanted = text("locale", "en-US");
    std::replace(wanted.begin(), wanted.end(), '-', '_');
    wanted += ".UTF-8";
    if (auto cycle = text("hourCycle", "automatic"); cycle == "h12" || cycle == "h23") {
      wanted += "@" + cycle;
    }
    if (wanted == locale_ || wanted.size() >= sizeof(base::PublishedRegion::locale)) {
      return;
    }
    locale_ = wanted;
    page_.publishLocale(locale_);
    base::logInfo("The locale is %s.", locale_.c_str());
  }

  // Publishes the network settings' host name. Their schema's `hostname` format keeps it to what
  // the field holds.
  void applyHost() {
    std::string wanted = kDefaultHost;
    if (const auto *value = network_ ? network_->get("hostname") : nullptr;
        value && value->isString() && !value->asString().empty() &&
        value->asString().size() < sizeof(base::PublishedRegion::host)) {
      wanted = value->asString();
    }
    if (wanted == host_) {
      return;
    }
    host_ = wanted;
    page_.publishHost(host_);
    base::logInfo("The host name is %s.", host_.c_str());
  }

  // Follows the label of this boot's user volume, which the namespace answers as it changes.
  base::Task followUser() {
    auto opened = co_await base::openService(executor_, "vfs");
    if (!opened.ok()) {
      base::logWarning("The namespace could not be reached for the user name: %ld.",
                       static_cast<long>(opened.status()));
      co_return;
    }
    vfsTransport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                        rpc::Vfs::kInterfaceId);
    vfs_ = std::make_unique<rpc::Vfs::Client>(*vfsTransport_);
    vfsTransport_->start();

    uint32_t seen = 0;
    for (;;) {
      auto request = vfs_->userLabelRequest();
      request.setSeen(seen);
      auto answer = co_await request.send();
      if (!answer.ok()) {
        base::logWarning("Asking the namespace for the user volume's label failed with %ld.",
                         static_cast<long>(answer.status()));
        co_return;
      }
      seen = answer.results().getGeneration();
      applyUser(answer.results().getLabel().cStr());
    }
  }

  // Publishes the user name `label` makes, or the default where it makes none. See
  // services/storage.md#the-user-name.
  void applyUser(const std::string &label) {
    char made[base::kUserNameSize + 1];
    std::string wanted = base::userNameOf(label, made) ? made : base::kDefaultUserName;
    static_assert(sizeof(made) <= sizeof(base::PublishedRegion::user));
    if (wanted == user_) {
      return;
    }
    user_ = wanted;
    page_.publishUser(user_);
    base::logInfo("The user name is %s.", user_.c_str());
  }

  base::Executor &executor_;
  Published page_;
  std::string name_;
  std::string locale_;
  std::string host_;
  std::string user_;
  std::unique_ptr<base::rpc::Client> vfsTransport_;
  std::unique_ptr<rpc::Vfs::Client> vfs_;
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> watcher_;
  std::unique_ptr<settings::Store> region_;
  std::unique_ptr<settings::Watcher> regionWatcher_;
  std::unique_ptr<settings::Store> network_;
  std::unique_ptr<settings::Watcher> networkWatcher_;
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
