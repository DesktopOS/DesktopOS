/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The system's time zone and locale, for the C library
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/executor.h>
#include <base/files.h>
#include <base/pageset.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <cerrno>
#include <exception>
#include <mutex>
#include <time.capnp.h>
#include <time.rpc.h>

// The FileOperations entry the C library calls for the page the Time service publishes the
// system's zone and locale in. See services/time.md.
namespace desktop::files {
namespace {
std::mutex mutex;
const base::PublishedRegion *mapped = nullptr;
// Whether the program's launch refused it the Time service, which is then not asked again.
bool refused = false;

// The page's handle and mapping, never released: the C library may read the page until the last
// thread is gone, so not even exit unmaps it.
struct Held {
  base::Pageset pages;
  base::Vmar vmar;
};
} // namespace

int systemRegion(const base::PublishedRegion **page) {
  std::lock_guard lock(mutex);
  if (mapped) {
    *page = mapped;
    return 0;
  }

  if (refused) {
    return EAGAIN;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return EAGAIN;
  }

  // Asked as optional: the C library goes on without the page, so a program whose launch did not
  // give it the Time service, as a helper decoding an untrusted file is not given it, has made no
  // mistake for the Loader to report.
  auto opened = base::openService("time", "", true);
  if (!opened.ok()) {
    refused = opened.status() == SystemCallError::kAccessDenied;
    return EAGAIN;
  }
  auto run = [&]() -> base::Task {
    {
      base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Time::kInterfaceId);
      rpc::Time::Client time(transport);
      transport.start();
      auto answered = co_await time.regionRequest().send();
      if (answered.ok() && answered.handles.pages.valid()) {
        try {
          base::Pageset found(answered.handles.pages.release());
          if (found.size() >= sizeof(base::PublishedRegion)) {
            auto reserved =
                base::Vmar::reserve(kCurrentAddressSpace, sizeof(base::PublishedRegion));
            mapped = reinterpret_cast<const base::PublishedRegion *>(
                reserved.map(found, sizeof(base::PublishedRegion), MemoryPermissions::kRead,
                             MemoryCache::kWriteBack, 0, reserved.start()));
            (void)new Held{std::move(found), std::move(reserved)};
          }
        } catch (const std::exception &) {
          mapped = nullptr;
        }
      }
      transport.stop();
    }
    executor.stop();
  };

  executor.spawn(run());
  executor.run();
  executor.drain();

  if (!mapped) {
    return EAGAIN;
  }
  *page = mapped;
  return 0;
}
} // namespace desktop::files
