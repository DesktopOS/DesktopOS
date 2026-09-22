#include "application.h"

#include <base/process.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <settings/json.h>
#include <string>

namespace desktop::settings {
namespace {

base::Task stopExecutor(base::Executor &executor) {
  executor.stop();
  co_return;
}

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
  std::fprintf(stderr, "Usage: Settings [--smoke]\n"
                       "       Settings get <key>\n"
                       "       Settings set <key> <value>\n"
                       "       Settings reset <key>\n"
                       "       Settings describe <key>\n"
                       "       Settings list\n"
                       "\n"
                       "A key is a domain and a path within it, such as system.display.scale.\n");
}

// A value as a person reads it. Scalars are spelled the way they are written back: a string bare
// rather than quoted, and a number in the shortest form that means it, so `get` of a scale of two
// prints "2" and not JSON's "2E0". Arrays and objects have no such spelling and stay JSON.
std::string format(const Value &value) {
  char buffer[32];
  switch (value.type()) {
  case Value::Type::kString:
    return value.asString();
  case Value::Type::kBoolean:
    return value.asBoolean() ? "true" : "false";
  case Value::Type::kInteger:
    std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(value.asInteger()));
    return buffer;
  case Value::Type::kNumber:
    // The fewest digits that still read back as this number, so that a value printed by `get` can
    // be handed straight back to `set`. Six covers everything a person types; the loop is what
    // stops a number that needs more from being printed as one it is not.
    for (int digits = 6; digits <= 17; ++digits) {
      std::snprintf(buffer, sizeof(buffer), "%.*g", digits, value.asNumber());
      if (std::strtod(buffer, nullptr) == value.asNumber()) {
        break;
      }
    }
    return buffer;
  default:
    break;
  }
  std::string json;
  Diagnostic error;
  if (!formatJson(value, json, error, false)) {
    std::fprintf(stderr, "error: %s\n", error.format().c_str());
    return {};
  }
  return json;
}

void printValue(const Value &value) { std::printf("%s\n", format(value).c_str()); }

// A command-line word as a value. JSON first, so that numbers, booleans and arrays are themselves;
// anything else is the string it reads as, which is what makes `set ... My Desktop` work.
bool parseCommandValue(const char *text, Value &value, Diagnostic &error) {
  if (std::strcmp(text, "null") == 0) {
    error = {"", "null is not a supported settings value"};
    return false;
  }
  Diagnostic jsonError;
  if (parseJson(text, value, jsonError)) {
    return true;
  }
  value = Value(std::string(text));
  return true;
}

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
      std::printf("%s", format(enumeration->asArray()[index]).c_str());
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
    Value value;
    if (!parseCommandValue(argv[3], value, error) ||
        !registry.set(argv[2], std::move(value), error)) {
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
  const bool smoke = argc == 2 && std::strcmp(argv[1], "--smoke") == 0;
  if (argc > 1 && !smoke) {
    return runCommand(argc, argv);
  }

  Registry registry;
  if (!openRegistry(registry)) {
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Application application(executor, std::move(registry), smoke);
  executor.spawn(application.start());
  executor.run();
  application.stop();
  executor.spawn(stopExecutor(executor));
  executor.run();
  application.close();
  if (application.work) {
    base::logError("Settings did not drain pending work.");
    return 1;
  }
  return application.result;
}
} // namespace desktop::settings

int main(int argc, char **argv, char **) { return desktop::settings::run(argc, argv); }
