#include "../shell/model.h"
#include "form.h"
#include "include/core/SkPicture.h"
#include "include/core/SkPictureRecorder.h"
#include <cstdio>
#include <drawing/raster.h>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <sys/stat.h>
#include <ui/paint.h>
#include <unistd.h>

namespace desktop::settings {
namespace {
int failures = 0;
void check(bool condition, const char *message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    ++failures;
  }
}

// A schema tree this test owns, so that what the form is built from is visible here rather than in
// whatever happens to be installed. The keys and the controls they produce are the point: nothing
// below names a control that a schema property did not ask for.
const char *kDesktopSchema = R"json(
{
  "title": "Desktop", "type": "object", "additionalProperties": false,
  "properties": {
    "name": {"type": "string", "title": "Desktop name", "default": "My Desktop",
             "minLength": 1, "maxLength": 80},
    "notifications": {"type": "boolean", "title": "Show notifications", "default": true},
    "reducedMotion": {"type": "boolean", "title": "Reduce motion", "default": false}
  }
}
)json";

const char *kDisplaySchema = R"json(
{
  "title": "Display", "type": "object", "additionalProperties": false,
  "properties": {
    "scale": {"type": "number", "title": "Display scaling", "minimum": 0.5, "maximum": 4.0,
              "default": 2.0, "x-ui-unit": "x"},
    "rotation": {"type": "integer", "title": "Rotation", "enum": [0, 90, 180, 270], "default": 0}
  }
}
)json";

const char *kAppSchema = R"json(
{
  "title": "Settings", "type": "object", "additionalProperties": false,
  "properties": {
    "quickAccess": {"type": "array", "title": "Quick access items", "minItems": 8, "maxItems": 8,
                    "items": {"type": "boolean"},
                    "x-ui-titles": ["Files", "Console", "Settings", "Drawing demo", "Processes",
                                    "Storage", "Devices", "System information"],
                    "default": [true, true, true, false, false, false, false, false]}
  }
}
)json";

bool writeTree(const std::string &path, const char *text) {
  for (size_t position = path.find('/', 1); position != std::string::npos;
       position = path.find('/', position + 1)) {
    ::mkdir(path.substr(0, position).c_str(), 0700);
  }
  const int descriptor = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (descriptor < 0) {
    return false;
  }
  const auto length = std::strlen(text);
  const bool written = ::write(descriptor, text, length) == static_cast<ssize_t>(length);
  return ::close(descriptor) == 0 && written;
}

std::string scratchRoot() {
  char buffer[128];
  std::snprintf(buffer, sizeof(buffer), "/tmp/desktopos-settings-form-%ld",
                static_cast<long>(::getpid()));
  return buffer;
}

void removeTree(const std::string &root) {
  for (const char *leaf : {"/Schemas/System/Desktop.json", "/Schemas/System/Display.json",
                           "/Schemas/Apps/Settings.json", "/User/System/Desktop.toml",
                           "/User/System/Display.toml", "/User/Apps/Settings.toml"}) {
    ::unlink((root + leaf).c_str());
  }
  for (const char *leaf : {"/Schemas/System", "/Schemas/Apps", "/Schemas", "/User/System",
                           "/User/Apps", "/User", ""}) {
    ::rmdir((root + leaf).c_str());
  }
}

// The registry the form tests are built on. Returned by pointer because the form holds schema nodes
// that belong to it, so it has to outlive every tree built from it.
std::unique_ptr<Registry> scratchRegistry(const std::string &root) {
  const bool seeded = writeTree(root + "/Schemas/System/Desktop.json", kDesktopSchema) &&
                      writeTree(root + "/Schemas/System/Display.json", kDisplaySchema) &&
                      writeTree(root + "/Schemas/Apps/Settings.json", kAppSchema);
  check(seeded, "the form test schema tree was written");
  auto registry =
      std::make_unique<Registry>(Roots{root + "/Schemas", root + "/System", root + "/User"});
  std::vector<Diagnostic> diagnostics;
  check(registry->load(diagnostics) && diagnostics.empty(), "the form test schema tree loaded");
  return registry;
}
void controls() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  Form form;
  form.build(*registry);
  auto *name = form.field("system.desktop.name");
  auto *notifications = form.field("system.desktop.notifications");
  auto *rotation = form.field("system.display.rotation");
  auto *scale = form.field("system.display.scale");
  check(name && notifications && rotation && scale, "every schema property produced a control");
  if (!name || !notifications || !rotation || !scale) {
    removeTree(root);
    return;
  }

  ui::Tree tree;
  check(tree.update(form.view()), "generated Settings declaration accepted");
  tree.layout(400, 600);

  // The schema chose each control: a string is a field, a boolean a checkbox, and an enum a row of
  // buttons. The caption carries the range and unit the schema declared.
  check(scale->title == "Display scaling (0.5-4 x)", "a numeric caption carries range and unit");
  check(tree.find("system.display.rotation-90"), "an enum property produced a button per choice");
  check(!ui::enabled(tree.find("system.display.rotation-0")->element),
        "the chosen enum value is the one that cannot be chosen again");

  // System domains come before application ones, so the first field is the desktop's name.
  check(tree.key(ui::Key::Tab) && tree.focus() == "system.desktop.name",
        "Tab focuses the first generated field");
  tree.key(ui::Key::Home);
  tree.text("A");
  check(name->content.get() == "AMy Desktop", "field writes the bound value");
  tree.update(form.view());
  check(tree.focus() == "system.desktop.name" && tree.find("system.desktop.name")->caret == 1,
        "rebuild preserves focus and caret");
  tree.text("B");
  tree.key(ui::Key::Delete);
  tree.key(ui::Key::Backspace);
  check(name->content.get() == "Ay Desktop", "insertion, Delete and Backspace edit at the caret");
  check(!tree.text("\n") && !tree.text("\xc3\xa9"), "field rejects unsupported composed text");
  tree.key(ui::Key::Tab);
  tree.key(ui::Key::Space);
  check(!notifications->flag.get(), "keyboard toggles binding");
  check(!tree.key(ui::Key::Space, false, true) && !notifications->flag.get(),
        "repeat cannot retoggle");
  tree.update(form.view());
  check(tree.focus() == "system.desktop.notifications", "checkbox focus survives state update");

  // Pressing an enum button is the schema-driven way to set that property.
  check(tree.pointer(tree.find("system.display.rotation-90")->bounds.x + 2,
                     tree.find("system.display.rotation-90")->bounds.y + 2),
        "an enum button takes a click");
  check(rotation->content.get() == "90", "the enum button set its property");

  // The array's elements are in a scroll of their own, which is what keeps a long one from pushing
  // the rest of the form off the window.
  tree.update(form.view());
  while (tree.focus() != "apps.settings.quickAccess-7" && tree.key(ui::Key::Tab)) {
  }
  check(tree.focus() == "apps.settings.quickAccess-7" &&
            tree.find("apps.settings.quickAccess-items")->offset > 0,
        "Tab reveals clipped array items");
  tree.key(ui::Key::Tab, true);
  check(tree.focus() == "apps.settings.quickAccess-6", "reverse traversal");
  auto list = tree.find("apps.settings.quickAccess-items")->clip;
  tree.wheel(list.x + 2, list.y + 2, -10000);
  tree.update(form.view());
  check(tree.find("apps.settings.quickAccess-items")->offset == 0,
        "declaration refresh preserves wheel position");
  tree.focusWindow(false);
  check(!tree.key(ui::Key::Space), "unfocused window rejects keys");
  tree.focusWindow(true);

  // Restoring defaults puts every control back to what its schema declares, across all domains.
  form.restoreDefaults();
  check(name->content.get() == "My Desktop" && notifications->flag.get() &&
            rotation->content.get() == "0" && scale->content.get() == "2",
        "restore defaults reads every default out of the schemas");

  name->content.set("");
  tree.update(form.view());
  check(!ui::enabled(tree.find("apply")->element), "an empty required field disables Apply");
  name->content.set("My Desktop");

  // Applying writes each domain's own file, and a fresh registry reads them back.
  scale->content.set("1.25");
  rotation->content.set("90");
  Diagnostic error;
  check(form.apply(*registry, error), "the generated form saved every domain");
  Registry reopened(registry->roots());
  std::vector<Diagnostic> diagnostics;
  check(reopened.load(diagnostics) && diagnostics.empty(), "the written tree reloaded");
  check(reopened.get("system.display.scale")->asNumber() == 1.25 &&
            reopened.get("system.display.rotation")->asInteger() == 90 &&
            reopened.get("apps.settings.quickAccess")->asArray().size() == 8,
        "each domain's values reached its own file");

  // A field that will not parse as its schema type is refused before anything is written, and one
  // that parses but breaks a constraint is refused by the schema. Both name the fully-qualified key
  // rather than the tail of it, because that is what the person typed and what the CLI would take.
  scale->content.set("wide");
  check(!form.apply(*registry, error) && error.path == "system.display.scale",
        "a value that is not the schema's type names the key it came from");
  scale->content.set("9");
  check(!form.apply(*registry, error) && error.path == "system.display.scale",
        "a value outside the schema's range names the key it came from");
  Registry unchanged(registry->roots());
  diagnostics.clear();
  check(unchanged.load(diagnostics) && unchanged.get("system.display.scale")->asNumber() == 1.25,
        "a refused apply left the file as it was");

  removeTree(root);

  ui::Binding<std::string> binding;
  ui::Action action;
  std::shared_ptr<bool> pending;
  int calls = 0;
  {
    ui::State<std::string> state("owned");
    binding = state.bind();
    ui::Lifetime lifetime;
    action = {lifetime.token(), [&] { ++calls; }};
    pending = lifetime.token().lock();
    action.invoke();
    lifetime.cancel();
    action.invoke();
    tree.update(ui::column("root", {ui::field("field", "Name", binding)}));
    tree.key(ui::Key::Tab);
  }
  binding.set("expired");
  action.invoke();
  check(!binding.valid() && binding.get().empty() && calls == 1 && !*pending && !tree.text("late"),
        "expired state and canceled owners reject callbacks and edits");
  ui::State<std::string> value(std::string(64, 'a'));
  tree.update(ui::column("root", {ui::field("edit", "Name", value.bind())}));
  tree.key(ui::Key::Tab);
  check(!tree.text("b") && value.get().size() == 64, "field enforces its input limit");
  tree.key(ui::Key::Home);
  tree.update(ui::column("root", {}));
  tree.update(ui::column("root", {ui::field("edit", "Name", value.bind())}));
  check(tree.find("edit")->caret == 64 && tree.focus().empty(),
        "removed IDs lose interaction state");
  {
    ui::Lifetime lifetime;
    tree.update(ui::column("root", {ui::button("replace", "Replace", {lifetime.token(), [&] {
                                                                        ++calls;
                                                                        tree.update(
                                                                            ui::column("root", {}));
                                                                      }})}));
    tree.key(ui::Key::Tab);
    tree.key(ui::Key::Enter);
    check(calls == 2 && !tree.find("replace"), "callback can replace its own declaration");
    pending = lifetime.token().lock();
  }
  check(!*pending, "owner destruction cancels a token retained by asynchronous work");
}
void raster(const std::vector<unsigned char> &bytes, const char *output) {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  for (uint32_t scale : {120u, 150u, 240u}) {
    for (uint32_t width : {1u, 240u, 480u}) {
      constexpr uint32_t height = 660;
      auto pw = window::pixelsFor(width, scale), ph = window::pixelsFor(height, scale);
      auto stride = pw + 7;
      constexpr uint32_t guard = 0x12abcdef;
      std::vector<uint32_t> pixels(size_t(stride) * ph + 32, guard);
      auto target = drawing::wrapRaster({pixels.data() + 16, pw, ph, stride * 4});
      check(bool(target), "raster surface created");
      if (!target) {
        continue;
      }
      Form form;
      form.build(*registry);
      ui::Tree tree;
      tree.update(form.view());
      tree.layout(width, height);
      tree.key(ui::Key::Tab);
      sk_sp<SkPicture> picture;
      {
        auto face = font::Face::open({bytes.data(), bytes.size()}, window::pixelsFor(14, scale));
        check(bool(face), "font loaded");
        if (!face) {
          return;
        }
        drawing::Text text(*face);
        check(ui::paint(*target->getCanvas(), tree, text, scale / 120.0f),
              "Settings raster painted");
        SkPictureRecorder recorder;
        check(ui::paint(*recorder.beginRecording(pw, ph), tree, text, scale / 120.0f),
              "Settings recorded");
        picture = recorder.finishRecordingAsPicture();
      }
      auto expected = pixels;
      target->getCanvas()->clear(0xff000000);
      target->getCanvas()->drawPicture(picture);
      check(pixels == expected, "recorded controls retain text resources after face destruction");
      bool intact = true;
      for (size_t i = 0; i < 16; ++i) {
        intact &= pixels[i] == guard && pixels[pixels.size() - 1 - i] == guard;
      }
      for (uint32_t y = 0; y < ph; ++y) {
        for (uint32_t x = pw; x < stride; ++x) {
          intact &= pixels[16 + size_t(y) * stride + x] == guard;
        }
      }
      check(intact, "narrow and scaled painting preserves guard pixels");
      if (output && scale == 120 && width == 480) {
        auto file = std::fopen(output, "wb");
        check(bool(file), "preview opened");
        if (!file) {
          continue;
        }
        std::fprintf(file, "P6\n%u %u\n255\n", pw, ph);
        for (uint32_t y = 0; y < ph; ++y) {
          for (uint32_t x = 0; x < pw; ++x) {
            auto value = pixels[16 + size_t(y) * stride + x];
            unsigned char rgb[] = {static_cast<unsigned char>(value >> 16),
                                   static_cast<unsigned char>(value >> 8),
                                   static_cast<unsigned char>(value)};
            std::fwrite(rgb, 1, 3, file);
          }
        }
        std::fclose(file);
      }
    }
  }
  removeTree(root);
}
} // namespace
int tests(const char *output) {
  {
    ui::State<std::string> value("");
    ui::Tree tree;
    check(tree.update(ui::field("app", "App name", value.bind(), true)),
          "compact field declaration");
    tree.layout(320, 36, 4);
    check(tree.root().bounds.x == 4 && tree.root().bounds.height == 28,
          "compact field fits the bar");
    check(tree.pointer(12, 12) && tree.text("Console"), "compact field receives launcher input");
    tree.key(ui::Key::Left);
    tree.key(ui::Key::Backspace);
    check(value.get() == "Consoe", "compact field retains native editing");
    tree.update(ui::field("app", "App name", value.bind(), true));
    check(tree.root().bounds.x == 4 && tree.focus() == "app", "updates preserve padding and focus");
  }
  {
    shell::Model model;
    std::vector<std::string> launched;
    model.launch = [&](std::string name) {
      check(model.name.get().empty(), "submission clears the field before launching");
      launched.push_back(std::move(name));
    };
    model.name.set("Console");
    model.submit();
    model.name.set("Settings");
    ui::Tree tree;
    tree.update(model.view());
    tree.layout(400, 36, 4);
    auto button = tree.find("launch");
    check(button && button->bounds.width == 80 && button->bounds.height == 28,
          "launch button fits beside the field");
    check(tree.pointer(350, 15), "launch button receives clicks");
    model.submit();
    check(launched == std::vector<std::string>{"Console", "Settings"},
          "button and Enter share submission; empty submits do nothing");
  }
  {
    ui::Lifetime owner;
    ui::State<bool> ticked(false);
    ui::Tree tree;
    auto view = [&](bool available) {
      return ui::row("bar", {ui::button("go", "Go", {owner.token(), [] {}}, available),
                             ui::checkbox("tick", "Tick", ticked.bind())});
    };
    tree.update(view(true));
    tree.layout(400, 40, 4);
    auto go = tree.find("go")->bounds;
    auto tick = tree.find("tick")->bounds;
    check(tree.hover(go.x + 2, go.y + 2) && tree.hovered() == "go", "the pointer raises a button");
    check(!tree.hover(go.x + 3, go.y + 3), "a report inside the same control repaints nothing");
    check(tree.hover(tick.x + 2, tick.y + 2) && tree.hovered() == "tick",
          "crossing to the next control moves the hover");
    check(tree.unhover() && tree.hovered().empty(), "leaving the window drops the hover");
    check(!tree.unhover(), "and there is nothing left to drop");
    tree.hover(go.x + 2, go.y + 2);
    tree.focusWindow(false);
    check(tree.hovered() == "go", "hover outlives the window's keyboard focus");
    tree.update(view(false));
    check(tree.hovered().empty(), "a disabled control cannot stay raised");
  }
  controls();
  std::ifstream file(FONT_DIRECTORY "NotoSans-Regular.ttf", std::ios::binary);
  std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(file), {}};
  check(!bytes.empty(), "font fixture opened");
  if (!bytes.empty()) {
    raster(bytes, output);
  }
  std::printf("Declarative controls: %d failures\n", failures);
  return failures != 0;
}
} // namespace desktop::settings
int main(int argc, char **argv) { return desktop::settings::tests(argc > 1 ? argv[1] : nullptr); }
