/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Journal
 *   Desktop Core Program
 **********************************************************/
#include <base/async.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/debug.h>
#include <base/timer.h>
#include <cerrno>
#include <exception>
#include <fcntl.h>
#include <journal.capnp.h>
#include <journal.rpc.h>
#include <limits.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stdio.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

// Keeps what the system logged.
//
// The kernel keeps a copy of everything written to its debug port: its own diagnostics, every line
// the Logger kept, and what programs wrote there directly because they could not reach the Logger.
// This copies that text to a file on the home volume, which outlives the boot and, on a machine
// whose debug port goes nowhere, is the only record of it. See services/output.md.
//
// A service of its own rather than a Logger target. The Logger starts before any volume exists and
// must never wait, since every program's first line waits for it; this waits on a file system, and
// reads the kernel's copy rather than the Logger's lines, which would miss the rest.
namespace desktop::journal {
namespace {

// How often new text is stored when nobody asks. A hang loses at most this much, less whatever a
// program stored with logSync before the step that hung.
constexpr uint64_t kIntervalMicroseconds = 1000 * 1000;

// Read from the kernel this much at a time.
constexpr size_t kChunk = 64 * 1024;

// The most kept per boot. Enough for a boot at log=debug; a program logging in a loop would
// otherwise fill the volume.
constexpr uint64_t kFileLimit = 16ull << 20;

// Beside the home directory, on the same volume: this boot's log, and the one before it.
constexpr const char *kDirectory = "Logs";
constexpr const char *kCurrent = "System.log";
constexpr const char *kPrevious = "Previous.log";

class Store {
public:
  // Chooses the file, moving the previous boot's aside. Leaves nothing open, and every drain then
  // does nothing but advance, when there is no home volume.
  void open() {
    char target[PATH_MAX];
    auto length = readlink("/Home", target, sizeof(target) - 1);
    if (length <= 0) {
      base::logInfo("There is no /Home, so the log is not kept.");
      return;
    }

    std::string home(target, static_cast<size_t>(length));
    auto slash = home.rfind('/');
    if ((slash == std::string::npos) || !slash) {
      base::logWarning("/Home names %s, which has no volume above it; the log is not kept.",
                       home.c_str());
      return;
    }

    auto directory = home.substr(0, slash) + "/" + kDirectory;
    if ((mkdir(directory.c_str(), 0755) != 0) && (errno != EEXIST)) {
      base::logWarning("Could not create %s (%d); the log is not kept.", directory.c_str(), errno);
      return;
    }

    path_ = directory + "/" + kCurrent;
    auto previous = directory + "/" + kPrevious;
    if ((rename(path_.c_str(), previous.c_str()) != 0) && (errno != ENOENT)) {
      base::logWarning("Could not move the last boot's log to %s (%d).", previous.c_str(), errno);
    }

    file_ = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (file_ < 0) {
      base::logWarning("Could not open %s (%d); the log is not kept.", path_.c_str(), errno);
      return;
    }

    base::logInfo("Keeping the log in %s.", path_.c_str());
  }

  // Copies what the kernel has kept since the last call, and makes it durable.
  void drain() {
    if (failed_) {
      return;
    }

    std::vector<char> buffer(kChunk);
    bool wrote = false;

    for (;;) {
      uint64_t start = 0;
      size_t copied = 0;
      auto error = base::debugLogRead(base::systemHandle(), position_, buffer.data(), buffer.size(),
                                      &start, &copied);
      if (error != SystemCallError::kSuccess) {
        // The manifest grants the right, so this means a broken install. Said once.
        base::logError("Reading the kernel's log failed with %ld; nothing more is kept.",
                       static_cast<long>(error));
        failed_ = true;
        break;
      }

      if (start > position_) {
        char note[96];
        auto size = snprintf(note, sizeof(note),
                             "\n[Journal: %llu bytes were overwritten before they were kept.]\n",
                             static_cast<unsigned long long>(start - position_));
        wrote |= append(note, static_cast<size_t>(size));
      }

      position_ = start + copied;
      if (!copied) {
        break;
      }

      wrote |= append(buffer.data(), copied);
    }

    if (wrote && (file_ >= 0) && (fsync(file_) != 0)) {
      base::logWarning("Storing %s failed (%d).", path_.c_str(), errno);
    }
  }

private:
  // Writes to the file if there is one and it is under the limit. Returns whether anything was
  // written.
  bool append(const char *text, size_t length) {
    if ((file_ < 0) || full_) {
      return false;
    }

    if (written_ + length > kFileLimit) {
      static constexpr char kFull[] = "\n[Journal: the log reached its limit; nothing more is kept "
                                      "this boot.]\n";
      full_ = true;
      text = kFull;
      length = sizeof(kFull) - 1;
    }

    size_t done = 0;
    while (done < length) {
      auto count = write(file_, text + done, length - done);
      if (count <= 0) {
        base::logWarning("Writing %s failed (%d); nothing more is kept.", path_.c_str(), errno);
        ::close(file_);
        file_ = -1;
        return done != 0;
      }
      done += static_cast<size_t>(count);
    }

    written_ += done;
    return true;
  }

  std::string path_;
  int file_ = -1;
  uint64_t position_ = 0;
  uint64_t written_ = 0;
  bool full_ = false;
  bool failed_ = false;
};

class JournalImplementation : public rpc::Journal::Service {
public:
  JournalImplementation(base::Executor &executor, Store &store)
      : executor_(executor), store_(store) {}

  base::rpc::Handled sync(SyncContext context) override {
    store_.drain();
    context.reply();
    co_return;
  }

  base::Task tick() {
    auto timer = base::Timer::create();
    for (;;) {
      timer.set(kSystemCallTimerRelative, kIntervalMicroseconds, kIntervalMicroseconds / 4);
      if (co_await base::Awaitable(executor_, timer.handle()) != SystemCallError::kSuccess) {
        co_return;
      }

      store_.drain();
    }
  }

private:
  base::Executor &executor_;
  Store &store_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, JournalImplementation &service)
      : executor_(executor), service_(service) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server =
        std::make_unique<rpc::Journal::Server>(executor_, context.paramHandles.client, service_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  JournalImplementation &service_;
  std::vector<std::unique_ptr<rpc::Journal::Server>> callers_;
};
} // namespace
} // namespace desktop::journal

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  try {
    // Before answering, so the Loader, which starts this before the initial program, knows the
    // file is chosen and everything so far is in it once the connection is made.
    desktop::journal::Store store;
    store.open();
    store.drain();

    desktop::journal::JournalImplementation service(executor, store);
    desktop::journal::ProviderImplementation provided(executor, service);
    desktop::rpc::Provider::Server server(executor, provider, provided);
    server.start();
    executor.spawn(service.tick());

    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The journal stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
