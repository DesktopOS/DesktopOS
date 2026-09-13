#include "../shell/model.h"
#include "include/core/SkPicture.h"
#include "include/core/SkPictureRecorder.h"
#include "model.h"
#include <cstdio>
#include <drawing/raster.h>
#include <fstream>
#include <iterator>
#include <ui/paint.h>

namespace desktop::settings {
namespace {
int failures = 0;
void check(bool condition, const char *message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    ++failures;
  }
}
void controls() {
  Model model;
  ui::Tree tree;
  check(tree.update(model.view()), "Settings declaration accepted");
  tree.layout(400, 600);
  check(tree.key(ui::Key::Tab) && tree.focus() == "name", "Tab focuses first field");
  tree.key(ui::Key::Home);
  tree.text("A");
  check(model.name.get() == "AMy Desktop", "field writes the bound value");
  tree.update(model.view());
  check(tree.focus() == "name" && tree.find("name")->caret == 1,
        "rebuild preserves focus and caret");
  tree.text("B");
  tree.key(ui::Key::Delete);
  tree.key(ui::Key::Backspace);
  check(model.name.get() == "Ay Desktop", "insertion, Delete and Backspace edit at the caret");
  check(!tree.text("\n") && !tree.text("\xc3\xa9"), "field rejects unsupported composed text");
  tree.key(ui::Key::Tab);
  tree.key(ui::Key::Space);
  check(!model.notifications.get(), "keyboard toggles binding");
  check(!tree.key(ui::Key::Space, false, true) && !model.notifications.get(),
        "repeat cannot retoggle");
  tree.update(model.view());
  check(tree.focus() == "notifications", "checkbox focus survives state update");
  for (int i = 0; i < 9; ++i) {
    tree.key(ui::Key::Tab);
  }
  check(tree.focus() == "feature-7" && tree.find("list")->offset > 0,
        "Tab reveals clipped list items");
  tree.key(ui::Key::Tab, true);
  check(tree.focus() == "feature-6", "reverse traversal");
  auto list = tree.find("list")->clip;
  tree.wheel(list.x + 2, list.y + 2, -10000);
  tree.update(model.view());
  check(tree.find("list")->offset == 0, "declaration refresh preserves wheel position");
  tree.focusWindow(false);
  check(!tree.key(ui::Key::Space), "unfocused window rejects keys");
  tree.focusWindow(true);
  model.name.set("");
  tree.update(model.view());
  check(!ui::enabled(tree.find("save")->element), "empty name disables Apply");
  auto oldFocus = tree.focus();
  check(!tree.update(ui::column("duplicate", {ui::label("duplicate", "bad")})) &&
            tree.focus() == oldFocus,
        "duplicate IDs reject the whole declaration");
  tree.update(ui::column("new", {ui::label(oldFocus, "replacement")}));
  check(tree.focus().empty(), "role changes discard focus");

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
      Model model;
      ui::Tree tree;
      tree.update(model.view());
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
