#include <settings/drafts.h>
#include <settings/json.h>
#include <settings/launching.h>
#include <settings/path.h>
#include <settings/registry.h>
#include <settings/state.h>
#include <settings/store.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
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

bool writeTree(const std::string &path, const char *text) {
  for (size_t position = path.find('/', 1); position != std::string::npos;
       position = path.find('/', position + 1)) {
    ::mkdir(path.substr(0, position).c_str(), 0700);
  }
  return writeSeed(path.c_str(), text);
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
// `format: "color"` and `format: "hostname"` are asserted; any other format is only an annotation.
void formatTests() {
  using desktop::settings::Diagnostic;
  using desktop::settings::Schema;
  using desktop::settings::Value;

  Schema schema;
  Diagnostic error;
  check(Schema::parse(R"json({"type": "object", "properties": {
          "face": {"type": "string", "format": "color", "default": "#D4D0C8"},
          "host": {"type": "string", "format": "hostname", "default": "desktop"},
          "when": {"type": "string", "format": "date-time"}}})json",
                      schema, error),
        "a schema with formats was refused");

  auto accepts = [&](const char *key, const std::string &text) {
    Value value(Value::Object{});
    value.set(key, Value(text));
    std::vector<Diagnostic> diagnostics;
    return schema.validate(value, diagnostics);
  };
  check(accepts("face", "#D4D0C8") && accepts("face", "#0a246a"), "a #RRGGBB color was refused");
  check(!accepts("face", "#D4D0C") && !accepts("face", "D4D0C8") && !accepts("face", "#D4D0C8F") &&
            !accepts("face", "#GGGGGG"),
        "a malformed color was accepted");

  check(accepts("host", "desktop") && accepts("host", "XPS-13") && accepts("host", "7") &&
            accepts("host", std::string(63, 'a')),
        "a host name was refused");
  check(!accepts("host", "") && !accepts("host", "-laptop") && !accepts("host", "laptop-") &&
            !accepts("host", "my laptop") && !accepts("host", "laptop.home.arpa") &&
            !accepts("host", "lap_top") && !accepts("host", std::string(64, 'a')),
        "a malformed host name was accepted");

  Value annotated(Value::Object{});
  annotated.set("when", Value(std::string("not a date")));
  std::vector<Diagnostic> diagnostics;
  check(schema.validate(annotated, diagnostics), "an annotation-only format was asserted");

  check(!Schema::parse(R"json({"type": "string", "format": 3})json", schema, error),
        "a non-string format was accepted");
}

// Layers patch the schema's defaults rather than replacing them: a map a file adds to keeps the
// entries the schema ships, an entry takes its members' defaults, an array is replaced whole, and
// null removes a shipped entry until reset brings it back.
void layerTests() {
  using desktop::settings::Diagnostic;
  using desktop::settings::Schema;
  using desktop::settings::Store;
  using desktop::settings::Value;

  Schema schema;
  Diagnostic error;
  check(Schema::parse(R"json({"type": "object", "properties": {
          "profiles": {
            "type": "object",
            "default": {"Default": {"font": "Mono"}, "Large": {"font": "Mono", "size": 18}},
            "additionalProperties": {
              "type": "object",
              "additionalProperties": false,
              "properties": {
                "font": {"type": "string", "default": "Sans"},
                "size": {"type": "integer", "default": 12}}}},
          "servers": {"type": "array", "items": {"type": "string"}, "default": ["a", "b"]},
          "night": {"type": "object", "default": {"hours": 6}, "properties": {
            "hours": {"type": "integer", "default": 8},
            "warm": {"type": "boolean", "default": true}}}}})json",
                      schema, error),
        "the layering schema was refused");

  Store store(schema);
  check(store.loadText("", "", error), "the layering schema's defaults were refused");
  check(store.get("profiles.Default.size") && store.get("profiles.Default.size")->asInteger() == 12,
        "a shipped map entry did not take its members' defaults");
  check(store.get("night.hours")->asInteger() == 6 && store.get("night.warm")->asBoolean(),
        "a node's default for a member did not win over the member's own");

  check(
      store.loadText("", R"({"profiles": {"Mine": {"size": 14}, "Default": {"size": 10}}})", error),
      "a user map was refused");
  check(store.get("profiles.Large.size") && store.get("profiles.Large.size")->asInteger() == 18,
        "adding a map entry wiped the entries the schema ships");
  check(store.get("profiles.Mine.font") && store.get("profiles.Mine.font")->asString() == "Sans",
        "a user's map entry did not take its members' defaults");
  check(store.get("profiles.Default.size")->asInteger() == 10 &&
            store.get("profiles.Default.font")->asString() == "Mono",
        "changing one member of a shipped entry did not keep the others");

  check(store.loadText("", R"({"servers": ["c"]})", error) &&
            store.get("servers")->asArray().size() == 1,
        "an array was not replaced whole");

  check(store.loadText("", R"({"profiles": {"Large": null}})", error) &&
            !store.get("profiles.Large") && store.get("profiles.Default"),
        "null did not remove just the shipped entry");
  check(!store.loadText("", R"({"night": {"hours": null}})", error),
        "null removed a named setting");
  check(!store.loadText("", R"({"servers": ["c", null]})", error), "an array held null");
  check(!store.set("profiles.Default", Value::null(), error), "set accepted null");

  char path[128];
  std::snprintf(path, sizeof(path), "/tmp/desktopos-layers-test-%ld.json",
                static_cast<long>(::getpid()));
  ::unlink(path);
  Store file(schema);
  check(file.load({"", path}, error), "an absent layers file was refused");
  check(file.remove("profiles.Large", error) && file.save(error) &&
            readAll(path) == "{\n  \"profiles\": {\n    \"Large\": null\n  }\n}\n" &&
            !file.get("profiles.Large"),
        "removing a shipped entry did not write null over it");
  check(file.reset("profiles.Large", error) && file.get("profiles.Large"),
        "reset did not bring a removed entry back");
  check(file.set("profiles.Mine.size", Value(20), error) && file.remove("profiles.Mine", error) &&
            file.save(error) && readAll(path) == "{}\n",
        "removing an entry only the user added left something behind");
  check(!file.remove("night.hours", error) && !file.remove("profiles.Nothing", error),
        "remove accepted a named setting or an entry that is not there");
  check(schema.node("profiles.Anything.size") &&
            schema.node("profiles.Anything.size")->find("default"),
        "a map entry's members were not described by the schema");
  ::unlink(path);
}

// Key paths: a member name a bare component cannot spell is quoted, everything that takes a path
// accepts it, and paths come back out quoted only where they must be.
void pathTests() {
  using desktop::settings::Diagnostic;
  using desktop::settings::Schema;
  using desktop::settings::Store;
  using desktop::settings::Value;
  namespace path = desktop::settings::path;

  std::vector<std::string> names;
  check(path::split(R"(profiles."my.host".font)", names) && names.size() == 3 &&
            names[1] == "my.host",
        "a quoted component did not split");
  check(path::split(R"("a\"b\\c".d)", names) && names[0] == "a\"b\\c", "escapes did not split");
  check(path::split("", names) && names.empty(), "the empty path had components");
  for (const char *bad : {"a..b", ".a", "a.", R"(a."b)", R"(a"b")", "a[0]", R"("a"b)", R"("\x")"}) {
    check(!path::split(bad, names), "a malformed path split");
  }
  check(path::component("52:54:00:12:34:57") == "52:54:00:12:34:57" &&
            path::component("Ctrl+.") == R"("Ctrl+.")" && path::component("") == R"("")" &&
            path::component("a b") == R"("a b")" && path::component("q\"") == R"("q\"")",
        "a component was not quoted only when it had to be");
  std::string canonical;
  check(path::canonical(R"("system".display."scale")", canonical) &&
            canonical == "system.display.scale",
        "a needlessly quoted path was not made canonical");

  Schema schema;
  Diagnostic error;
  check(Schema::parse(R"json({"type": "object", "properties": {
          "keys": {"type": "object", "default": {"Ctrl+.": "repeat"},
                   "additionalProperties": {"type": "string"}},
          "servers": {"type": "array", "items": {"type": "string"}, "default": ["a"]}}})json",
                      schema, error),
        "the path schema was refused");
  Store store(schema);
  check(store.loadText("", "", error), "the path schema's defaults were refused");
  check(store.get(R"(keys."Ctrl+.")") && store.get(R"(keys."Ctrl+.")")->asString() == "repeat",
        "a quoted key did not read its value");
  check(schema.node(R"(keys."Ctrl+.")") != nullptr, "a quoted key was not described");

  std::vector<std::string> heard;
  store.subscribe("keys", [&](std::string_view changed, const Value *, const Value *) {
    heard.emplace_back(changed);
  });
  size_t servers = 0;
  store.subscribe("servers", [&](std::string_view, const Value *, const Value *) { ++servers; });
  check(store.set(R"(keys."Ctrl+Shift+.")", Value("reverse"), error) &&
            store.get(R"(keys."Ctrl+Shift+.")"),
        "a quoted key could not be set");
  check(heard.size() == 1 && heard[0] == R"(keys."Ctrl+Shift+.")",
        "a change to a quoted key was not reported canonically");
  check(store.remove(R"(keys."Ctrl+.")", error) && !store.get(R"(keys."Ctrl+.")"),
        "a quoted key could not be removed");
  check(store.reset(R"(keys."Ctrl+.")", error) && store.get(R"(keys."Ctrl+.")"),
        "a quoted key could not be reset");
  check(store.set("servers", Value(Value::Array{Value("b")}), error) && servers == 1,
        "a subscriber to an array did not hear its elements change");
}

// A program's state: its file is named for it under /User/State, a write makes the directory and
// reads back, and an absent file is reported as missing rather than as an error.
void stateTests() {
  using desktop::settings::Diagnostic;
  using desktop::settings::Value;
  namespace state = desktop::settings::state;

  check(state::file("Shell", "Launcher.json") == "/User/State/Shell/Launcher.json",
        "a state file was not named for its program");
  char root[128];
  std::snprintf(root, sizeof(root), "/tmp/desktopos-state-test-%ld", static_cast<long>(::getpid()));
  const std::string file = std::string(root) + "/Program/Saved.json";
  Value read;
  Diagnostic error;
  bool missing = false;
  check(!state::read(file, read, missing, error) && missing,
        "an absent state file was not missing");
  const Value saved(Value::Object{{"count", Value(3)}, {"names", Value(Value::Array{Value("a")})}});
  check(state::write(file, saved, error), "a state file was not written");
  check(state::read(file, read, missing, error) && !missing && read == saved,
        "a state file did not read back");
  check(writeSeed(file.c_str(), "{"), "could not break the state file");
  check(!state::read(file, read, missing, error) && !missing && error.source == file,
        "a state file that is not JSON was not reported");
  ::unlink(file.c_str());
  ::rmdir((std::string(root) + "/Program").c_str());
  ::rmdir(root);
}

// Drafts: a window's is its alone while it holds it, stays when the window goes, and reads back
// whatever its text is.
void draftTests() {
  using desktop::settings::Diagnostic;
  using desktop::settings::Value;
  namespace drafts = desktop::settings::drafts;

  check(drafts::directory("Editor") == "/User/State/Editor/Drafts",
        "a program's drafts were not in its state");
  check(drafts::usable(drafts::newId()) && (drafts::newId() != drafts::newId()),
        "a new draft's name was not a name of its own");
  check(!drafts::usable("") && !drafts::usable("../Settings") && !drafts::usable("a.b") &&
            !drafts::usable(std::string(65, 'a')),
        "a name that could reach another file was accepted");

  char root[128];
  std::snprintf(root, sizeof(root), "/tmp/desktopos-drafts-test-%ld",
                static_cast<long>(::getpid()));
  const std::string directory = std::string(root) + "/Program/Drafts";
  Diagnostic error;
  const drafts::Draft kept{Value(Value::Object{{"path", Value("/Home/notes.txt")}}),
                           std::string("first\nsecond \xff\0 third\n", 23)};
  check(drafts::list(directory).empty(), "an absent directory listed drafts");
  {
    auto hold = drafts::Hold::take(directory, "one");
    check(hold.valid() && !hold.read(error) && error.message.empty(),
          "a new draft was not held, or was not empty");
    check(hold.write(kept, error) && (hold.read(error) == kept), "a draft did not read back");
    check(!drafts::Hold::take(directory, "one").valid(), "a draft in use was taken");
    auto listed = drafts::list(directory);
    check((listed.size() == 1) && listed[0].held && (listed[0].id == "one") &&
              (listed[0].about == kept.about) && (listed[0].size == kept.text.size()),
          "a draft in use was not listed as it is");
    auto moved = std::move(hold);
    check(moved.valid() && !hold.valid(), "a hold did not move");
    check(!drafts::Hold::take(directory, "one").valid(), "moving a hold let it go");
  }
  auto listed = drafts::list(directory);
  check((listed.size() == 1) && !listed[0].held, "a draft whose window went did not stay");
  {
    auto hold = drafts::Hold::take(directory, "one");
    check(hold.valid() && (hold.read(error) == kept), "a draft left behind was not taken");
    check(!hold.write({Value("text"), {}}, error), "a draft with no object was written");
    check(hold.read(error) == kept, "a refused draft replaced the last one");
    hold.remove();
    check(!hold.read(error) && drafts::list(directory).empty(), "a draft was not removed");
  }
  check(::access((directory + "/one.lock").c_str(), F_OK) != 0,
        "a name with no draft left a file behind");
  check(writeSeed((directory + "/two.draft").c_str(), "not a draft") &&
            drafts::list(directory).empty(),
        "a file that is not a draft was listed");
  ::unlink((directory + "/two.draft").c_str());
  ::rmdir(directory.c_str());
  ::rmdir((std::string(root) + "/Program").c_str());
  ::rmdir(root);
}

// Application domains: a bundle's schema beside its program, the place a bundle takes over a
// system application of its name, the scope the Settings window loads, the size limit on a bundle's
// schema, and which programs have a domain at all.
void bundleTests() {
  using desktop::settings::Diagnostic;
  using desktop::settings::Registry;
  using desktop::settings::Roots;
  using desktop::settings::Value;
  namespace domain = desktop::settings::domain;

  char base[128];
  std::snprintf(base, sizeof(base), "/tmp/desktopos-bundle-test-%ld",
                static_cast<long>(::getpid()));
  const std::string root(base);
  const Roots roots{root + "/System", root + "/User", root + "/Bundles", root + "/State"};

  check(writeTree(
            roots.system + "/System/Display.schema.json",
            R"json({"type":"object","properties":{"scale":{"type":"number","default":2.0}}})json"),
        "could not seed the system schema");
  check(
      writeTree(
          roots.system + "/Apps/Terminal.schema.json",
          R"json({"type":"object","properties":{"font":{"type":"string","default":"Mono"}}})json"),
      "could not seed a system application's schema");
  check(writeTree(
            roots.system + "/Apps/Game.schema.json",
            R"json({"type":"object","properties":{"level":{"type":"integer","default":1}}})json"),
        "could not seed a replaced application's schema");
  check(writeTree(
            roots.bundles + "/Game/Settings.schema.json",
            R"json({"type":"object","properties":{"level":{"type":"integer","default":5}}})json"),
        "could not seed a bundle's schema");
  check(
      writeTree(
          roots.bundles + "/Doom/Settings.schema.json",
          R"json({"type":"object","properties":{"music":{"type":"boolean","default":true}}})json"),
      "could not seed a second bundle's schema");
  check(writeTree(roots.bundles + "/Plain/Plain", "program"),
        "could not seed a bundle without one");

  Registry system(roots, Registry::Scope::kSystem);
  std::vector<Diagnostic> diagnostics;
  check(system.load(diagnostics) && diagnostics.empty() && system.domains().size() == 1 &&
            system.domains()[0] == "system.display",
        "the system scope loaded something other than the system's domains");

  Registry everything(roots);
  diagnostics.clear();
  check(everything.load(diagnostics) && diagnostics.empty(), "every domain did not load");
  check(everything.domains().size() == 4 && everything.domain("apps.terminal") &&
            everything.domain("apps.doom") && everything.domain("apps.game"),
        "the application and bundle domains were not all found, once each");
  check(everything.get("apps.game.level") && everything.get("apps.game.level")->asInteger() == 5,
        "a bundle did not take the place of the system application of its name");
  Diagnostic error;
  check(everything.set("apps.doom.music", Value(false), error) &&
            readAll((roots.state + "/Doom/Settings.json").c_str()) == "{\n  \"music\": false\n}\n",
        "a bundle's setting was not written to its data directory");
  auto opened = domain::open(roots, "apps.doom", error);
  check(opened && opened->get("music") && !opened->get("music")->asBoolean(),
        "a bundle's domain did not open by name");

  domain::Application application;
  check(domain::forProgram(roots, "/Desktop/Apps/Terminal", application) &&
            application.name == "apps.terminal" &&
            application.schema == roots.system + "/Apps/Terminal.schema.json",
        "a system application's domain was not found");
  check(domain::forProgram(roots, "/Volumes/Stick/Doom/Doom", application) &&
            application.name == "apps.doom" &&
            application.schema == "/Volumes/Stick/Doom/Settings.schema.json",
        "a bundle away from the bundles root did not find its own schema");
  for (const char *path : {"/Desktop/Services/Compositor", "/User/Apps/Doom/Other",
                           "/User/Apps/my-game/my-game", "/Desktop/Apps/Doom/Doom", "Doom"}) {
    check(!domain::forProgram(roots, path, application), "a program without a domain had one");
  }
  auto own = domain::openProgram(roots, roots.bundles + "/Game/Game", error);
  check(own && own->get("level") && own->get("level")->asInteger() == 5,
        "a program did not open its bundle's domain");

  std::string large = R"({"type":"object","description":")";
  large.append(domain::kMaximumBundleSchema, 'x');
  large += "\"}";
  check(writeTree(roots.bundles + "/Large/Settings.schema.json", large.c_str()),
        "could not seed a large bundle schema");
  Registry limited(roots);
  diagnostics.clear();
  check(limited.load(diagnostics) && diagnostics.size() == 1 && !limited.domain("apps.large"),
        "a bundle schema over the limit was not refused and reported");

  for (const char *leaf :
       {"/System/System/Display.schema.json", "/System/Apps/Terminal.schema.json",
        "/System/Apps/Game.schema.json", "/Bundles/Game/Settings.schema.json",
        "/Bundles/Doom/Settings.schema.json", "/Bundles/Plain/Plain",
        "/Bundles/Large/Settings.schema.json", "/User/Apps/Doom.json"}) {
    ::unlink((root + leaf).c_str());
  }
  for (const char *leaf :
       {"/System/System", "/System/Apps", "/System", "/Bundles/Game", "/Bundles/Doom",
        "/Bundles/Plain", "/Bundles/Large", "/Bundles", "/User/Apps", "/User", ""}) {
    ::rmdir((root + leaf).c_str());
  }
}

// A schema file from the source tree: it parses, and its defaults satisfy it.
void schemaFileTests(const char *path) {
  using desktop::settings::Diagnostic;
  using desktop::settings::Schema;
  using desktop::settings::Value;

  auto text = readAll(path);
  Schema schema;
  Diagnostic error;
  if (text.empty() || !Schema::parse(text, schema, error)) {
    std::fprintf(stderr, "%s: %s\n", path, error.format().c_str());
    ++failures;
    return;
  }

  desktop::settings::Store store(std::move(schema));
  if (!store.loadText("", "", error)) {
    std::fprintf(stderr, "%s: %s\n", path, error.format().c_str());
    ++failures;
  }
}

// The domain layout: name-to-path mapping, schema discovery, fully-qualified keys, and which layer
// a value comes from. See library/settings.md.
void registryTests() {
  using desktop::settings::Diagnostic;
  using desktop::settings::Registry;
  using desktop::settings::Roots;
  using desktop::settings::Value;
  namespace domain = desktop::settings::domain;

  check(domain::pathFor("system.display") == "System/Display", "domain path mapping");
  check(domain::pathFor("apps.settings") == "Apps/Settings", "app domain path mapping");
  check(domain::nameFor("System/Display") == "system.display", "domain name mapping");
  check(domain::nameFor(domain::pathFor("apps.uiDemo")) == "apps.uiDemo",
        "domain mapping does not round trip");
  check(domain::pathFor("").empty() && domain::pathFor("system..display").empty() &&
            domain::pathFor("system.2display").empty() && domain::pathFor("sys tem").empty(),
        "a malformed domain name was accepted");

  char base[128];
  std::snprintf(base, sizeof(base), "/tmp/desktopos-registry-test-%ld",
                static_cast<long>(::getpid()));
  const std::string root(base);
  const Roots roots{root + "/System", root + "/User", root + "/Bundles", root + "/State"};

  // Two domains, plus a values file beside a schema: the schema declares the domain and its
  // defaults, and the file beside it overrides some of them for this install.
  check(writeTree(roots.system + "/System/Display.schema.json",
                  R"json({"type":"object","properties":{
                    "scale":{"type":"number","minimum":0.5,"maximum":4.0,"default":2.0},
                    "color":{"type":"object","properties":{
                      "temperature":{"type":"integer","default":6500}}},
                    "night":{"type":"object","default":{},"properties":{
                      "hours":{"type":"integer","default":8}}}}})json"),
        "could not seed the display schema");
  check(writeTree(roots.system + "/Apps/Example.schema.json",
                  R"json({"type":"object","properties":{
                    "enabled":{"type":"boolean","default":true}}})json"),
        "could not seed the app schema");
  check(writeTree(roots.system + "/System/Display.json", "{\"scale\": 1.5}\n"),
        "could not seed the system layer");
  // A values file with no schema beside it declares nothing and must not become a domain.
  check(writeTree(roots.system + "/System/Orphan.json", "{\"value\": 1}\n"),
        "could not seed an orphan settings file");

  Registry registry(roots);
  std::vector<Diagnostic> diagnostics;
  check(registry.load(diagnostics), "the schema tree was not read");
  check(diagnostics.empty(), "a well-formed schema tree reported diagnostics");
  check(registry.domains().size() == 2 && registry.domains()[0] == "apps.example" &&
            registry.domains()[1] == "system.display",
        "domains were not discovered in tree order, or a schemaless file became one");

  // The system layer overrides the schema default, and a key the system layer does not set falls
  // back to the default.
  check(registry.get("system.display.scale")->asNumber() == 1.5, "the system layer did not win");
  check(registry.get("system.display.color.temperature")->asInteger() == 6500,
        "a nested schema default did not apply");
  check(registry.get("system.display.night.hours") &&
            registry.get("system.display.night.hours")->asInteger() == 8,
        "a default object did not take its members' defaults");
  check(registry.get("apps.example.enabled")->asBoolean(), "an app default did not apply");
  check(registry.get("system.display.missing") == nullptr, "an undeclared key resolved");
  check(registry.get("nothing.here") == nullptr, "a key in no domain resolved");

  // A user write creates the user tree, wins over the system layer, and survives a reload.
  Diagnostic error;
  check(registry.set("system.display.scale", Value(2.5), error), "a valid user write was refused");
  check(registry.get("system.display.scale")->asNumber() == 2.5, "the user layer did not win");
  check(!registry.set("system.display.scale", Value(9.0), error),
        "a write outside the schema range was accepted");
  check(registry.get("system.display.scale")->asNumber() == 2.5,
        "a rejected write changed the active value");
  check(!registry.set("nothing.here", Value(1), error), "a write to no domain was accepted");

  Registry reopened(roots);
  diagnostics.clear();
  check(reopened.load(diagnostics) && diagnostics.empty(), "the written tree did not reload");
  check(reopened.get("system.display.scale")->asNumber() == 2.5, "the user write did not persist");
  check(reopened.reset("system.display.scale", error), "reset was refused");
  check(reopened.get("system.display.scale")->asNumber() == 1.5,
        "reset did not fall back to the system layer");

  // A user file that does not parse leaves the domain at its other layers, reported, and a write
  // replaces the broken file.
  check(writeTree(roots.user + "/System/Display.json", "{\"scale\": "), "could not break the file");
  Registry broken(roots);
  diagnostics.clear();
  check(broken.load(diagnostics) && diagnostics.size() == 1, "a broken user file was not reported");
  check(broken.set("system.display.scale", Value(3.0), error),
        "a broken user file was not repaired");
  check(readAll((roots.user + "/System/Display.json").c_str()) == "{\n  \"scale\": 3.0\n}\n",
        "the repaired file did not hold the write");
  check(broken.reset("system.display.scale", error), "the repair could not be reset");

  // A setting the schema does not have is reported and ignored, wherever it is, and the rest of the
  // file is read. The next write leaves it out.
  check(
      writeTree(roots.system + "/System/Pointer.schema.json",
                R"json({"type":"object","additionalProperties":false,"properties":{
                    "speed":{"type":"number","default":1.0},
                    "devices":{"type":"object","default":{},"additionalProperties":{
                      "type":"object","additionalProperties":false,"properties":{
                        "wheel":{"type":"integer","default":3}}}}}})json") &&
          writeTree(roots.user + "/System/Pointer.json",
                    R"({"speed": 2.5, "gone": 1, "devices": {"Mouse": {"tilt": 1, "wheel": 5}}})"),
      "could not seed settings that are gone");
  Registry newer(roots);
  diagnostics.clear();
  check(newer.load(diagnostics) && diagnostics.size() == 2 &&
            std::ranges::count(diagnostics, "system.pointer.gone", &Diagnostic::path) == 1 &&
            std::ranges::count(diagnostics, "system.pointer.devices.Mouse.tilt",
                               &Diagnostic::path) == 1,
        "settings the schema does not have were not reported");
  check(newer.get("system.pointer.speed")->asNumber() == 2.5 &&
            newer.get("system.pointer.devices.Mouse.wheel")->asInteger() == 5,
        "the rest of their file was not read");
  check(!newer.set("system.pointer.gone", Value(int64_t(1)), error),
        "a setting the schema does not have was set");
  check(newer.set("system.pointer.speed", Value(3.0), error),
        "a file that had a setting the schema does not could not be written");
  auto written = readAll((roots.user + "/System/Pointer.json").c_str());
  check(written.find("gone") == std::string::npos && written.find("tilt") == std::string::npos &&
            written.find("wheel") != std::string::npos,
        "a write kept a setting the schema does not have, or lost one it has");

  const auto keys = registry.keys();
  check(std::find(keys.begin(), keys.end(), "system.display.color.temperature") != keys.end(),
        "a nested key was missing from the key space");
  check(registry.describe("system.display.scale") != nullptr &&
            registry.describe("system.display.scale")->find("maximum") != nullptr,
        "a key was not described by its schema");

  // A read-only domain uses its defaults, and neither a write nor a file overrides them.
  check(writeTree(roots.system + "/System/Boot.schema.json",
                  R"json({"type":"object","readOnly":true,"properties":{
                    "initialProgram":{"type":"string","default":"/Apps/Shell"}}})json"),
        "could not seed the read-only schema");
  Registry fixed(roots);
  diagnostics.clear();
  check(fixed.load(diagnostics) && diagnostics.empty(), "a read-only domain did not load");
  check(fixed.get("system.boot.initialProgram")->asString() == "/Apps/Shell",
        "a read-only default did not apply");
  check(!fixed.set("system.boot.initialProgram", Value("/Apps/Other"), error) &&
            error.message == "is read only",
        "a write to a read-only key was accepted");
  check(!fixed.reset("system.boot.initialProgram", error) && error.message == "is read only",
        "a reset of a read-only key was accepted");
  check(fixed.domain("system.boot")->schema().readOnly("initialProgram") &&
            !fixed.domain("system.display")->schema().readOnly("scale"),
        "readOnly was not inherited from the schema root");
  check(writeTree(roots.user + "/System/Boot.json", "{\"initialProgram\": \"/Apps/Other\"}\n"),
        "could not seed a read-only override");
  Registry overridden(roots);
  diagnostics.clear();
  check(overridden.load(diagnostics) && diagnostics.size() == 1 &&
            overridden.get("system.boot.initialProgram")->asString() == "/Apps/Shell",
        "a file overriding a read-only key was not refused and reported");

  for (const char *leaf :
       {"/System/System/Display.schema.json", "/System/System/Display.json",
        "/System/System/Orphan.json", "/System/System/Boot.schema.json", "/User/System/Boot.json",
        "/System/Apps/Example.schema.json", "/User/System/Display.json"}) {
    ::unlink((root + leaf).c_str());
  }
  for (const char *leaf :
       {"/System/System", "/System/Apps", "/System", "/User/System", "/User", ""}) {
    ::rmdir((root + leaf).c_str());
  }
}
} // namespace

int main(int argc, char **argv) {
  using desktop::settings::Diagnostic;
  using desktop::settings::Schema;
  using desktop::settings::Store;
  using desktop::settings::Value;

  Schema schema;
  Diagnostic error;
  check(Schema::parse(schemaText, schema, error), "schema was refused");
  check(schema.valid(), "parsed schema is not valid");

  Value parsed;
  check(desktop::settings::parseSettingsJson(
            "// why\n{\"display\": {/* the panel */ \"scale\": 1.5, \"rotation\": 90,},}\n", parsed,
            error),
        "commented JSON with trailing commas was refused");
  check(parsed.atPath("display.scale") && parsed.atPath("display.scale")->asNumber() == 1.5 &&
            parsed.atPath("display.rotation")->isInteger(),
        "commented JSON was not converted");
  check(!desktop::settings::parseJson("{\"a\": 1} // why", parsed, error),
        "plain JSON accepted a comment");

  Store store(schema);
  check(store.loadText(R"({"display": {"scale": 2.0}})", R"({"display": {"scale": 1.5}})", error),
        "layered settings were refused");
  check(store.get("display.scale") && store.get("display.scale")->asNumber() == 1.5,
        "user settings did not override system settings");
  check(store.get("display.rotation") && store.get("display.rotation")->asInteger() == 0,
        "schema default was not applied");
  check(store.get("display.color.profile") &&
            store.get("display.color.profile")->asString() == "sRGB",
        "nested schema default was not applied");
  check(!store.loadText("{\n  \"display\": {\n    \"scale\": [\n", "", error),
        "invalid JSON was accepted during reload");
  check(error.source == "system settings" && error.line == 4,
        "JSON diagnostics did not identify their source location");
  check(store.get("display.scale")->asNumber() == 1.5,
        "invalid reload replaced the active configuration");
  check(!store.loadText("[1, 2]", "", error), "a settings file that is not an object was accepted");
  Store blank(schema);
  check(blank.loadText(" \n", "", error), "a settings file of white space was refused");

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

  // The applications hidden from the launcher: each hidden and shown apart from the rest, once.
  {
    namespace launching = desktop::settings::launching;
    Schema launcher;
    check(Schema::parse(R"({"type": "object", "properties": {"hidden":
              {"type": "array", "default": [], "items": {"type": "string"}}}})",
                        launcher, error),
          "the hidden applications' schema was refused");
    Store hidden(launcher);
    check(hidden.loadText("", "", error) && launching::hidden(&hidden).empty() &&
              launching::hidden(nullptr).empty(),
          "applications were hidden before any was");
    check(launching::show(hidden, "Files", false, error) &&
              launching::show(hidden, "Terminal --hold top", false, error) &&
              launching::show(hidden, "Files", false, error) &&
              launching::hidden(&hidden) ==
                  std::vector<std::string>{"Terminal --hold top", "Files"},
          "hiding applications did not list each once");
    check(launching::show(hidden, "Files", true, error) &&
              launching::show(hidden, "Viewer", true, error) &&
              launching::hidden(&hidden) == std::vector<std::string>{"Terminal --hold top"},
          "showing an application changed the others");
  }

  char path[128];
  std::snprintf(path, sizeof(path), "/tmp/desktopos-settings-test-%ld.json",
                static_cast<long>(::getpid()));
  check(writeSeed(path, "{\n  // keep this rationale\n  \"display\": {\"scale\": 1.5}\n}\n"),
        "could not seed settings file");
  Store fileStore(schema);
  check(fileStore.load({"", path}, error), "a commented settings file was refused");
  check(fileStore.set("display.scale", Value(1.25), error), "file setting was refused");
  check(fileStore.set("display.color.profile", Value("P3"), error), "a nested setting was refused");
  check(fileStore.save(error), "settings file was not saved atomically");
  check(readAll(path) == "{\n  \"display\": {\n    \"scale\": 1.25,\n    \"color\": {\n      "
                         "\"profile\": \"P3\"\n    }\n  }\n}\n",
        "a saved settings file was not the pretty JSON expected");
  check(fileStore.reset("display.color.profile", error) && fileStore.save(error) &&
            readAll(path) == "{\n  \"display\": {\n    \"scale\": 1.25\n  }\n}\n",
        "reset left an object that sets nothing");
  auto saving = fileStore.saving();
  check(fileStore.set("display.scale", Value(1.5), error) && saving(error) &&
            readAll(path) == "{\n  \"display\": {\n    \"scale\": 1.25\n  }\n}\n",
        "a save taken before a change did not write the values from before it");
  check(writeSeed(path, R"({"display": {"scale": 2.0}})"), "could not edit settings externally");
  check(fileStore.reload(error), "valid external settings edit was refused");
  check(fileStore.get("display.scale")->asNumber() == 2.0,
        "valid external settings edit was not applied");
  check(writeSeed(path, R"({"display": {"scale": 3.0}})"), "could not seed invalid external edit");
  check(!fileStore.reload(error), "invalid external settings edit was accepted");
  check(fileStore.get("display.scale")->asNumber() == 2.0,
        "invalid external edit replaced the active configuration");
  ::unlink(path);

  registryTests();
  formatTests();
  layerTests();
  pathTests();
  stateTests();
  draftTests();
  bundleTests();
  for (int index = 1; index < argc; ++index) {
    schemaFileTests(argv[index]);
  }

  Value json;
  check(desktop::settings::parseJson(R"({"enabled":true,"count":3})", json, error),
        "JSON was refused");
  std::string encoded;
  check(desktop::settings::formatJson(json, encoded, error, false) &&
            encoded == R"({"enabled":true,"count":3})",
        "compact JSON output was not as expected");
  Value numbers(Value::Object{{"scale", Value(2.0)},
                              {"small", Value(0.1)},
                              {"servers", Value(Value::Array{Value("a"), Value("b")})},
                              {"empty", Value(Value::Object{})}});
  check(desktop::settings::formatJson(numbers, encoded, error) &&
            encoded == "{\n  \"scale\": 2.0,\n  \"small\": 0.1,\n  \"servers\": [\"a\", \"b\"],\n"
                       "  \"empty\": {}\n}\n",
        "pretty JSON output was not as expected");
  check(desktop::settings::parseJson(encoded, json, error) && json == numbers &&
            json.find("scale")->type() == Value::Type::kNumber,
        "pretty JSON did not read back as the same values");
  check(!desktop::settings::parseJson(R"({"unset":null})", json, error),
        "JSON null entered the settings model");

  return failures;
}
