#include <base/log.h>
#include <settings/store.h>
#include <ui/commands.h>

namespace desktop::ui {

void rebind(Commands &commands, const settings::Store *store, std::string_view program) {
  std::map<std::string, std::string, std::less<>> written;
  const auto *shortcuts = store ? store->get("shortcuts") : nullptr;
  if (shortcuts && shortcuts->isObject()) {
    for (const auto &[id, value] : shortcuts->asObject()) {
      if (value.isString()) {
        written.emplace(id, value.asString());
      }
    }
  }
  std::string name(program);
  commands.rebind(written, [&](std::string_view id, std::string_view why) {
    base::logWarning("%s's shortcut for %.*s is not used: %.*s.", name.c_str(),
                     static_cast<int>(id.size()), id.data(), static_cast<int>(why.size()),
                     why.data());
  });
}

} // namespace desktop::ui
