/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Starting media extensions for Previewer
 *   Desktop Services
 **********************************************************/
#include <algorithm>
#include <applications/catalog.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <loader.rpc.h>
#include <map>
#include <media.rpc.h>
#include <media/extension.h>
#include <media/streams.h>
#include <memory>
#include <optional>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/store.h>
#include <settings/watcher.h>
#include <string>
#include <vector>

// The Media service: Previewer asks it for the media extension that reads a container or decodes
// a codec the system does not, and it starts that extension's program for the connection asking,
// restricted to nothing but the channel it serves, and ends it when the connection closes. Which
// extensions there are is the application catalog's, read again at each ask, and which are turned
// off is system.media's. See services/media.md.
namespace desktop::media::service {
namespace {

// The most memory an extension may take, as Previewer may (kPreviewerMemory): a file can be made to
// need far more than it is long.
constexpr uint64_t kExtensionMemory = 1ull << 30;

// What is installed and turned on.
class Installed {
public:
  explicit Installed(base::Executor &executor) {
    settings::Diagnostic error;
    settings_ = settings::domain::open({}, "system.media", error);
    if (!settings_ || !error.message.empty()) {
      base::logWarning("The media extensions' settings could not be read: %s.",
                       error.format().c_str());
    }
    if (settings_) {
      watcher_ = std::make_unique<settings::Watcher>(
          executor, *settings_, settings::Roots{}, "system.media",
          [](const settings::Diagnostic &failure) {
            base::logWarning("The media extensions' settings were not applied: %s.",
                             failure.format().c_str());
          });
    }
  }

  // The first extension, in order of path, that is turned on and claims `name`: a container type
  // it reads, or a codec it decodes.
  std::optional<applications::Extension> choose(bool reading, std::string_view name) {
    catalog_.read();
    for (const auto &extension : catalog_.extensions()) {
      const auto &claims = reading ? extension.reads : extension.decodes;
      if (std::ranges::find(claims, name) != claims.end() && !disabled(extension.path)) {
        return extension;
      }
    }
    return std::nullopt;
  }

private:
  bool disabled(const std::string &path) const {
    const auto *off = settings_ ? settings_->get("disabled") : nullptr;
    if (!off || !off->isArray()) {
      return false;
    }
    return std::ranges::any_of(off->asArray(), [&](const settings::Value &each) {
      return each.isString() && each.asString() == path;
    });
  }

  applications::Catalog catalog_;
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> watcher_;
};

class Media;

// One connection, as one Previewer has: the extensions started for it, each once, by program path.
class Asker : public rpc::MediaExtensions::Service {
public:
  explicit Asker(Media &media) : media_(media) {}
  ~Asker() override { end(); }

  base::rpc::Handled reader(ReaderContext context) override;
  base::rpc::Handled decoder(DecoderContext context) override;

  // Ends every extension started for it.
  void end() {
    for (auto &[path, process] : started_) {
      try {
        if (process.valid()) {
          process.terminate(1);
        }
      } catch (const std::exception &) {
      }
    }
    started_.clear();
  }

  std::unique_ptr<rpc::MediaExtensions::Server> server;

private:
  struct Given {
    std::string program;
    std::optional<base::Channel> channel;
  };

  // The extension claiming `name`, started for this connection if it was not already.
  base::Async<Given> give(bool reading, std::string name);

  Media &media_;
  std::map<std::string, base::Process> started_;
};

class Media {
public:
  explicit Media(base::Executor &executor) : executor_(executor), installed_(executor) {}

  base::Executor &executor() { return executor_; }
  Installed &installed() { return installed_; }

  // Starts `extension`'s program restricted to the channel it is given, answering the channel's
  // other end and the process; nothing where it could not be started.
  base::Async<std::optional<std::pair<base::Channel, base::Process>>>
  start(const applications::Extension &extension) {
    if (!loader_) {
      auto opened = co_await base::openService(executor_, "loader");
      if (!opened.ok()) {
        base::logWarning("The Loader could not be reached (%ld).",
                         static_cast<long>(opened.status()));
        co_return std::nullopt;
      }
      loader_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                    rpc::Loader::kInterfaceId);
      loader_->start();
    }
    base::ChannelPair pair;
    try {
      pair = base::Channel::create();
    } catch (const std::exception &) {
      co_return std::nullopt;
    }
    rpc::Loader::Client loader(*loader_);
    auto launch = loader.launchRequest();
    launch.setName(extension.path.c_str());
    launch.initArguments(1).set(0, extension.program.c_str());
    // Nothing: no files, not the log, no services at all, only the channel.
    auto restriction = launch.initRestriction();
    restriction.initUses(0);
    restriction.setView(true);
    restriction.initFiles(0);
    restriction.setMemory(kExtensionMemory);
    launch.initHandleIds(1).set(0, extension::kExtensionStartupHandle);
    launch.handles.handles.emplace_back(
        base::OwnedHandle(Handle(static_cast<uint64_t>(pair.second.release()))));
    auto launched = co_await launch.send();
    if (!launched.ok()) {
      base::logWarning("The media extension %s could not be started (%ld).", extension.path.c_str(),
                       static_cast<long>(launched.status()));
      // A Loader that went away is reached again next time.
      if (loader_->finished()) {
        loader_.reset();
      }
      co_return std::nullopt;
    }
    co_return std::make_pair(std::move(pair.first), launched.handles.process.take());
  }

  // Serves a new connection, and lets go of those that have ended.
  void connect(base::Channel channel) {
    std::erase_if(askers_, [](const std::unique_ptr<Asker> &asker) {
      return asker->server->finished() && asker->server->idle();
    });
    auto asker = std::make_unique<Asker>(*this);
    asker->server =
        std::make_unique<rpc::MediaExtensions::Server>(executor_, std::move(channel), *asker);
    // Previewer closing the connection, as it does as it ends, ends what was started for it.
    asker->server->onEnded([](void *state) { static_cast<Asker *>(state)->end(); }, asker.get());
    asker->server->start();
    askers_.push_back(std::move(asker));
  }

private:
  base::Executor &executor_;
  Installed installed_;
  std::unique_ptr<base::rpc::Client> loader_;
  std::vector<std::unique_ptr<Asker>> askers_;
};

base::Async<Asker::Given> Asker::give(bool reading, std::string name) {
  Given given;
  auto chosen = media_.installed().choose(reading, name);
  if (!chosen) {
    co_return given;
  }
  if (started_.contains(chosen->path)) {
    given.program = chosen->path;
    co_return given;
  }
  auto started = co_await media_.start(*chosen);
  if (!started) {
    co_return given;
  }
  given.program = chosen->path;
  // Another ask for it while it started gave it already.
  if (started_.contains(chosen->path)) {
    try {
      started->second.terminate(1);
    } catch (const std::exception &) {
    }
    co_return given;
  }
  given.channel = std::move(started->first);
  started_[chosen->path] = std::move(started->second);
  co_return given;
}

base::rpc::Handled Asker::reader(ReaderContext context) {
  auto type = context.params().getType();
  auto given = co_await give(true, std::string(type.cStr(), type.size()));
  context.results().setProgram(given.program.c_str());
  if (given.channel) {
    context.handles.extension = std::move(*given.channel);
  }
  context.reply();
}

base::rpc::Handled Asker::decoder(DecoderContext context) {
  auto codec = context.params().getCodec();
  auto given = co_await give(false, std::string(codec.cStr(), codec.size()));
  context.results().setProgram(given.program.c_str());
  if (given.channel) {
    context.handles.extension = std::move(*given.channel);
  }
  context.reply();
}

class Provider : public rpc::Provider::Service {
public:
  explicit Provider(Media &media) : media_(media) {}

  base::rpc::Handled connect(ConnectContext context) override {
    media_.connect(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

private:
  Media &media_;
};
} // namespace
} // namespace desktop::media::service

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();
  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }
  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }
  try {
    desktop::media::service::Media media(executor);
    desktop::media::service::Provider provided(media);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The Media service stopped: %s.", thrown.what());
    return 1;
  }
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
