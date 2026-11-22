/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The bar's meters
 *   Desktop Test Suite
 **********************************************************/
#include <baritem.capnp.h>
#include <baritem.rpc.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/stats.h>
#include <memory>
#include <settings/registry.h>
#include <string>
#include <vector>

// The bar's meters (services/meters.md), as the Shell sees them: each absent until system.meters
// shows it, the processors' then a graph whose readings arrive at the interval set, the GPU's
// absent unless a GPU's driver reports its use, and Hide from the Bar turning the setting off
// again.
namespace desktop {
int useMeters();

namespace {

int report(const char *what) {
  base::logError("Meters: %s.", what);
  return 1;
}

// The settings the test changes, put back to their defaults, which hide every meter.
bool resetMeters() {
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.meters", error);
  if (!store) {
    return false;
  }
  for (const char *key : {"processor", "memory", "gpu", "interval"}) {
    store->reset(key, error);
  }
  return store->save(error);
}

bool setMeters(bool processor, bool gpu) {
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.meters", error);
  return store && store->set("processor", settings::Value(processor), error) &&
         store->set("gpu", settings::Value(gpu), error) &&
         store->set("interval", settings::Value(1.0), error) && store->save(error);
}

// One meter's item, as a blocking client following its state.
struct Followed {
  explicit Followed(base::Channel channel)
      : transport(std::move(channel), rpc::BarItem::kInterfaceId), item(transport) {}

  // The state after `since`, waiting for a change when it is the generation last answered.
  bool next() {
    auto request = item.stateRequest();
    request.setSince(generation);
    auto answer = request.send().wait();
    if (!answer.ok()) {
      return false;
    }
    generation = answer.results().getGeneration();
    auto state = answer.results().getState();
    auto icon = state.getIcon();
    shown = state.getShown();
    picture = icon.getPicture();
    graphed = icon.getGraphed();
    readings = icon.getHistory().size();
    return true;
  }

  base::rpc::Client transport;
  rpc::BarItem::Client item;
  uint64_t generation = 0;
  bool shown = false;
  ::BarItem::Picture picture = ::BarItem::Picture::NONE;
  bool graphed = false;
  size_t readings = 0;
};

std::unique_ptr<Followed> follow(const char *service) {
  auto opened = base::openService(service);
  if (!opened.ok()) {
    return nullptr;
  }
  auto followed = std::make_unique<Followed>(opened.handles.service.take());
  return followed->next() ? std::move(followed) : nullptr;
}
} // namespace

int useMeters() {
  // A run that stopped part way leaves its settings on the user volume.
  if (!resetMeters()) {
    return report("system.meters could not be written");
  }
  auto processor = follow("bar.processor");
  auto gpu = follow("bar.gpu");
  if (!processor || !gpu) {
    return report("the meters could not be opened");
  }
  int failures = 0;
  if (processor->shown || gpu->shown) {
    failures += report("a meter was shown before system.meters chose it");
  }

  if (!setMeters(true, true)) {
    return failures + report("system.meters could not be written");
  }
  // Shown at once with its graph's room, and then each reading changes it.
  for (int changes = 0; changes < 10 && processor->readings < 2; ++changes) {
    if (!processor->next()) {
      failures += report("the processors' meter stopped answering");
      break;
    }
  }
  if (!processor->shown || processor->picture != ::BarItem::Picture::PROCESSOR ||
      !processor->graphed || processor->readings < 2) {
    failures += report("the processors' meter did not show a graph of its readings");
  }

  // The GPU's is shown only where a GPU's driver reports its use, as none does under QEMU.
  std::vector<stats::Gpu> gpus;
  stats::readGpus(gpus);
  auto reporting = false;
  for (const auto &each : gpus) {
    reporting = reporting || each.reports;
  }
  for (int changes = 0; changes < 10 && reporting && !gpu->shown; ++changes) {
    gpu->next();
  }
  if (gpu->shown != reporting) {
    failures += report(reporting ? "the GPU's meter was not shown"
                                 : "the GPU's meter was shown with no GPU reporting its use");
  }

  // Hide from the Bar turns its setting off, which hides it.
  auto hide = processor->item.activateRequest();
  hide.setEntry("hide");
  if (!hide.send().wait().ok()) {
    failures += report("Hide from the Bar was refused");
  }
  for (int changes = 0; changes < 10 && processor->shown; ++changes) {
    if (!processor->next()) {
      break;
    }
  }
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.meters", error);
  const auto *saved = store ? store->get("processor") : nullptr;
  if (processor->shown || !saved || !saved->isBoolean() || saved->asBoolean()) {
    failures += report("Hide from the Bar did not hide the meter and turn its setting off");
  }

  if (!resetMeters()) {
    failures += report("system.meters could not be put back");
  }
  return failures;
}
} // namespace desktop
