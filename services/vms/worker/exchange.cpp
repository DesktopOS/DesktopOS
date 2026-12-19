/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Links and files between Linux's programs and the host's
 *   Desktop VM Manager
 **********************************************************/
#include "exchange.h"
#include "links.h"
#include <algorithm>
#include <base/log.h>
#include <base/registry.h>
#include <ctype.h>
#include <filesystem/view.h>
#include <sys/stat.h>
#include <unistd.h>

namespace desktop::vms::worker {
namespace {
namespace view = filesystem::view;

// The most files and folders a person may give Linux while it runs, beyond its folders.
constexpr size_t kMostGiven = 256;
} // namespace

void Exchange::setFolders(Folders folders) {
  folders_ = std::move(folders);
  auto all = folders_;
  all.insert(all.end(), given_.begin(), given_.end());
  share_(std::move(all));
}

bool Exchange::shared(std::string_view path, bool write) const {
  auto holds = [&](const virtio::SharedFolder &folder) {
    return (folder.write || !write) && view::holds(folder.path, path);
  };
  return std::ranges::any_of(folders_, holds) || std::ranges::any_of(given_, holds);
}

base::Async<std::unique_ptr<base::rpc::Client>> Exchange::connect() {
  auto opened = co_await base::openService(executor_, "open");
  if (!opened.ok()) {
    base::logWarning("Linux's programs open nothing on the host, as the Open service is "
                     "unavailable (%d).",
                     static_cast<int>(opened.status()));
    co_return nullptr;
  }
  auto transport = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                       rpc::Open::kInterfaceId);
  transport->start();
  co_return transport;
}

base::Async<bool> Exchange::open(std::string link) {
  if (hosts_ && !linksTo(link, *hosts_)) {
    base::logInfo("Linux may not reach the internet to open %s.", link.c_str());
    co_return false;
  }
  auto path = link.starts_with('/') ? std::optional(link) : pathOf(link);
  if (path) {
    link = places.toHost(*path);
    if (link.empty()) {
      base::logInfo("The host does not have Linux's %s to open.", path->c_str());
      co_return false;
    }
  }
  auto transport = co_await connect();
  if (!transport) {
    co_return false;
  }
  rpc::Open::Client service(*transport);
  auto status = SystemCallError::kSuccess;
  if (path) {
    auto request = service.filesRequest();
    auto file = request.initFiles(1)[0];
    file.setPath(link.c_str());
    file.setWrite(true);
    status = (co_await request.send()).status();
  } else {
    auto request = service.urlRequest();
    request.setUrl(link.c_str());
    status = (co_await request.send()).status();
  }
  transport->stop();
  if ((status != SystemCallError::kSuccess) && (status != SystemCallError::kCanceled)) {
    base::logInfo("Nothing on the host opens %s for Linux (%d).", link.c_str(),
                  static_cast<int>(status));
  }
  // A person who chose not to has been asked, and is not to be asked again by another program.
  co_return (status == SystemCallError::kSuccess) || (status == SystemCallError::kCanceled);
}

// The extensions, without their dots, of the files `patterns` names; none where some of it the host
// has no extension for.
std::vector<std::string> Exchange::suffixes(const std::vector<std::string> &patterns) {
  if (!types_) {
    types_.emplace();
    if (std::string error; !types_->read(applications::kTypesPath, error)) {
      base::logWarning("The file types could not be read: %s.", error.c_str());
    }
  }
  std::vector<std::string> found;
  auto add = [&](std::string_view suffix) {
    std::string lower(suffix);
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return tolower(c); });
    if (!lower.empty() && !std::ranges::contains(found, lower)) {
      found.push_back(std::move(lower));
    }
  };
  for (const auto &pattern : patterns) {
    if (pattern.starts_with('.')) {
      add(std::string_view(pattern).substr(1));
      continue;
    }
    auto family = pattern.ends_with("/*") ? pattern.substr(0, pattern.size() - 1) : std::string();
    auto before = found.size();
    for (const auto &type : types_->types()) {
      if (family.empty() ? types_->conforms(type.name, pattern) : type.name.starts_with(family)) {
        std::ranges::for_each(type.extensions, add);
      }
    }
    if (found.size() == before) {
      return {};
    }
  }
  return found;
}

base::Async<std::string> Exchange::choose(std::shared_ptr<Choosing> choosing, base::Channel dialog,
                                          Question question) {
  auto connected = co_await connect();
  if (!connected || choosing->ended_) {
    co_return std::string();
  }
  choosing->transport_ = std::move(connected);
  rpc::Open::Client service(*choosing->transport_);
  auto request = service.chooseRequest();
  request.handles.dialog = std::move(dialog);
  request.setMode(question.mode);
  request.setTitle(question.title.c_str());
  request.setPath(places.toHost(question.folder).c_str());
  request.setName(question.name.c_str());
  auto folder = question.mode == ::DialogMode::FOLDER;
  request.setWrite(folder);
  std::vector<std::pair<std::string, std::vector<std::string>>> kinds;
  for (const auto &[name, patterns] : question.kinds) {
    if (auto found = suffixes(patterns); !found.empty()) {
      kinds.emplace_back(name, std::move(found));
    }
  }
  auto filters = request.initFilters(static_cast<unsigned>(kinds.size()));
  for (unsigned index = 0; index < filters.size(); ++index) {
    filters[index].setName(kinds[index].first.c_str());
    auto extensions =
        filters[index].initExtensions(static_cast<unsigned>(kinds[index].second.size()));
    for (unsigned each = 0; each < extensions.size(); ++each) {
      extensions.set(each, kinds[index].second[each].c_str());
    }
  }
  auto answer = co_await request.send();
  if (!answer.ok()) {
    if ((answer.status() != SystemCallError::kCanceled) && !choosing->ended_) {
      base::logWarning("A program in Linux was shown no file dialog (%d).",
                       static_cast<int>(answer.status()));
    }
    co_return std::string();
  }
  std::string path = answer.results().getPath().cStr();
  add(path, folder || (question.mode == ::DialogMode::SAVE), !folder);
  co_return places.toLinux(path);
}

void Exchange::give(const std::vector<std::string> &paths) {
  for (const auto &path : paths) {
    // Linux's own are not looked at, as this program answers for them.
    struct stat status = {};
    if (!view::checkPath(path) || places.inHome(path) || (stat(path.c_str(), &status) != 0)) {
      continue;
    }
    add(path, access(path.c_str(), W_OK) == 0, !S_ISDIR(status.st_mode));
  }
}

void Exchange::add(std::string path, bool write, bool file) {
  path = direct(path);
  if (places.inHome(path) || shared(path, write)) {
    return;
  }
  std::erase_if(given_, [&](const auto &each) { return view::same(each.path, path); });
  if (given_.size() >= kMostGiven) {
    given_.erase(given_.begin());
  }
  given_.push_back({std::move(path), write, file});
  setFolders(folders_);
}

} // namespace desktop::vms::worker
