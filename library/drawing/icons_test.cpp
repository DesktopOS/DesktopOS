/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Icon set tests
 *   Desktop Drawing Library
 **********************************************************/
#include <drawing/icons.h>
#include <drawing/raster.h>
#include <icons/controls.h>
#include <icons/cursors.h>
#include <icons/window.h>

#include <cstring>
#include <stdio.h>
#include <string>
#include <vector>

// Every installed set, as the build compiled it out of icons/, read and drawn here. What a set
// holds is checked against what the running system asks of it, and what the reader refuses is
// checked against bundles broken on purpose.
namespace {

using desktop::drawing::Icon;
using desktop::drawing::Icons;
using desktop::drawing::Palette;

int failures = 0;

void check(const std::string &what, bool held) {
  if (!held) {
    printf("%s\n", what.c_str());
    ++failures;
  }
}

std::vector<uint8_t> readSet(std::string_view set) {
  std::string path = ICON_DIRECTORY;
  path.append(set);
  path.append(".icons");

  std::vector<uint8_t> bytes;
  if (auto *file = fopen(path.c_str(), "rb")) {
    uint8_t block[4096];
    for (size_t took = fread(block, 1, sizeof(block), file); took != 0;
         took = fread(block, 1, sizeof(block), file)) {
      bytes.insert(bytes.end(), block, block + took);
    }
    fclose(file);
  }
  return bytes;
}

constexpr uint32_t kPaper = 0xff123456;

// An icon drawn at a scale onto a canvas of exactly its size there.
struct Drawn {
  std::vector<uint32_t> pixels;
  uint32_t width = 0;
  uint32_t height = 0;

  uint32_t at(uint32_t x, uint32_t y) const { return pixels[y * width + x]; }

  uint32_t ink() const {
    uint32_t count = 0;
    for (auto pixel : pixels) {
      count += pixel != kPaper;
    }
    return count;
  }

  uint32_t count(uint32_t color) const {
    uint32_t found = 0;
    for (auto pixel : pixels) {
      found += pixel == color;
    }
    return found;
  }
};

// With a margin all round, so that ink outside the icon's own size is seen rather than clipped.
constexpr uint32_t kMargin = 4;

Drawn draw(const Icon &icon, float scale, const Palette &palette = {}) {
  Drawn result;
  result.width = static_cast<uint32_t>(std::ceil(icon.size().width() * scale)) + 2 * kMargin;
  result.height = static_cast<uint32_t>(std::ceil(icon.size().height() * scale)) + 2 * kMargin;
  result.pixels.assign(size_t{result.width} * result.height, kPaper);

  auto surface = desktop::drawing::wrapRaster(
      {result.pixels.data(), result.width, result.height, result.width * 4});
  auto &canvas = *surface->getCanvas();
  canvas.translate(kMargin, kMargin);
  canvas.scale(scale, scale);
  icon.draw(canvas, palette);
  return result;
}

bool inkOutside(const Drawn &drawn) {
  for (uint32_t y = 0; y < drawn.height; ++y) {
    for (uint32_t x = 0; x < drawn.width; ++x) {
      auto inside =
          x >= kMargin && y >= kMargin && x < drawn.width - kMargin && y < drawn.height - kMargin;
      if (!inside && drawn.at(x, y) != kPaper) {
        return true;
      }
    }
  }
  return false;
}

void everyInstalledIcon() {
  for (auto set : {desktop::icons::controls::kSet, desktop::icons::cursors::kSet,
                   desktop::icons::window::kSet}) {
    auto icons = Icons::copy(readSet(set));
    check(std::string(set) + " opens", icons != nullptr);
    if (!icons) {
      continue;
    }
    check(std::string(set) + " is not empty", icons->count() > 0);

    // Every icon draws at every scale the system runs at, more at a larger one, and nothing
    // outside the size it says it is: the size is what a caller clips and damages by.
    for (size_t index = 0; index < icons->count(); ++index) {
      std::string name(icons->name(index));
      auto icon = icons->find(name);
      check(name + " is found by its name", icon.has_value());
      if (!icon) {
        continue;
      }

      uint32_t previous = 0;
      for (auto scale : {1.0f, 1.5f, 2.0f}) {
        auto drawn = draw(*icon, scale);
        auto label = name + " at " + std::to_string(scale);
        check(label + " draws something", drawn.ink() > 0);
        check(label + " draws more than a smaller scale", drawn.ink() > previous);
        check(label + " stays inside its size", !inkOutside(drawn));
        previous = drawn.ink();
      }
    }
  }
}

void names() {
  auto cursors = Icons::copy(readSet(desktop::icons::cursors::kSet));
  auto window = Icons::copy(readSet(desktop::icons::window::kSet));
  if (!cursors || !window) {
    check("the sets open", false);
    return;
  }

  // What the Compositor asks for, by the names generated beside the bundles.
  check("the arrow is a cursor", cursors->find(desktop::icons::cursors::kArrow).has_value());
  check("close is a window picture", window->find(desktop::icons::window::kClose).has_value());
  check("minimize is a window picture",
        window->find(desktop::icons::window::kMinimize).has_value());
  check("program is a window picture", window->find(desktop::icons::window::kProgram).has_value());

  check("a name no set holds is not found", !window->find("nothing").has_value());
  check("nor is an empty one", !window->find("").has_value());
  check("nor one from another set", !window->find(desktop::icons::cursors::kArrow).has_value());
  check("names are listed in byte order", window->name(0) < window->name(1));
  check("past the end is no name", window->name(window->count()).empty());

  // The arrow is twelve units by nineteen with its tip at the origin, which is what the pointer's
  // damage is computed from.
  auto arrow = cursors->find(desktop::icons::cursors::kArrow);
  check("the arrow is 12 wide", arrow->size().width() == 12);
  check("and 19 tall", arrow->size().height() == 19);
  check("with its hotspot at the tip", arrow->hotspot() == SkPoint::Make(0, 0));
}

void arrow() {
  auto cursors = Icons::copy(readSet(desktop::icons::cursors::kSet));
  if (!cursors) {
    return;
  }
  auto drawn = draw(*cursors->find(desktop::icons::cursors::kArrow), 2.0f);

  // White inside and black at the edge, with the black inside the white's boundary: the outline is
  // a stroke clipped to the arrow, so the tip itself is black and so is nothing beyond the arrow.
  check("the arrow is filled white", drawn.count(0xffffffff) > 0);
  check("and outlined in black", drawn.count(0xff000000) > 0);
  check("its tip is the outline", drawn.at(kMargin, kMargin + 2) == 0xff000000);
  check("and nothing is left of the tip", drawn.at(kMargin - 1, kMargin + 2) == kPaper);
}

void palettes() {
  auto window = Icons::copy(readSet(desktop::icons::window::kSet));
  if (!window) {
    return;
  }
  auto close = *window->find(desktop::icons::window::kClose);

  // The X is drawn in the text role. Without a palette it is the black it was authored in; with
  // one it is whatever the palette says, and a palette naming some other role changes nothing.
  auto authored = draw(close, 2.0f);
  auto red = draw(close, 2.0f, Palette().set("text", 0xffff0000));
  auto unrelated = draw(close, 2.0f, Palette().set("accent", 0xffff0000));

  check("the X is authored black", authored.count(0xff000000) > 0);
  check("a palette recolours its role", red.count(0xffff0000) > 0 && red.count(0xff000000) == 0);
  check("the same pixels are ink either way", red.ink() == authored.ink());
  check("another role changes nothing", unrelated.pixels == authored.pixels);

  // Setting a role twice keeps the second.
  auto twice = Palette().set("text", 0xff00ff00).set("text", 0xffff0000);
  check("a role set twice is the last colour", twice.find("text") == 0xffff0000u);
  check("an unset role is not found", !twice.find("background").has_value());

  // The program icon's caption is a literal colour, which no palette reaches.
  auto program = *window->find(desktop::icons::window::kProgram);
  auto plain = draw(program, 1.0f);
  auto themed =
      draw(program, 1.0f, Palette().set("text", 0xff000000).set("background", 0xffffffff));
  check("the program icon's caption is light blue", plain.count(0xffa6caf0) > 0);
  check("a palette of the authored colours changes nothing", plain.pixels == themed.pixels);
}

void anchors() {
  auto controls = Icons::copy(readSet(desktop::icons::controls::kSet));
  if (!controls) {
    check("the Controls set opens", false);
    return;
  }

  // The battery leaves its level to code: a rectangle inside the body, which the body's own
  // drawing does not cover, since the anchor's shape is not drawn.
  auto battery = *controls->find(desktop::icons::controls::kBattery);
  auto level = battery.anchor(desktop::icons::controls::anchors::kLevel);
  check("the battery declares its level", level.has_value());
  if (level) {
    check("the level is where battery.svg puts it", *level == SkRect::MakeXYWH(6, 12, 16, 8));
    auto drawn = draw(battery, 1.0f);
    auto middle = drawn.at(kMargin + 14, kMargin + 16);
    check("the level's shape is not drawn", middle == 0xffffffff);
  }
  check("an undeclared anchor is not found", !battery.anchor("nothing").has_value());
  check("nor is one on an icon without any",
        !controls->find(desktop::icons::controls::kPower)
             ->anchor(desktop::icons::controls::anchors::kLevel)
             .has_value());
}

void refusals() {
  auto good = readSet(desktop::icons::window::kSet);
  if (good.empty()) {
    return;
  }

  auto refused = [&](const char *what, auto &&change) {
    auto bytes = good;
    change(bytes);
    check(std::string("refuses ") + what, Icons::copy(bytes) == nullptr);
  };
  auto put = [](std::vector<uint8_t> &bytes, size_t offset, uint32_t value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
  };
  auto get = [](const std::vector<uint8_t> &bytes, size_t offset) {
    uint32_t value;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
  };

  check("accepts the bundle unchanged", Icons::copy(good) != nullptr);
  refused("nothing", [](auto &bytes) { bytes.clear(); });
  refused("a short header", [](auto &bytes) { bytes.resize(20); });
  refused("another magic", [](auto &bytes) { bytes[0] = 'X'; });
  refused("another version", [&](auto &bytes) { put(bytes, 4, 3); });
  refused("a truncated file", [](auto &bytes) { bytes.pop_back(); });
  refused("a longer file", [](auto &bytes) { bytes.push_back(0); });

  auto icons = get(good, 16);
  auto layers = get(good, 32);
  auto layerCount = get(good, 28);
  refused("an icon table past the end", [&](auto &bytes) { put(bytes, 12, 1u << 28); });
  refused("a name past the end", [&](auto &bytes) { put(bytes, icons, 0xfffffff0); });
  refused("an empty name", [&](auto &bytes) { put(bytes, icons + 4, 0); });
  refused("names out of order", [&](auto &bytes) {
    // Swap the first two icons' names.
    auto first = get(bytes, icons);
    auto firstLength = get(bytes, icons + 4);
    put(bytes, icons, get(bytes, icons + 40));
    put(bytes, icons + 4, get(bytes, icons + 44));
    put(bytes, icons + 40, first);
    put(bytes, icons + 44, firstLength);
  });
  refused("a zero width", [&](auto &bytes) { put(bytes, icons + 8, 0); });
  refused("layers past the table", [&](auto &bytes) { put(bytes, icons + 28, layerCount + 1); });
  refused("an unknown style", [&](auto &bytes) { bytes[layers] = 7; });
  refused("a role that is not declared", [&](auto &bytes) { put(bytes, layers + 8, 99); });
  refused("a path inside the header", [&](auto &bytes) { put(bytes, layers + 20, 4); });
  refused("a path past the end", [&](auto &bytes) { put(bytes, layers + 20, 0xfffffff0); });

  // And the anchors, which only the Controls set has.
  auto controls = readSet(desktop::icons::controls::kSet);
  auto anchors = get(controls, 40);
  auto refusedControls = [&](const char *what, auto &&change) {
    auto bytes = controls;
    change(bytes);
    check(std::string("refuses ") + what, Icons::copy(bytes) == nullptr);
  };
  check("accepts the Controls set unchanged", Icons::copy(controls) != nullptr);
  refusedControls("an anchor table past the end", [&](auto &bytes) { put(bytes, 36, 1u << 28); });
  refusedControls("an anchor name past the end",
                  [&](auto &bytes) { put(bytes, anchors, 0xfffffff0); });
  refusedControls("a negative anchor width",
                  [&](auto &bytes) { put(bytes, anchors + 16, 0xbf800000); });
  refusedControls("a non-finite anchor", [&](auto &bytes) { put(bytes, anchors + 8, 0x7f800000); });

  auto path = get(good, layers + 20);
  refused("a path that does not begin by moving", [&](auto &bytes) { bytes[path + 8] = 1; });
  refused("an unknown verb", [&](auto &bytes) { bytes[path + 9] = 9; });
  refused("verbs that need more points", [&](auto &bytes) { put(bytes, path + 4, 1); });
  refused("a point that is not finite", [&](auto &bytes) {
    auto verbs = get(bytes, path);
    put(bytes, path + 8 + ((verbs + 3) & ~3u), 0x7f800000);
  });
}
} // namespace

int main() {
  everyInstalledIcon();
  names();
  arrow();
  palettes();
  anchors();
  refusals();

  if (failures) {
    printf("%d icon check(s) failed.\n", failures);
    return 1;
  }

  printf("Icon sets draw what they say.\n");
  return 0;
}
