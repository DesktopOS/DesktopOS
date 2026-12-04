/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The bar's meters
 *   Desktop Meters
 **********************************************************/
#include "item.h"
#include <cmath>
#include <cstdio>
#include <text.h>

namespace desktop::meters {
namespace {

// The last kGraphed of a history's readings.
std::vector<float> graphed(const activity::History &history) {
  const auto &values = history.values();
  auto first = values.size() > kGraphed ? values.end() - kGraphed : values.begin();
  return {first, values.end()};
}

std::string watts(float value) {
  char text[24];
  std::snprintf(text, sizeof(text), "%.1f W", static_cast<double>(value));
  return text;
}

// A ring's name as a menu shows it: "Video decode ring".
std::string capitalized(std::string name) {
  if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') {
    name[0] = static_cast<char>(name[0] - 'a' + 'A');
  }
  return name;
}

// What every meter shows: its picture, a graph of `history`, and a menu of `figures` above Open
// Activity and Hide from the Bar.
bar::State meterState(Meter meter, bar::Picture picture, std::string name, std::string tooltip,
                      const activity::History &history, std::vector<bar::Entry> figures) {
  bar::State state;
  state.shown = true;
  state.name = std::move(name);
  state.icon.picture = picture;
  state.icon.graphed = true;
  state.icon.history = graphed(history);
  state.tooltip = std::move(tooltip);
  state.popup = bar::Popup::Menus;
  bar::Menu menu{keyOf(meter), std::move(figures), 0, 0};
  menu.entries.push_back(bar::Entry::separator("separator"));
  menu.entries.push_back(bar::Entry::action(kOpen, "Open Activity"));
  menu.entries.push_back(bar::Entry::action(kHide, "Hide from the Bar"));
  state.menus.push_back(std::move(menu));
  return state;
}

// A row saying what a figure is, with its value at the right.
bar::Entry figure(std::string identifier, std::string label, std::string value) {
  auto entry = bar::Entry::note(std::move(identifier), std::move(label));
  entry.detail = std::move(value);
  return entry;
}

bar::State processorState(const activity::Model &model) {
  auto count = model.latest().processors.size();
  std::vector<bar::Entry> figures;
  std::string tooltip = "Processors";
  if (model.ready()) {
    tooltip += ": " + wholePercent(model.busy()) + " in use";
    figures.push_back(figure("use", "In use", wholePercent(model.busy())));
  }
  figures.push_back(figure("count", "Processors", std::to_string(count)));
  if (auto package = model.packageWatts()) {
    figures.push_back(figure("package", "Package", watts(*package)));
  }
  return meterState(Meter::Processor, bar::Picture::Processor, "Processor use", tooltip,
                    model.busyHistory(), std::move(figures));
}

bar::State memoryState(const activity::Model &model) {
  const auto &memory = model.latest().memory;
  auto summary = stats::text::summarise(memory);
  auto used = stats::text::formatBytes(summary.usedBytes) + " of " +
              stats::text::formatBytes(summary.totalBytes);
  std::vector<bar::Entry> figures;
  figures.push_back(figure("use", "In use", used));
  figures.push_back(figure("cache", "Cache", stats::text::formatBytes(summary.cachedBytes)));
  figures.push_back(figure("lazy", "Lazily freed", stats::text::formatBytes(summary.lazyBytes)));
  figures.push_back(figure("free", "Free", stats::text::formatBytes(summary.freeBytes)));
  if (summary.compressedBytes) {
    figures.push_back(figure("compressed", "Compressed",
                             stats::text::formatBytes(summary.compressedBytes) + " in " +
                                 stats::text::formatBytes(summary.storeBytes)));
  }
  if (memory.pressure != stats::Pressure::kNormal) {
    figures.push_back(
        figure("pressure", "Pressure",
               memory.pressure == stats::Pressure::kWarning ? "Warning" : "Critical"));
  }
  return meterState(Meter::Memory, bar::Picture::Memory, "Memory use",
                    "Memory: " + used + " in use", model.usedHistory(), std::move(figures));
}

// The first GPU whose driver reports its use, or none.
bar::State gpuState(const activity::Model &model) {
  for (const auto &use : model.gpus()) {
    if (!use.gpu.reports) {
      continue;
    }
    const auto &gpu = use.gpu;
    std::vector<bar::Entry> figures;
    std::string tooltip = "GPU";
    if (use.busy) {
      tooltip += ": " + wholePercent(*use.busy) + " in use";
      figures.push_back(figure("use", "In use", wholePercent(*use.busy)));
    }
    if (gpu.graphicsClock) {
      figures.push_back(
          figure("clock", "Graphics clock", std::to_string(gpu.graphicsClock) + " MHz"));
    }
    for (size_t index = 0; index < use.rings.size(); ++index) {
      const auto &ring = use.rings[index];
      figures.push_back(
          figure("ring-" + std::to_string(index), capitalized(ring.name), wholePercent(ring.busy)));
    }
    return meterState(Meter::Gpu, bar::Picture::Gpu, "GPU use", tooltip, use.history,
                      std::move(figures));
  }
  return {};
}
} // namespace

const char *keyOf(Meter meter) {
  switch (meter) {
  case Meter::Processor:
    return "processor";
  case Meter::Memory:
    return "memory";
  case Meter::Gpu:
    return "gpu";
  }
  return "";
}

std::string serviceOf(Meter meter) { return std::string(bar::kServicePrefix) + keyOf(meter); }

std::string wholePercent(float share) {
  return std::to_string(std::lround(std::max(0.0f, share) * 100)) + "%";
}

bar::State stateOf(Meter meter, bool shown, const activity::Model &model) {
  if (!shown) {
    return {};
  }
  switch (meter) {
  case Meter::Processor:
    return processorState(model);
  case Meter::Memory:
    return memoryState(model);
  case Meter::Gpu:
    return gpuState(model);
  }
  return {};
}
} // namespace desktop::meters
