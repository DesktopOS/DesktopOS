/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The system.region settings
 *   Desktop Locale Library
 **********************************************************/
#include <locale/locale.h>

#include <base/log.h>
#include <settings/registry.h>
#include <settings/watcher.h>

// Preferences from the system.region settings, and following them. See library/locale.md.
namespace desktop::locale {
namespace {

constexpr const char *kDomain = "system.region";

std::string text(const settings::Store &region, std::string_view key) {
  const auto *value = region.get(key);
  return value && value->isString() ? value->asString() : std::string();
}

std::unique_ptr<settings::Store> openRegion() {
  settings::Diagnostic error;
  auto store = settings::domain::open({}, kDomain, error);
  if (!store) {
    base::logError("Could not read the %s settings (%s); following en-US.", kDomain,
                   error.format().c_str());
  } else if (!error.message.empty()) {
    base::logError("The %s settings were not usable (%s); using their defaults.", kDomain,
                   error.format().c_str());
  }
  return store;
}

} // namespace

Preferences Preferences::from(const settings::Store &region) {
  Preferences preferences;
  if (auto tag = text(region, "locale"); !tag.empty()) {
    preferences.tag = tag;
  }

  auto cycle = text(region, "hourCycle");
  preferences.hourCycle = cycle == "h12"   ? HourCycle::k12
                          : cycle == "h23" ? HourCycle::k24
                                           : HourCycle::kAutomatic;

  static constexpr const char *kDays[] = {"sunday",   "monday", "tuesday", "wednesday",
                                          "thursday", "friday", "saturday"};
  auto day = text(region, "firstDayOfWeek");
  for (int i = 0; i < 7; ++i) {
    if (day == kDays[i]) {
      preferences.firstDayOfWeek = i;
    }
  }

  auto system = text(region, "measurementSystem");
  preferences.measurement = system == "metric" ? Measurement::kMetric
                            : system == "us"   ? Measurement::kUnitedStates
                            : system == "uk"   ? Measurement::kBritish
                                               : Measurement::kAutomatic;
  return preferences;
}

Locale Locale::system() {
  auto store = openRegion();
  return Locale(store ? Preferences::from(*store) : Preferences());
}

struct Follower::Impl {
  std::unique_ptr<settings::Store> store;
  std::unique_ptr<settings::Watcher> watcher;
  Locale locale;
};

Follower::Follower(base::Executor &executor, std::function<void()> changed)
    : impl_(std::make_unique<Impl>()) {
  impl_->store = openRegion();
  if (!impl_->store) {
    return;
  }
  impl_->locale = Locale(Preferences::from(*impl_->store));
  impl_->store->subscribe("", [this, changed = std::move(changed)](std::string_view,
                                                                   const settings::Value *,
                                                                   const settings::Value *) {
    auto preferences = Preferences::from(*impl_->store);
    if (preferences == impl_->locale.preferences()) {
      return;
    }
    impl_->locale = Locale(preferences);
    if (changed) {
      changed();
    }
  });
  impl_->watcher = std::make_unique<settings::Watcher>(
      executor, *impl_->store, settings::Roots{}, kDomain, [](const settings::Diagnostic &error) {
        base::logError("The %s settings were not applied: %s.", kDomain, error.format().c_str());
      });
}

Follower::~Follower() = default;

const Locale &Follower::locale() const { return impl_->locale; }

} // namespace desktop::locale
