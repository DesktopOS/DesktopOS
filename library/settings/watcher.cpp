#include <settings/watcher.h>

#include <base/pathwatch.h>
#include <utility>

namespace desktop::settings {
namespace {

// How long a change is left before the file is read, so that one written in several steps is read
// once, after the last. Settings are changed at a person's pace, so a tenth of a second is not
// noticed, and it covers a truncate-and-write from a shell with room to spare.
constexpr uint64_t kSettle = 100000;

} // namespace

struct Watcher::Impl {
  Impl(Store &following, SettingsPaths reading, Failed failing)
      : store(following), paths(std::move(reading)), failed(std::move(failing)) {}

  Store &store;
  SettingsPaths paths;
  Failed failed;

  // Last, so that it is destroyed first and nothing calls back into the members above.
  std::unique_ptr<vfs::PathWatch> watch;
};

Watcher::Watcher(base::Executor &executor, Store &store, const Roots &roots, std::string_view name,
                 Failed failed)
    : impl_(std::make_unique<Impl>(store, domain::filesFor(roots, name), std::move(failed))) {
  if (impl_->paths.user.empty()) {
    return;
  }

  // A subscriber called from inside load() may destroy this watcher, which frees `impl`.
  // Subscribers are only called when load() succeeds, and nothing touches `impl` after a success.
  auto *impl = impl_.get();
  impl_->watch = std::make_unique<vfs::PathWatch>(
      executor, impl_->paths.user,
      [impl] {
        Diagnostic error;
        if (!impl->store.load(impl->paths, error) && impl->failed) {
          impl->failed(error);
        }
      },
      kSettle);
}

Watcher::~Watcher() = default;

} // namespace desktop::settings
