/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Launch entries an application keeps for itself
 *   Desktop Open Library
 **********************************************************/
#include <base/error.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <exception>
#include <open.rpc.h>
#include <open/entries.h>
#include <utility>

namespace desktop::open {
namespace {

// Calls the Open service with what `ask` builds and sends, answering its status, or why it could
// not be asked.
template <typename Ask> SystemCallError ask(const char *what, Ask &&ask) {
  auto opened = base::openService("open");
  if (!opened.ok()) {
    return opened.status();
  }
  try {
    base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    return ask(broker);
  } catch (const std::exception &thrown) {
    base::logWarning("The entries this application keeps could not be %s: %s.", what,
                     thrown.what());
    return base::errorOf(thrown);
  }
}
} // namespace

SystemCallError keepEntry(const KeptEntry &entry) {
  return ask("kept", [&](rpc::Open::Client &broker) {
    auto request = broker.keepEntryRequest();
    auto kept = request.initEntry();
    kept.setId(entry.id.c_str());
    kept.setName(entry.name.c_str());
    auto arguments = kept.initArguments(static_cast<unsigned>(entry.arguments.size()));
    for (unsigned index = 0; index < arguments.size(); ++index) {
      arguments.set(index, entry.arguments[index].c_str());
    }
    auto keywords = kept.initKeywords(static_cast<unsigned>(entry.keywords.size()));
    for (unsigned index = 0; index < keywords.size(); ++index) {
      keywords.set(index, entry.keywords[index].c_str());
    }
    auto texts = [](auto list, const std::vector<std::string> &from) {
      for (unsigned index = 0; index < list.size(); ++index) {
        list.set(index, from[index].c_str());
      }
    };
    texts(kept.initTypes(static_cast<unsigned>(entry.types.size())), entry.types);
    texts(kept.initExtensions(static_cast<unsigned>(entry.extensions.size())), entry.extensions);
    texts(kept.initSchemes(static_cast<unsigned>(entry.schemes.size())), entry.schemes);
    auto icon = kept.initIcon(static_cast<unsigned>(entry.icon.size()));
    for (unsigned index = 0; index < icon.size(); ++index) {
      const auto &picture = entry.icon[index];
      icon[index].setWidth(picture.width);
      icon[index].setHeight(picture.height);
      icon[index].setPixels(kj::arrayPtr(picture.pixels.data(), picture.pixels.size()));
    }
    return request.send().wait().status();
  });
}

SystemCallError forgetEntry(std::string_view id) {
  return ask("forgotten", [&](rpc::Open::Client &broker) {
    auto request = broker.forgetEntryRequest();
    request.setId(std::string(id).c_str());
    return request.send().wait().status();
  });
}

SystemCallError keptEntries(std::vector<KeptEntry> &entries) {
  entries.clear();
  return ask("listed", [&](rpc::Open::Client &broker) {
    auto answer = broker.entriesRequest().send().wait();
    if (answer.ok()) {
      for (auto kept : answer.results().getEntries()) {
        auto &entry = entries.emplace_back();
        entry.id = kept.getId().cStr();
        entry.name = kept.getName().cStr();
        for (auto argument : kept.getArguments()) {
          entry.arguments.emplace_back(argument.cStr());
        }
        for (auto keyword : kept.getKeywords()) {
          entry.keywords.emplace_back(keyword.cStr());
        }
        for (auto type : kept.getTypes()) {
          entry.types.emplace_back(type.cStr());
        }
        for (auto scheme : kept.getSchemes()) {
          entry.schemes.emplace_back(scheme.cStr());
        }
      }
    }
    return answer.status();
  });
}
} // namespace desktop::open
