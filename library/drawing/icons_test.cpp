/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Icon set tests
 *   Desktop Drawing Library
 **********************************************************/
#include <drawing/icons.h>
#include <drawing/raster.h>
#include <icons/apps.h>
#include <icons/controls.h>
#include <icons/cursors.h>
#include <icons/window.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdio.h>
#include <string>
#include <vector>

// Reads and draws every set the build compiled from icons/. Each set is checked against what the
// running system uses from it, and the reader is checked against deliberately broken bundles.
namespace {

using desktop::drawing::Icon;
using desktop::drawing::Icons;
using desktop::drawing::Palette;
using desktop::drawing::Picture;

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

// An icon drawn at a scale onto a canvas of exactly its size at that scale.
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

// A margin on every side, so ink outside the icon's size is detected rather than clipped.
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

    // Every icon draws at every scale the system uses, draws more ink at larger scales, and stays
    // within its reported size, since callers clip and compute damage from that size.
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

  // The names the Compositor uses, generated beside the bundles.
  check("the arrow is a cursor", cursors->find(desktop::icons::cursors::kArrow).has_value());
  check("close is a window picture", window->find(desktop::icons::window::kClose).has_value());
  check("program is a window picture", window->find(desktop::icons::window::kProgram).has_value());

  check("a name no set holds is not found", !window->find("nothing").has_value());
  check("nor is an empty one", !window->find("").has_value());
  check("nor one from another set", !window->find(desktop::icons::cursors::kArrow).has_value());
  check("names are listed in byte order", window->name(0) < window->name(1));
  check("past the end is no name", window->name(window->count()).empty());

  // The arrow is 13 by 22 units with its tip one unit in from the corner, inside its outline; the
  // pointer's damage is computed from this.
  auto arrow = cursors->find(desktop::icons::cursors::kArrow);
  check("the arrow is 13 wide", arrow->size().width() == 13);
  check("and 22 tall", arrow->size().height() == 22);
  check("with its hotspot at the tip", arrow->hotspot() == SkPoint::Make(1, 1));
}

void arrow() {
  auto cursors = Icons::copy(readSet(desktop::icons::cursors::kSet));
  if (!cursors) {
    return;
  }
  auto icon = *cursors->find(desktop::icons::cursors::kArrow);
  auto drawn = draw(icon, 2.0f);

  // Black inside a white outline one unit wide. Ten units down, the left edge at scale 2 is two
  // white pixels and then black, with nothing left of the outline.
  auto row = kMargin + 20;
  check("the arrow is filled black", drawn.count(0xff000000) > 0);
  check("and outlined in white", drawn.count(0xffffffff) > 0);
  check("its left edge is the outline",
        drawn.at(kMargin, row) == 0xffffffff && drawn.at(kMargin + 1, row) == 0xffffffff);
  check("then the black", drawn.at(kMargin + 2, row) == 0xff000000);
  check("and nothing is left of it", drawn.at(kMargin - 1, row) == kPaper);

  // The silhouette is the outline's outer edge, which a shadow is cast from: it covers the tip and
  // the white, and nothing beyond the icon's size.
  auto silhouette = icon.silhouette();
  check("the silhouette covers the tip", silhouette.contains(1, 1));
  check("and the outline", silhouette.contains(0.5f, 10));
  check("but not past it", !silhouette.contains(-0.5f, 10));
  check("and stays inside the icon", SkRect::MakeSize(icon.size())
                                         .makeOutset(0.01f, 0.01f)
                                         .contains(silhouette.computeTightBounds()));
}

void palettes() {
  auto window = Icons::copy(readSet(desktop::icons::window::kSet));
  if (!window) {
    return;
  }
  auto close = *window->find(desktop::icons::window::kClose);

  // The X uses the text role. Without a palette it is its authored black; with one it takes the
  // palette's color, and a palette setting another role changes nothing.
  auto authored = draw(close, 2.0f);
  auto red = draw(close, 2.0f, Palette().set("text", 0xffff0000));
  auto unrelated = draw(close, 2.0f, Palette().set("accent", 0xffff0000));

  check("the X is authored black", authored.count(0xff000000) > 0);
  check("a palette recolors its role", red.count(0xffff0000) > 0 && red.count(0xff000000) == 0);
  check("the same pixels are ink either way", red.ink() == authored.ink());
  check("another role changes nothing", unrelated.pixels == authored.pixels);

  // Setting a role twice keeps the second.
  auto twice = Palette().set("text", 0xff00ff00).set("text", 0xffff0000);
  check("a role set twice is the last color", twice.find("text") == 0xffff0000u);
  check("an unset role is not found", !twice.find("background").has_value());

  // The program icon's caption is a literal color, which no palette affects.
  auto program = *window->find(desktop::icons::window::kProgram);
  auto plain = draw(program, 1.0f);
  auto themed =
      draw(program, 1.0f, Palette().set("text", 0xff000000).set("background", 0xffffffff));
  check("the program icon's caption is light blue", plain.count(0xffa6caf0) > 0);
  check("a palette of the authored colors changes nothing", plain.pixels == themed.pixels);
}

void anchors() {
  auto controls = Icons::copy(readSet(desktop::icons::controls::kSet));
  if (!controls) {
    check("the Controls set opens", false);
    return;
  }

  // The battery leaves its level to code: a rectangle inside the body, not covered by the body's
  // drawing, since an anchor's shape is not drawn.
  auto battery = *controls->find(desktop::icons::controls::kBattery);
  auto level = battery.anchor(desktop::icons::controls::anchors::kLevel);
  check("the battery declares its level", level.has_value());
  if (level) {
    check("the level is where battery.svg puts it", *level == SkRect::MakeXYWH(1, 1, 24, 14));
    auto drawn = draw(battery, 1.0f);
    auto middle = drawn.at(kMargin + 13, kMargin + 8);
    check("the level's shape is not drawn", middle == 0xffffffff);
  }
  check("an undeclared anchor is not found", !battery.anchor("nothing").has_value());
  check("nor is one on an icon without any",
        !controls->find(desktop::icons::controls::kPower)
             ->anchor(desktop::icons::controls::anchors::kLevel)
             .has_value());
}

// Fitted icons, at the scales a display can have.
void fitting() {
  constexpr float kScales[] = {0.75f, 1, 1.2f, 1.25f, 160 / 120.0f, 1.5f, 1.6f, 200 / 120.0f,
                               1.75f, 2, 2.5f, 3};
  for (auto name :
       {desktop::icons::apps::kSet, desktop::icons::controls::kSet, desktop::icons::window::kSet}) {
    auto set = Icons::copy(readSet(name));
    check(std::string(name) + " opens to be fitted", set != nullptr);
    for (size_t index = 0; set && index < set->count(); ++index) {
      auto icon = *set->find(set->name(index));
      for (auto scale : kScales) {
        auto label = std::string(set->name(index)) + " fitted to " + std::to_string(scale);
        auto size = icon.fitted(scale).size();
        auto width = size.width() * scale, height = size.height() * scale;
        check(label + " is whole pixels", std::abs(width - std::round(width)) < 0.001f &&
                                              std::abs(height - std::round(height)) < 0.001f);
        check(label + " is its own size to a pixel",
              std::abs(width - icon.size().width() * scale) < 1.02f &&
                  std::abs(height - icon.size().height() * scale) < 1.02f);
        auto drawn = draw(icon.fitted(scale), scale);
        check(label + " draws something", drawn.ink() > 0);
      }
    }
  }

  auto controls = Icons::copy(readSet(desktop::icons::controls::kSet));
  auto window = Icons::copy(readSet(desktop::icons::window::kSet));
  if (!controls || !window) {
    return;
  }

  // An icon of right angles covers whole pixels, so there is nothing in it but its own colors.
  auto sharp = [&](const Icons &set, std::string_view name) {
    auto icon = *set.find(name);
    for (auto scale : kScales) {
      auto drawn = draw(icon.fitted(scale), scale);
      auto own = drawn.count(kPaper) + drawn.count(0xff000000) + drawn.count(0xffffffff);
      check(std::string(name) + " is sharp at " + std::to_string(scale),
            own == drawn.pixels.size());
    }
  };
  for (auto name : {desktop::icons::controls::kApplication, desktop::icons::controls::kBattery,
                    desktop::icons::controls::kMemory, desktop::icons::controls::kProcessor,
                    desktop::icons::controls::kLauncher, desktop::icons::controls::kWorkspaces}) {
    sharp(*controls, name);
  }
  sharp(*window, desktop::icons::window::kFloat);

  // Icons drawn over one another can be fitted to one size.
  auto plug = *controls->find(desktop::icons::controls::kPlug);
  check("an icon is fitted to the size it is given",
        plug.fitted(1.25f, SkISize{35, 20}).size() == SkSize{35 / 1.25f, 20 / 1.25f} &&
            plug.fitted(1.25f, SkISize{35, 19}).size() == SkSize{35 / 1.25f, 19 / 1.25f});

  // Lines of one width stay one width, and a symmetric icon symmetric. The memory module's contacts
  // are the last row of it.
  auto memory = *controls->find(desktop::icons::controls::kMemory);
  for (auto scale : kScales) {
    auto drawn = draw(memory.fitted(scale), scale);
    std::vector<uint32_t> last;
    for (uint32_t y = 0; y < drawn.height; ++y) {
      std::vector<uint32_t> row(drawn.pixels.begin() + y * drawn.width,
                                drawn.pixels.begin() + (y + 1) * drawn.width);
      row.resize(kMargin +
                 static_cast<size_t>(std::lround(memory.fitted(scale).size().width() * scale)));
      row.erase(row.begin(), row.begin() + kMargin);
      check("the memory module is symmetric", std::equal(row.begin(), row.end(), row.rbegin()));
      if (std::ranges::count(row, kPaper) != static_cast<ptrdiff_t>(row.size())) {
        last = std::move(row);
      }
    }
    std::vector<int> contacts;
    for (size_t x = 0; x < last.size(); ++x) {
      if (last[x] != kPaper) {
        if (x == 0 || last[x - 1] == kPaper) {
          contacts.push_back(0);
        }
        ++contacts.back();
      }
    }
    check("the memory module has four contacts of one width",
          contacts.size() == 4 && std::ranges::count(contacts, contacts[0]) == 4);
  }

  // The battery's level reaches the outline drawn around it, on whole pixels.
  auto battery = *controls->find(desktop::icons::controls::kBattery);
  for (auto scale : kScales) {
    auto fitted = battery.fitted(scale);
    auto level = *fitted.anchor(desktop::icons::controls::anchors::kLevel);
    auto drawn = draw(fitted, scale);
    auto left = std::lround(level.left() * scale), top = std::lround(level.top() * scale);
    check("a fitted anchor is on whole pixels",
          std::abs(level.left() * scale - static_cast<float>(left)) < 0.001f &&
              std::abs(level.top() * scale - static_cast<float>(top)) < 0.001f);
    auto x = static_cast<uint32_t>(kMargin + left), y = static_cast<uint32_t>(kMargin + top);
    check("the battery's level begins where its outline ends",
          drawn.at(x, y) == 0xffffffff && drawn.at(x - 1, y) == 0xff000000 &&
              drawn.at(x, y - 1) == 0xff000000);
  }

  // Drawn in a cell, an icon looks the same wherever between two pixels the cell begins.
  auto placed = [&](float by) {
    Drawn result{std::vector<uint32_t>(40 * 40, kPaper), 40, 40};
    auto surface = desktop::drawing::wrapRaster({result.pixels.data(), 40, 40, 40 * 4});
    auto &canvas = *surface->getCanvas();
    canvas.translate(by, by);
    canvas.scale(200 / 120.0f, 200 / 120.0f);
    memory.drawIn(canvas, SkRect::MakeXYWH(2, 2, 16, 16));
    return result;
  };
  auto still = placed(0);
  check("an icon in a cell is drawn", still.ink() > 0);
  check("and is on whole pixels", still.pixels == placed(0.1f).pixels &&
                                      still.count(kPaper) + still.count(0xff000000) == 40 * 40);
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
  refused("another version", [&](auto &bytes) { put(bytes, 4, 2); });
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
    put(bytes, icons, get(bytes, icons + 48));
    put(bytes, icons + 4, get(bytes, icons + 52));
    put(bytes, icons + 48, first);
    put(bytes, icons + 52, firstLength);
  });
  refused("a zero width", [&](auto &bytes) { put(bytes, icons + 8, 0); });
  refused("layers past the table", [&](auto &bytes) { put(bytes, icons + 28, layerCount + 1); });
  refused("pictures past the table", [&](auto &bytes) { put(bytes, icons + 44, 1); });
  refused("an unknown style", [&](auto &bytes) { bytes[layers] = 7; });
  refused("a role that is not declared", [&](auto &bytes) { put(bytes, layers + 8, 99); });
  refused("a path inside the header", [&](auto &bytes) { put(bytes, layers + 20, 4); });
  refused("a path past the end", [&](auto &bytes) { put(bytes, layers + 20, 0xfffffff0); });

  // Anchors, which only the Controls set has.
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
// A square picture of one color, premultiplied BGRA.
std::vector<uint8_t> solid(uint32_t side, uint8_t blue, uint8_t green, uint8_t red, uint8_t alpha) {
  std::vector<uint8_t> pixels;
  for (uint32_t index = 0; index < side * side; ++index) {
    pixels.insert(pixels.end(), {blue, green, red, alpha});
  }
  return pixels;
}

// Icons a program gives at run time, as pictures at several sizes, which the system keeps in a set
// of their own.
void pictures() {
  // Red at 16 pixels, green at 32: drawn 16 units square, scale 1 takes the red one and scale 2,
  // or anything between, the green one.
  auto red = solid(16, 0, 0, 255, 255);
  auto green = solid(32, 0, 255, 0, 255);
  desktop::drawing::Picture given[] = {{32, 32, green}, {16, 16, red}};
  auto bytes = Icons::pictured("icon", SkSize::Make(16, 16), given);
  check("a set is made of pictures", !bytes.empty());
  auto set = Icons::copy(bytes);
  check("and opens", set != nullptr);
  if (!set) {
    return;
  }
  check("holding the one icon", set->count() == 1 && set->name(0) == "icon");
  auto icon = set->find("icon");
  check("which is found", icon.has_value());
  if (!icon) {
    return;
  }
  check("at the size it was given", icon->size() == SkSize::Make(16, 16));

  auto small = draw(*icon, 1.0f);
  auto large = draw(*icon, 2.0f);
  auto between = draw(*icon, 1.5f);
  auto middle = [](const Drawn &drawn) { return drawn.at(drawn.width / 2, drawn.height / 2); };
  check("scale 1 draws the narrower picture", middle(small) == 0xffff0000);
  check("scale 2 the wider", middle(large) == 0xff00ff00);
  check("and a scale between them the wider", middle(between) == 0xff00ff00);
  check("covering its size", small.count(0xffff0000) == 16 * 16);
  check("and nothing outside it", !inkOutside(small) && !inkOutside(large));
  check("whatever the palette",
        draw(*icon, 1.0f, Palette().set("text", 0xff0000ff)).pixels == small.pixels);
  check("its silhouette is its size",
        icon->silhouette().computeTightBounds() == SkRect::MakeWH(16, 16));

  // What the writer refuses, and what the reader does when the pixels are changed after.
  auto wrong = solid(16, 0, 0, 255, 255);
  wrong.pop_back();
  auto unpremultiplied = solid(16, 0, 0, 255, 128);
  auto huge = solid(Picture::kMaximumPicture + 1, 0, 0, 0, 0);
  desktop::drawing::Picture truncated[] = {{16, 16, wrong}};
  desktop::drawing::Picture straight[] = {{16, 16, unpremultiplied}};
  desktop::drawing::Picture twice[] = {{16, 16, red}, {16, 16, red}};
  desktop::drawing::Picture oversized[] = {
      {Picture::kMaximumPicture + 1, Picture::kMaximumPicture + 1, huge}};
  check("refuses pixels of the wrong length",
        Icons::pictured("icon", SkSize::Make(16, 16), truncated).empty());
  check("refuses colors above their alpha",
        Icons::pictured("icon", SkSize::Make(16, 16), straight).empty());
  check("refuses two pictures of one width",
        Icons::pictured("icon", SkSize::Make(16, 16), twice).empty());
  check("refuses a picture too large",
        Icons::pictured("icon", SkSize::Make(16, 16), oversized).empty());
  check("refuses no pictures", Icons::pictured("icon", SkSize::Make(16, 16), {}).empty());
  check("refuses no name", Icons::pictured("", SkSize::Make(16, 16), given).empty());

  auto changed = bytes;
  // The narrower picture's first pixel, after the header, the icon and two picture records.
  auto first = 52 + 48 + 2 * 16;
  changed[first + 3] = 1;
  check("refuses a picture changed to be unpremultiplied", Icons::copy(changed) == nullptr);
  changed = bytes;
  std::memcpy(changed.data() + 52 + 48 + 16, changed.data() + 52 + 48, 4);
  check("refuses pictures out of order", Icons::copy(changed) == nullptr);
}
} // namespace

int main() {
  everyInstalledIcon();
  names();
  arrow();
  palettes();
  anchors();
  fitting();
  refusals();
  pictures();

  if (failures) {
    printf("%d icon check(s) failed.\n", failures);
    return 1;
  }

  printf("All icon checks passed.\n");
  return 0;
}
