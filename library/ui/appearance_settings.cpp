#include <base/log.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <ui/appearance.h>

// Kept apart from appearance.cpp because the watcher needs libbase-cpp, which the host test build
// does not have.
namespace desktop::ui {
namespace {
constexpr const char *kDomain = "system.appearance";
}

AppearanceSettings::AppearanceSettings() {
  settings::Diagnostic error;
  store_ = settings::domain::open({}, kDomain, error);
  if (!store_) {
    base::logError("Could not read the appearance settings (%s); using the built-in defaults.",
                   error.format().c_str());
    return;
  }
  if (!error.message.empty()) {
    base::logError("The appearance settings were not usable (%s); using their defaults.",
                   error.format().c_str());
  }
  current_ = Appearance::from(*store_);
}

AppearanceSettings::~AppearanceSettings() = default;

void AppearanceSettings::follow(base::Executor &executor, std::function<void()> changed) {
  if (!store_) {
    return;
  }

  // Every key's change is reported separately, so the whole appearance is read again on each and
  // `changed` runs only for the first, which is the one that finds it different.
  store_->subscribe("", [this, changed = std::move(changed)](
                            std::string_view, const settings::Value *, const settings::Value *) {
    auto next = Appearance::from(*store_);
    if (next == current_) {
      return;
    }
    current_ = std::move(next);
    changed();
  });

  watcher_ = std::make_unique<settings::Watcher>(
      executor, *store_, settings::Roots{}, kDomain, [](const settings::Diagnostic &error) {
        base::logError("The appearance settings were not applied: %s.", error.format().c_str());
      });
}
} // namespace desktop::ui
