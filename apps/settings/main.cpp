#include "about.h"
#include "defaults.h"
#include "displays.h"
#include "encryption.h"
#include "media.h"
#include "mice.h"
#include "privacy.h"
#include "vpn.h"
#include <ui/settings/text.h>
#include <ui/settings/window.h>

#include <applications/catalog.h>
#include <base/process.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <open/instance.h>
#include <open/intent.h>
#include <string>
#include <string_view>

namespace desktop::settings {
namespace {

// Loads every installed domain, reporting what would not load. A domain that failed still leaves
// the rest usable, so this returns false only when the schema tree itself is unreadable.
bool openRegistry(Registry &registry) {
  std::vector<Diagnostic> diagnostics;
  const bool opened = registry.load(diagnostics);
  for (const auto &diagnostic : diagnostics) {
    std::fprintf(stderr, "warning: %s\n", diagnostic.format().c_str());
  }
  if (!opened) {
    std::fprintf(stderr, "error: no settings schemas could be read\n");
  }
  return opened;
}

void usage() {
  std::fprintf(stderr, "Usage: Settings [--smoke] [--domain <domain>]\n"
                       "       Settings get <key>\n"
                       "       Settings set <key> <value>\n"
                       "       Settings reset <key>\n"
                       "       Settings remove <key>\n"
                       "       Settings describe <key>\n"
                       "       Settings list\n"
                       "\n"
                       "A key is a domain and a path within it, such as system.display.scale.\n"
                       "--domain opens the window on a domain, such as system.display.\n");
}

void printValue(const Value &value) { std::printf("%s\n", text::format(value).c_str()); }

int describe(const Registry &registry, const char *key) {
  const auto *node = registry.describe(key);
  if (node == nullptr) {
    std::fprintf(stderr, "error: %s is not described by any schema\n", key);
    return 1;
  }
  if (const auto *title = node->find("title"); title && title->isString()) {
    std::printf("%s\n\n", title->asString().c_str());
  }
  if (const auto *description = node->find("description"); description && description->isString()) {
    std::printf("%s\n\n", description->asString().c_str());
  }
  if (const auto *type = node->find("type"); type && type->isString()) {
    std::printf("Type: %s\n", type->asString().c_str());
  }
  const auto *minimum = node->find("minimum");
  const auto *maximum = node->find("maximum");
  if (minimum && maximum && minimum->isNumber() && maximum->isNumber()) {
    std::printf("Range: %g-%g\n", minimum->asNumber(), maximum->asNumber());
  }
  if (const auto *enumeration = node->find("enum"); enumeration && enumeration->isArray()) {
    std::printf("Allowed: ");
    for (size_t index = 0; index < enumeration->asArray().size(); ++index) {
      if (index != 0) {
        std::printf(", ");
      }
      std::printf("%s", text::format(enumeration->asArray()[index]).c_str());
    }
    std::printf("\n");
  }
  if (const auto *defaultValue = node->find("default")) {
    std::printf("Default: ");
    printValue(*defaultValue);
  }
  if (const auto *current = registry.get(key)) {
    std::printf("Current: ");
    printValue(*current);
  }
  std::string relative;
  if (const auto *owner = registry.owner(key, relative);
      owner && owner->schema().readOnly(relative)) {
    std::printf("Read only\n");
  }
  return 0;
}

int runCommand(int argc, char **argv) {
  Registry registry;
  if (!openRegistry(registry)) {
    return 1;
  }

  Diagnostic error;
  const std::string_view command(argv[1]);
  if (command == "get" && argc == 3) {
    const auto *value = registry.get(argv[2]);
    if (value == nullptr) {
      std::fprintf(stderr, "error: %s is not set\n", argv[2]);
      return 1;
    }
    printValue(*value);
    return 0;
  }
  if (command == "set" && argc == 4) {
    // JSON first, so that numbers, booleans and arrays are themselves; anything else is the string
    // it reads as, which is what makes `set ... My Desktop` work. null would be the string "null",
    // which is never what was meant.
    Value value;
    if (std::strcmp(argv[3], "null") == 0) {
      std::fprintf(stderr, "error: null is not a value; remove a map entry instead\n");
      return 1;
    }
    if (!text::parse(argv[3], {}, value) || !registry.set(argv[2], std::move(value), error)) {
      std::fprintf(stderr, "error: %s\n", error.format().c_str());
      return 1;
    }
    return 0;
  }
  if (command == "reset" && argc == 3) {
    if (!registry.reset(argv[2], error)) {
      std::fprintf(stderr, "error: %s\n", error.format().c_str());
      return 1;
    }
    return 0;
  }
  if (command == "remove" && argc == 3) {
    if (!registry.remove(argv[2], error)) {
      std::fprintf(stderr, "error: %s\n", error.format().c_str());
      return 1;
    }
    return 0;
  }
  if (command == "describe" && argc == 3) {
    return describe(registry, argv[2]);
  }
  if (command == "list" && argc == 2) {
    for (const auto &key : registry.keys()) {
      std::printf("%s\n", key.c_str());
    }
    return 0;
  }

  usage();
  return 1;
}
} // namespace

int run(int argc, char **argv) {
  // Without a command, the window, with any of its options. The launcher's Settings menu opens it
  // on a domain with a settings: URL (apps/shell/launcher.md), which --domain overrides.
  bool smoke = false;
  std::string domain;
  bool window = true;
  for (int index = 1; index < argc && window; ++index) {
    if (std::strcmp(argv[index], "--smoke") == 0) {
      smoke = true;
    } else if (std::strcmp(argv[index], "--domain") == 0 && index + 1 < argc) {
      domain = argv[++index];
    } else {
      window = false;
    }
  }
  if (!window) {
    return runCommand(argc, argv);
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  // One window at a time: opened again, or run again from a shell, the window already open shows
  // the domain asked for and comes forward, and the copy started from a shell hands over its
  // domain and ends at once (services/open.md#single-instances). It joins here, before the window
  // library would as the window opens, to hand the domain over before reading the settings. A smoke
  // test's window is its own.
  auto domainOf = [](std::string_view url) {
    return url.starts_with(open::kSettingsScheme)
               ? std::string(url.substr(std::string_view(open::kSettingsScheme).size()))
               : std::string();
  };
  if (smoke) {
    open::standAlone();
  } else {
    if (auto intent = open::takeIntent(); intent && domain.empty()) {
      domain = domainOf(intent->url);
    }
    open::Opening forwarded;
    if (!domain.empty()) {
      forwarded.intent.url = open::kSettingsScheme + domain;
    }
    if (open::join(forwarded).delivered) {
      return 0;
    }
  }

  // The system's settings only: an application shows its own in a window of its own.
  Registry registry({}, Registry::Scope::kSystem);
  if (!openRegistry(registry)) {
    return 1;
  }
  // The About, Privacy, Encryption, Display, Mouse, VPN, Media Extensions and Default Apps pages,
  // listed with the domains; settings:about, settings:privacy, settings:encryption,
  // settings:displays, settings:mouse, settings:vpn, settings:media and settings:defaults open on
  // them.
  AboutPage about(executor);
  PrivacyPage privacy(executor);
  EncryptionPage encryption(executor);
  DisplaysPage displays(executor);
  MousePage mouse(executor);
  VpnPage vpn(executor);
  MediaPage media;
  DefaultsPage defaults;
  // The names of the applications a page lists, each looked up once.
  std::map<std::string, std::string> names;
  FormWindow application(
      executor, std::move(registry),
      {.name = "Settings",
       .smoke = smoke,
       .domain = std::move(domain),
       .pages = {about.page(), privacy.page(), encryption.page(), displays.page(), mouse.page(),
                 vpn.page(), media.page(), defaults.page()},
       .applications =
           [] {
             applications::Catalog catalog;
             catalog.read();
             std::vector<Form::Choice> choices;
             for (const auto &handler : catalog.handlers()) {
               choices.push_back({handler.name, handler.application()});
             }
             return choices;
           },
       .applicationName =
           [&names](const std::string &application) {
             auto [name, added] = names.try_emplace(application);
             if (added) {
               applications::Catalog catalog;
               catalog.read();
               name->second = catalog.titleOf(application);
             }
             return name->second;
           },
       .restore = [](const std::string &shown) -> window::Restore {
         return {.id = "settings", .url = open::kSettingsScheme + shown};
       }});
  about.attach(application.host);
  privacy.attach(application.host);
  encryption.attach(application.host);
  displays.attach(application.host);
  mouse.attach(application.host);
  vpn.attach(application.host);
  media.attach(application.host);
  defaults.attach(application.host);
  executor.spawn(application.start());
  open::follow(executor, [&](open::Opening opening) {
    if (auto shown = domainOf(opening.intent.url); !shown.empty()) {
      application.form.select(shown);
      application.host.invalidate();
    }
    executor.spawn([](FormWindow &application) -> base::Task {
      (void)co_await application.host.window().activate();
    }(application));
  });
  executor.run();
  // Openings from now on start another Settings rather than reaching one that is closing.
  open::leave();
  privacy.stop();
  encryption.stop();
  vpn.stop();
  application.stop();
  executor.drain();
  application.close();
  if (application.work || !application.host.idle()) {
    base::logError("Settings did not drain pending work.");
    return 1;
  }
  return application.result;
}
} // namespace desktop::settings

int main(int argc, char **argv, char **) { return desktop::settings::run(argc, argv); }
