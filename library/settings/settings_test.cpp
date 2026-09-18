#include <settings/json.h>
#include <settings/store.h>
#include <settings/toml.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace {
int failures = 0;

void check(bool condition, const char *message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    ++failures;
  }
}

const char *schemaText = R"json(
{
  "type": "object",
  "additionalProperties": false,
  "properties": {
    "display": {
      "type": "object",
      "additionalProperties": false,
      "properties": {
        "scale": {"type": "number", "minimum": 0.5, "maximum": 2.0, "default": 1.0},
        "rotation": {"type": "integer", "enum": [0, 90, 180, 270], "default": 0},
        "color": {
          "type": "object",
          "properties": {
            "profile": {"type": "string", "default": "sRGB"}
          }
        }
      }
    }
  }
}
)json";

bool writeSeed(const char *path, const char *text) {
  auto descriptor = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (descriptor < 0) {
    return false;
  }
  size_t written = 0;
  const auto length = std::strlen(text);
  while (written < length) {
    const auto count = ::write(descriptor, text + written, length - written);
    if (count <= 0) {
      ::close(descriptor);
      return false;
    }
    written += static_cast<size_t>(count);
  }
  return ::close(descriptor) == 0;
}

std::string readAll(const char *path) {
  auto *file = std::fopen(path, "rb");
  if (!file) {
    return {};
  }
  std::string result;
  char buffer[256];
  while (auto count = std::fread(buffer, 1, sizeof(buffer), file)) {
    result.append(buffer, count);
  }
  std::fclose(file);
  return result;
}
} // namespace

int main() {
  using desktop::settings::Diagnostic;
  using desktop::settings::Schema;
  using desktop::settings::Store;
  using desktop::settings::Value;

  Schema schema;
  Diagnostic error;
  check(Schema::parse(schemaText, schema, error), "schema was refused");
  check(schema.valid(), "parsed schema is not valid");

  Value parsed;
  check(desktop::settings::parseToml("[display]\nscale = 1.5\nrotation = 90\n", parsed, error),
        "TOML was refused");
  check(parsed.atPath("display.scale") && parsed.atPath("display.scale")->asNumber() == 1.5,
        "TOML value was not converted");
  check(!desktop::settings::parseToml("when = 2026-09-18T12:00:00Z\n", parsed, error),
        "TOML date-time entered the settings model");

  Store store(schema);
  check(store.loadText("[display]\nscale = 2.0\n", "[display]\nscale = 1.5\n", error),
        "layered settings were refused");
  check(store.get("display.scale") && store.get("display.scale")->asNumber() == 1.5,
        "user settings did not override system settings");
  check(store.get("display.rotation") && store.get("display.rotation")->asInteger() == 0,
        "schema default was not applied");
  check(store.get("display.color.profile") &&
            store.get("display.color.profile")->asString() == "sRGB",
        "nested schema default was not applied");
  check(!store.loadText("[display]\nscale = [\n", "", error),
        "invalid TOML was accepted during reload");
  check(error.source == "system settings" && error.line != 0,
        "TOML diagnostics did not identify their source location");
  check(store.get("display.scale")->asNumber() == 1.5,
        "invalid reload replaced the active configuration");

  size_t notifications = 0;
  store.subscribe("display.*",
                  [&](std::string_view, const Value *, const Value *) { ++notifications; });
  check(store.set("display.scale", Value(1.75), error), "valid setting was refused");
  check(notifications == 1, "setting change did not notify its prefix subscriber");
  check(!store.set("display.scale", Value(3.0), error), "out-of-range setting was accepted");
  check(store.get("display.scale")->asNumber() == 1.75,
        "invalid setting changed active configuration");
  check(!store.setMany({{"display.scale", Value(1.0)}, {"display.rotation", Value(45)}}, error),
        "partially invalid update was accepted");
  check(store.get("display.scale")->asNumber() == 1.75, "partially invalid update was not atomic");
  check(store.setRuntime("display.scale", Value(1.0), error), "runtime override was refused");
  check(store.get("display.scale")->asNumber() == 1.0, "runtime override did not win");
  check(store.reset("display.scale", error), "reset was refused");
  check(store.get("display.scale")->asNumber() == 1.0,
        "reset incorrectly removed a runtime override");

  char path[128];
  std::snprintf(path, sizeof(path), "/tmp/desktopos-settings-test-%ld.toml",
                static_cast<long>(::getpid()));
  check(writeSeed(path, "[display]\n# keep this rationale\nscale = 1.5\n"),
        "could not seed settings file");
  Store fileStore(schema);
  check(fileStore.load({"", path}, error), "settings file was refused");
  check(fileStore.set("display.scale", Value(1.25), error), "file setting was refused");
  check(fileStore.save(error), "settings file was not saved atomically");
  check(readAll(path).find("keep this rationale") != std::string::npos,
        "user comment was discarded during save");
  check(writeSeed(path, "[display]\nscale = 2.0\n"), "could not edit settings externally");
  check(fileStore.reload(error), "valid external settings edit was refused");
  check(fileStore.get("display.scale")->asNumber() == 2.0,
        "valid external settings edit was not applied");
  check(writeSeed(path, "[display]\nscale = 3.0\n"), "could not seed invalid external edit");
  check(!fileStore.reload(error), "invalid external settings edit was accepted");
  check(fileStore.get("display.scale")->asNumber() == 2.0,
        "invalid external edit replaced the active configuration");
  ::unlink(path);

  Value json;
  check(desktop::settings::parseJson(R"({"enabled":true,"count":3})", json, error),
        "JSON was refused");
  std::string encoded;
  check(desktop::settings::formatJson(json, encoded, error), "JSON was not serialized");
  check(encoded.find("\"count\":3") != std::string::npos, "JSON output was incomplete");
  check(!desktop::settings::parseJson(R"({"unset":null})", json, error),
        "JSON null entered the settings model");

  return failures;
}
