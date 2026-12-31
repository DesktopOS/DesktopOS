#include "filetypes.h"
#include <algorithm>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/vfs.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <keyboard.capnp.h>
#include <memory>
#include <open.capnp.h>
#include <open.rpc.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <ui/files/listing.h>
#include <ui/host.h>
#include <utility>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// Listing folders for a Browser, the system.files settings, and a browser's keys. Kept apart from
// files.cpp because these use the system's services, which the build machine's tests do not have.
namespace desktop::ui::files {
namespace {
constexpr const char *kDomain = "system.files";
constexpr const char *kShowHidden = "showHidden";

// How many bytes are free on the volume `device`, or nothing where it cannot be said.
base::Async<std::optional<uint64_t>> freeOn(base::Executor &executor, uint64_t device) {
  std::optional<uint64_t> free;
  auto opened = co_await base::openService(executor, "vfs");
  if (!opened.ok()) {
    co_return free;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Vfs::kInterfaceId);
  rpc::Vfs::Client vfs(transport);
  transport.start();
  auto mounts = co_await vfs.mountsRequest().send();
  std::string target;
  if (mounts.ok()) {
    for (auto mount : mounts.results().getMounts()) {
      if (mount.getDevice() == device && !mount.getReadOnly()) {
        target = mount.getTarget().cStr();
      }
    }
  }
  if (!target.empty()) {
    auto request = vfs.spaceRequest();
    request.setTarget(target.c_str());
    auto space = co_await request.send();
    if (space.ok()) {
      free = space.results().getFreeBlocks() * space.results().getBlockSize();
    }
  }
  transport.stop();
  co_return free;
}

bool alive(const std::weak_ptr<bool> &owner) {
  auto held = owner.lock();
  return held && *held;
}

base::Async<bool> weigh(base::Executor &executor, Browser *browser, std::weak_ptr<bool> owner,
                        std::string path, uint64_t device) {
  auto free = co_await freeOn(executor, device);
  if (free && alive(owner)) {
    browser->room(path, *free);
  }
  co_return free.has_value();
}

// The free space is asked for as work of its own, so the listing is drawn without waiting for it.
base::Async<bool> listInto(base::Executor &executor, WindowHost *host, Browser *browser,
                           std::weak_ptr<bool> owner, std::string path, uint64_t request) {
  auto listing = co_await list(executor, path);
  if (!alive(owner)) {
    co_return true;
  }
  auto device = listing.device;
  browser->listed(request, std::move(listing));
  if (device && browser->folder() == path) {
    host->perform([&executor, browser, owner, path, device] {
      return weigh(executor, browser, owner, path, device);
    });
  }
  co_return true;
}
} // namespace

const applications::Types &fileTypes() {
  static const auto types = [] {
    applications::Types read;
    std::string error;
    if (!read.read(applications::kTypesPath, error)) {
      base::logWarning("The registry of file types could not be read: %s", error.c_str());
    }
    return read;
  }();
  return types;
}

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
      base::logDebug("%s could not be listed: walking to it answered %ld.", path.c_str(),
                     static_cast<long>(walked.status));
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
    result.device = walked.device;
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
      base::logDebug("%s could not be listed: Directory.list from %u answered %ld.", path.c_str(),
                     cursor, static_cast<long>(answer.status()));
      result.status = Listing::Status::Failed;
      break;
    }
    for (auto entry : answer.results().getEntries()) {
      if (entry.getKind() == ::Kind::SYMLINK) {
        links.push_back(result.entries.size());
      }
      result.entries.push_back({entry.getName().cStr(), entry.getKind() == ::Kind::DIRECTORY,
                                entry.getSize(), entry.getModified(), entry.getAllocated()});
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
  const auto &types = fileTypes();
  for (auto &entry : result.entries) {
    entry.type = types.describe(entry.name, entry.folder);
  }
  if (transport) {
    transport->close();
  }
  rootTransport.close();
  co_return result;
}

void load(base::Executor &executor, WindowHost &host, Browser &browser, const Lifetime &owner,
          std::string path, uint64_t request) {
  host.perform([&executor, host = &host, browser = &browser, token = owner.token(),
                path = std::move(path),
                request] { return listInto(executor, host, browser, token, path, request); });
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

std::vector<Command> commands(Browser &browser) {
  auto chord = [](std::string_view text) { return Chord::parse(text).value_or(Chord()); };
  std::vector<Command> commands;
  commands.push_back({.id = "back",
                      .title = "Back",
                      .keywords = {"previous", "history"},
                      .chord = chord("Super+["),
                      .enabled = browser.canBack(),
                      .repeats = true,
                      .run = [&browser] { browser.back(); }});
  commands.push_back({.id = "forward",
                      .title = "Forward",
                      .keywords = {"next", "history"},
                      .chord = chord("Super+]"),
                      .enabled = browser.canForward(),
                      .repeats = true,
                      .run = [&browser] { browser.forward(); }});
  commands.push_back({.id = "up",
                      .title = "Up",
                      .keywords = {"parent", "folder"},
                      .chord = chord("Alt+Up"),
                      .enabled = browser.canUp(),
                      .repeats = true,
                      .run = [&browser] { browser.up(); }});
  commands.push_back({.id = "refresh",
                      .title = "Refresh",
                      .keywords = {"reload", "list again"},
                      .chord = chord("F5"),
                      .run = [&browser] { browser.reload(); }});
  commands.push_back({.id = "search",
                      .title = "Search",
                      .keywords = {"find", "filter", "narrow"},
                      .chord = chord("Super+F"),
                      .enabled = !browser.folder().empty(),
                      .run = [&browser] { browser.narrow(); }});
  commands.push_back({.id = "search-contents",
                      .title = "Search Contents",
                      .keywords = {"find", "text", "inside", "grep"},
                      .enabled = browser.narrowing(),
                      .checked = browser.contents(),
                      .run = [&browser] { browser.contents(!browser.contents()); }});
  auto selected = browser.selectedItems();
  auto found = browser.seeking() && selected.size() == 1 ? selected.front()->path : std::string();
  commands.push_back({.id = "locate",
                      .title = "Show in Folder",
                      .keywords = {"reveal", "location", "enclosing"},
                      .chord = chord(kLocateKeys),
                      .enabled = !found.empty(),
                      .run = [&browser, found] { browser.locate(found); }});
  struct Sort {
    std::string_view column;
    const char *id;
    const char *title;
  };
  static constexpr Sort kSorts[] = {{kName, "sort-name", "Name"},
                                    {kSize, "sort-size", "Size"},
                                    {kType, "sort-type", "Type"},
                                    {kModified, "sort-modified", "Modified"}};
  auto sorting = browser.sorting();
  for (const auto &sort : kSorts) {
    commands.push_back({.id = sort.id,
                        .title = sort.title,
                        .menu = "Sort By",
                        .keywords = {"sort", "order", "arrange"},
                        .checked = sorting.column == sort.column,
                        .radio = true,
                        .run = [&browser, column = sort.column] { browser.sortOn(column); }});
  }
  commands.push_back({.id = "sort-descending",
                      .title = "Descending",
                      .menu = "Sort By",
                      .separated = true,
                      .keywords = {"sort", "order", "reverse"},
                      .checked = sorting.descending,
                      .run = [&browser] { browser.reverse(); }});
  return commands;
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
  if (!press || !tree.active() || leftAlt_ || rightAlt_) {
    return false;
  }
  // Escape is an open menu's first, and the address bar's and a name's being edited.
  bool searching = names(tree.focus(), Browser::kSearch);
  if (key == ::Key::ESCAPE && browser.narrowing() && tree.overlay().empty() &&
      (searching || !tree.textTarget())) {
    tree.act(browser.keyboard(), Act::Focus);
    browser.widen();
    return true;
  }
  if (key == ::Key::DOWN && searching) {
    return tree.act(browser.keyboard(), Act::Focus);
  }
  if (key == ::Key::BACKSPACE && !tree.textTarget()) {
    browser.up();
    return true;
  }
  return false;
}

void FolderWatch::follow(Browser &browser, const std::string &folder) {
  // The watch calls back once as it starts, which lists the folder a second time: harmless, and
  // what keeps a change made between the listing and the start of the watch, such as the folder's
  // removal, from being missed.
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

// One request to the Open service, which outlives the dialog object only as long as its work does.
struct SystemFileDialog::Asking {
  Request request;
  bool canceled = false;
  std::unique_ptr<base::rpc::Client> transport;
};

SystemFileDialog::SystemFileDialog(base::Executor &executor, WindowHost &host)
    : executor_(executor), host_(host) {}

// Closes a dialog still shown without telling the owner, which is being destroyed.
SystemFileDialog::~SystemFileDialog() {
  if (asking_) {
    asking_->request.canceled = nullptr;
  }
  cancel();
}

void SystemFileDialog::show(Request request) {
  cancel();
  shown_ = true;
  asking_ = std::make_shared<Asking>();
  asking_->request = std::move(request);
  host_.perform([this, asking = asking_] { return ask(asking); });
}

void SystemFileDialog::cancel() {
  auto asking = std::exchange(asking_, nullptr);
  if (!asking || !std::exchange(shown_, false)) {
    return;
  }
  // Closing the connection closes the dialog, and ends the call it is waiting on.
  asking->canceled = true;
  if (asking->transport) {
    asking->transport->close();
  }
  if (asking->request.canceled) {
    asking->request.canceled();
  }
}

base::Async<bool> SystemFileDialog::ask(std::shared_ptr<Asking> asking) {
  const auto &request = asking->request;
  auto title = !request.title.empty()                       ? request.title
               : (request.mode == FileDialog::Mode::Save)   ? std::string("Save As")
               : (request.mode == FileDialog::Mode::Folder) ? std::string("Choose Folder")
                                                            : std::string("Open");

  // A dialog of the owner's window, which the Open service draws.
  auto dialog = co_await host_.window().makeDialog(title.c_str());
  auto status = dialog.valid() ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
  if (asking->canceled) {
    co_return true;
  }
  if (dialog.valid()) {
    auto opened = co_await base::openService(executor_, "open");
    status = opened.ok() ? SystemCallError::kSuccess : opened.status();
    if (asking->canceled) {
      co_return true;
    }
    if (opened.ok()) {
      asking->transport = std::make_unique<base::rpc::Client>(
          executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
    }
  }

  Chosen chosen;
  if (asking->transport) {
    rpc::Open::Client broker(*asking->transport);
    asking->transport->start();
    auto call = broker.chooseRequest();
    call.handles.dialog = std::move(dialog);
    call.setMode(request.mode == FileDialog::Mode::Save     ? ::DialogMode::SAVE
                 : request.mode == FileDialog::Mode::Folder ? ::DialogMode::FOLDER
                                                            : ::DialogMode::OPEN);
    call.setWrite(request.write);
    call.setApplication(request.application.c_str());
    call.setTitle(title.c_str());
    call.setPath(request.path.c_str());
    call.setName(request.name.c_str());
    auto filters = call.initFilters(static_cast<unsigned>(request.filters.size()));
    for (unsigned index = 0; index < filters.size(); ++index) {
      filters[index].setName(request.filters[index].name.c_str());
      auto extensions = filters[index].initExtensions(
          static_cast<unsigned>(request.filters[index].extensions.size()));
      for (unsigned at = 0; at < extensions.size(); ++at) {
        extensions.set(at, request.filters[index].extensions[at].c_str());
      }
    }
    auto answer = co_await call.send();
    asking->transport->stop();
    status = answer.status();
    if (answer.ok()) {
      chosen = {answer.results().getPath().cStr()};
    }
  }
  if (asking->canceled) {
    co_return true;
  }

  asking_.reset();
  shown_ = false;
  if (status == SystemCallError::kSuccess) {
    if (asking->request.chosen) {
      asking->request.chosen(std::move(chosen));
    }
    co_return true;
  }
  if ((status == SystemCallError::kAccessDenied) && asking->request.refused) {
    asking->request.refused();
    co_return true;
  }
  if (status != SystemCallError::kCanceled) {
    base::logWarning("A file dialog could not be shown: %ld.", static_cast<long>(status));
    if (asking->request.failed) {
      asking->request.failed(status);
      co_return true;
    }
  }
  if (asking->request.canceled) {
    asking->request.canceled();
  }
  co_return true;
}
} // namespace desktop::ui::files
