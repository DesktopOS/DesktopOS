#include "application.h"

#include <base/process.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <settings/json.h>
#include <string>
#include <unistd.h>

namespace desktop::settings {
namespace {
constexpr const char *kSchemaPath = "/Desktop/Configuration/Settings.schema.json";
constexpr const char *kSystemPath = "/Desktop/Configuration/Settings.toml";
constexpr const char *kUserPath = "/Home/Settings.toml";

base::Task stopExecutor(base::Executor &executor) {
  executor.stop();
  co_return;
}

bool readText(const char *path, std::string &text, Diagnostic &error) {
  const int descriptor = ::open(path, O_RDONLY);
  if (descriptor < 0) {
    error = {path, std::string("could not open file: ") + std::strerror(errno)};
    return false;
  }
  text.clear();
  char buffer[4096];
  while (true) {
    const auto count = ::read(descriptor, buffer, sizeof(buffer));
    if (count == 0) {
      break;
    }
    if (count < 0) {
      error = {path, std::string("could not read file: ") + std::strerror(errno)};
      ::close(descriptor);
      return false;
    }
    text.append(buffer, static_cast<size_t>(count));
  }
  if (::close(descriptor) != 0) {
    error = {path, std::string("could not close file: ") + std::strerror(errno)};
    return false;
  }
  return true;
}

bool loadSchema(Schema &schema, Diagnostic &error) {
  std::string text;
  return readText(kSchemaPath, text, error) && Schema::parse(text, schema, error);
}

void usage() {
  std::fprintf(stderr, "Usage: Settings [--smoke]\n"
                       "       Settings get <key>\n"
                       "       Settings set <key> <value>\n"
                       "       Settings reset <key>\n"
                       "       Settings describe <key>\n"
                       "       Settings list\n");
}

void printValue(const Value &value) {
  if (value.isString()) {
    std::printf("%s\n", value.asString().c_str());
    return;
  }
  std::string json;
  Diagnostic error;
  if (formatJson(value, json, error, false)) {
    std::printf("%s\n", json.c_str());
  } else {
    std::fprintf(stderr, "error: %s\n", error.format().c_str());
  }
}

void listSchema(const Schema &schema, const Value &node, std::string prefix) {
  (void)schema;
  const auto *properties = node.find("properties");
  if (!properties || !properties->isObject()) {
    if (!prefix.empty()) {
      std::printf("%s\n", prefix.c_str());
    }
    return;
  }
  for (const auto &entry : properties->asObject()) {
    auto path = prefix.empty() ? entry.first : prefix + "." + entry.first;
    std::printf("%s\n", path.c_str());
    listSchema(schema, entry.second, path);
  }
}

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

int runCommand(int argc, char **argv) {
  Schema schema;
  Diagnostic error;
  if (!loadSchema(schema, error)) {
    std::fprintf(stderr, "error: %s\n", error.format().c_str());
    return 1;
  }
  Store store(std::move(schema));
  if (!store.load({kSystemPath, kUserPath}, error)) {
    std::fprintf(stderr, "error: %s\n", error.format().c_str());
    return 1;
  }

  const std::string_view command(argv[1]);
  if (command == "get" && argc == 3) {
    const auto *value = store.get(argv[2]);
    if (!value) {
      std::fprintf(stderr, "error: %s is not set\n", argv[2]);
      return 1;
    }
    printValue(*value);
    return 0;
  }
  if (command == "set" && argc == 4) {
    Value value;
    if (!parseCommandValue(argv[3], value, error) || !store.set(argv[2], std::move(value), error) ||
        !store.save(error)) {
      std::fprintf(stderr, "error: %s\n", error.format().c_str());
      return 1;
    }
    return 0;
  }
  if (command == "reset" && argc == 3) {
    if (!store.reset(argv[2], error) || !store.save(error)) {
      std::fprintf(stderr, "error: %s\n", error.format().c_str());
      return 1;
    }
    return 0;
  }
  if (command == "describe" && argc == 3) {
    const auto *node = store.schema().node(argv[2]);
    if (!node) {
      std::fprintf(stderr, "error: %s is not described by the schema\n", argv[2]);
      return 1;
    }
    if (const auto *title = node->find("title"); title && title->isString()) {
      std::printf("%s\n\n", title->asString().c_str());
    }
    if (const auto *description = node->find("description");
        description && description->isString()) {
      std::printf("%s\n\n", description->asString().c_str());
    }
    if (const auto *type = node->find("type"); type && type->isString()) {
      std::printf("Type: %s\n", type->asString().c_str());
    }
    const auto *minimum = node->find("minimum");
    const auto *maximum = node->find("maximum");
    if (minimum && maximum && minimum->isNumber() && maximum->isNumber()) {
      std::printf("Range: %g–%g\n", minimum->asNumber(), maximum->asNumber());
    }
    if (const auto *enumeration = node->find("enum"); enumeration && enumeration->isArray()) {
      std::printf("Allowed: ");
      for (size_t index = 0; index < enumeration->asArray().size(); ++index) {
        if (index) {
          std::printf(", ");
        }
        std::string encoded;
        Diagnostic enumError;
        if (formatJson(enumeration->asArray()[index], encoded, enumError, false)) {
          std::printf("%s", encoded.c_str());
        }
      }
      std::printf("\n");
    }
    if (const auto *defaultValue = node->find("default")) {
      std::printf("Default: ");
      printValue(*defaultValue);
    }
    if (const auto *current = store.get(argv[2])) {
      std::printf("Current: ");
      printValue(*current);
    }
    return 0;
  }
  if (command == "list" && argc == 2) {
    listSchema(store.schema(), store.schema().document(), {});
    return 0;
  }

  usage();
  return 1;
}
} // namespace

int run(int argc, char **argv) {
  const bool smoke = argc == 2 && std::strcmp(argv[1], "--smoke") == 0;
  const bool command = argc > 1 && !smoke;
  if (command) {
    return runCommand(argc, argv);
  }

  Schema schema;
  Diagnostic error;
  if (!loadSchema(schema, error)) {
    std::fprintf(stderr, "error: %s\n", error.format().c_str());
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Application application(executor, std::move(schema), smoke);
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
