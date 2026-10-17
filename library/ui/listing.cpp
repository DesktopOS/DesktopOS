#include <algorithm>
#include <base/log.h>
#include <base/rpc/client.h>
#include <base/vfs.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <keyboard.capnp.h>
#include <memory>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <ui/files/listing.h>
#include <ui/host.h>
#include <utility>

// Listing folders for a Browser, the system.files settings, and a browser's keys. Kept apart from
// files.cpp because these use the system's services, which the build machine's tests do not have.
namespace desktop::ui::files {
namespace {
constexpr const char *kDomain = "system.files";
constexpr const char *kShowHidden = "showHidden";

base::Async<bool> listInto(base::Executor &executor, Browser *browser, std::weak_ptr<bool> owner,
                           std::string path, uint64_t request) {
  auto listing = co_await list(executor, path);
  if (auto alive = owner.lock(); alive && *alive) {
    browser->listed(request, std::move(listing));
  }
  co_return true;
}
} // namespace

base::Async<Listing> list(base::Executor &executor, std::string path) {
  Listing result;
  base::Channel rootChannel;
  uint64_t device = 0;
  if (vfs::openRoot(rootChannel, device) != SystemCallError::kSuccess) {
    co_return result;
  }
  base::rpc::Client rootTransport(executor, std::move(rootChannel), rpc::Directory::kInterfaceId);
  rpc::Directory::Client root(rootTransport);
  rootTransport.start();

  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Directory::Client> opened;
  auto *directory = &root;
  if (path != "/") {
    auto walked = co_await vfs::openPath(executor, root, path, device);
    if (!walked.ok()) {
      result.status = walked.status == SystemCallError::kNotFound ? Listing::Status::NotFound
                                                                  : Listing::Status::Failed;
      rootTransport.close();
      co_return result;
    }
    if (!walked.directory.valid()) {
      result.status = Listing::Status::File;
      rootTransport.close();
      co_return result;
    }
    transport = std::make_unique<base::rpc::Client>(executor, std::move(walked.directory),
                                                    rpc::Directory::kInterfaceId);
    opened = std::make_unique<rpc::Directory::Client>(*transport);
    transport->start();
    directory = opened.get();
  }

  // Links are followed afterwards, so the batches are read without a walk between them.
  std::vector<size_t> links;
  result.status = Listing::Status::Listed;
  for (uint32_t cursor = 0;;) {
    auto request = directory->listRequest();
    request.setCursor(cursor);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      result.status = Listing::Status::Failed;
      break;
    }
    for (auto entry : answer.results().getEntries()) {
      if (entry.getKind() == ::Kind::SYMLINK) {
        links.push_back(result.entries.size());
      }
      result.entries.push_back({entry.getName().cStr(), entry.getKind() == ::Kind::DIRECTORY,
                                entry.getSize(), entry.getModified()});
    }
    cursor = answer.results().getNext();
    if (!answer.results().getMore()) {
      break;
    }
  }
  for (auto index : links) {
    auto &entry = result.entries[index];
    auto target = co_await vfs::openPath(executor, root, join(path, entry.name), device);
    entry.folder = target.ok() && target.directory.valid();
  }
  if (transport) {
    transport->close();
  }
  rootTransport.close();
  co_return result;
}

void load(base::Executor &executor, WindowHost &host, Browser &browser, const Lifetime &owner,
          std::string path, uint64_t request) {
  host.perform([&executor, browser = &browser, token = owner.token(), path = std::move(path),
                request] { return listInto(executor, browser, token, path, request); });
}

FileSettings::FileSettings() {
  settings::Diagnostic error;
  store_ = settings::domain::open({}, kDomain, error);
  if (!store_) {
    base::logError("Could not read the %s settings (%s); showing hidden files.", kDomain,
                   error.format().c_str());
  } else if (!error.message.empty()) {
    base::logError("The %s settings were not usable (%s); using their defaults.", kDomain,
                   error.format().c_str());
  }
}

FileSettings::~FileSettings() = default;

bool FileSettings::showHidden() const {
  const auto *value = store_ ? store_->get(kShowHidden) : nullptr;
  return !value || !value->isBoolean() || value->asBoolean();
}

bool FileSettings::setShowHidden(bool shown) {
  settings::Diagnostic error;
  if (!store_ || !store_->set(kShowHidden, settings::Value(shown), error) || !store_->save(error)) {
    base::logError("Could not save %s.%s: %s", kDomain, kShowHidden, error.format().c_str());
    return false;
  }
  return true;
}

void FileSettings::follow(base::Executor &executor, std::function<void()> changed) {
  if (!store_) {
    return;
  }
  store_->subscribe("", [changed = std::move(changed)](std::string_view, const settings::Value *,
                                                       const settings::Value *) { changed(); });
  watcher_ = std::make_unique<settings::Watcher>(
      executor, *store_, settings::Roots{}, kDomain, [](const settings::Diagnostic &error) {
        base::logError("The %s settings were not applied: %s.", kDomain, error.format().c_str());
      });
}

bool Shortcuts::accept(Browser &browser, Tree &tree, const window::Event &event) {
  if (event.kind == window::Input::kReset || event.kind == window::Input::kUnfocused) {
    leftAlt_ = rightAlt_ = false;
    return false;
  }
  if (event.kind != window::Input::kKey) {
    return false;
  }
  bool press = event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE);
  auto key = static_cast<::Key>(event.key);
  if (key == ::Key::LEFT_ALT) {
    leftAlt_ = press;
    return false;
  }
  if (key == ::Key::RIGHT_ALT) {
    rightAlt_ = press;
    return false;
  }
  if (!press || !tree.active()) {
    return false;
  }
  bool alt = leftAlt_ || rightAlt_;
  if (alt && key == ::Key::LEFT) {
    browser.back();
  } else if (alt && key == ::Key::RIGHT) {
    browser.forward();
  } else if ((alt && key == ::Key::UP) || (!alt && key == ::Key::BACKSPACE && !tree.textTarget())) {
    browser.up();
  } else if (!alt && key == ::Key::F5) {
    browser.refresh();
  } else {
    return false;
  }
  return true;
}

void FolderWatch::follow(Browser &browser, const std::string &folder) {
  // The watch calls back once as it starts, which lists the folder a second time: harmless, and
  // what keeps a change made between the listing and the start of the watch from being missed.
  watch_.reset();
  watch_ = std::make_unique<vfs::PathWatch>(
      executor_, folder, [&browser, folder] { browser.refresh(folder); }, kSettle,
      vfs::PathWatch::Scope::kContents);
}

void FolderWatch::outline(Browser &browser) {
  auto folders = browser.opened();
  std::erase_if(opened_, [&](const auto &watched) {
    return std::find(folders.begin(), folders.end(), watched.first) == folders.end();
  });
  for (auto &folder : folders) {
    if (!opened_.contains(folder)) {
      opened_[folder] = std::make_unique<vfs::PathWatch>(
          executor_, folder, [&browser, folder] { browser.refresh(folder); }, kSettle,
          vfs::PathWatch::Scope::kContents);
    }
  }
}

SystemFileDialog::SystemFileDialog(base::Executor &executor, WindowHost &host, std::string home)
    : FileDialog(
          [this, &executor, &host](std::string path, uint64_t request) {
            files::load(executor, host, browser(), lifetime_, std::move(path), request);
          },
          std::move(home)),
      folders_(executor) {
  folderShown = [this](const std::string &folder) { folders_.follow(browser(), folder); };
  closed = [this] { folders_.stop(); };
  showHidden(settings_.showHidden());
  settings_.follow(executor, [this, &host] {
    showHidden(settings_.showHidden());
    host.invalidate();
  });
  intercept = [this, &host](const window::Event &event) {
    auto *shown = host.popup(kPopup);
    return shown && shortcuts_.accept(browser(), shown->tree(), event);
  };
}
} // namespace desktop::ui::files
