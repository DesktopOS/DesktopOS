/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   open
 *   Desktop Opening Utility
 **********************************************************/
#include <algorithm>
#include <base/error.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <open.rpc.h>
#include <open/intent.h>
#include <span>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

// Opens files, folders and URLs from the command line with the applications a person chose for
// them, as Files opens them. See services/open.md#the-open-command.
namespace {

using namespace desktop;

int usage(int status) {
  fprintf(status ? stderr : stdout, "usage: open <file or URL>...\n"
                                    "  Opens each with the application chosen for its type.\n");
  return status;
}

// Whether text is written as a URL: a scheme, then a colon.
bool addressed(std::string_view text) {
  auto letter = [](char each) { return (each | 0x20) >= 'a' && (each | 0x20) <= 'z'; };
  auto colon = text.find(':');
  return colon != text.npos && colon > 0 && letter(text.front()) &&
         std::ranges::all_of(text.substr(0, colon), [&](char each) {
           return letter(each) || (each >= '0' && each <= '9') || each == '+' || each == '-' ||
                  each == '.';
         });
}

// Says why something was not opened. A person who declined it knows.
bool succeeded(SystemCallError status, const std::string &what) {
  switch (status) {
  case SystemCallError::kSuccess:
    return true;
  case SystemCallError::kCanceled:
    break;
  case SystemCallError::kNotFound:
    fprintf(stderr, "open: no application opens %s\n", what.c_str());
    break;
  case SystemCallError::kRemote:
    fprintf(stderr, "open: %s: answer this at the computer\n", what.c_str());
    break;
  case SystemCallError::kAccessDenied:
    fprintf(stderr, "open: %s: permission denied\n", what.c_str());
    break;
  default:
    fprintf(stderr, "open: could not open %s (error %ld)\n", what.c_str(),
            static_cast<long>(status));
  }
  return false;
}

SystemCallError openUrl(rpc::Open::Client &broker, const std::string &url) {
  auto request = broker.urlRequest();
  request.setUrl(url.c_str());
  return request.send().wait().status();
}

// Opens files together, with one application, which may change those this program may.
SystemCallError openFiles(rpc::Open::Client &broker, std::span<const std::string> paths) {
  auto request = broker.filesRequest();
  auto files = request.initFiles(static_cast<unsigned>(paths.size()));
  for (unsigned index = 0; index < files.size(); ++index) {
    files[index].setPath(paths[index].c_str());
    files[index].setWrite(::access(paths[index].c_str(), W_OK) == 0);
  }
  return request.send().wait().status();
}
} // namespace

int main(int argc, char *argv[]) {
  std::span<char *> given(argv + 1, static_cast<size_t>(std::max(argc, 1) - 1));
  if (!given.empty() && (!strcmp(given.front(), "--help") || !strcmp(given.front(), "-h"))) {
    return usage(0);
  }
  if (!given.empty() && !strcmp(given.front(), "--")) {
    given = given.subspan(1);
  } else if (!given.empty() && given.front()[0] == '-') {
    return usage(2);
  }
  if (given.empty()) {
    return usage(2);
  }

  auto done = true;
  std::vector<std::string> urls, paths;
  for (const char *name : given) {
    std::error_code failure;
    if (::access(name, F_OK) == 0) {
      // Without `.` and `..`, whichever links it goes through.
      auto path = std::filesystem::canonical(name, failure);
      if (!failure) {
        paths.push_back(path.string());
        continue;
      }
    } else if (addressed(name)) {
      urls.emplace_back(name);
      continue;
    }
    fprintf(stderr, "open: %s: %s\n", name, strerror(failure ? failure.value() : errno));
    done = false;
  }

  auto opened = base::openService("open");
  if (!opened.ok()) {
    fprintf(stderr, "open: the Open service is unavailable (error %ld)\n",
            static_cast<long>(opened.status()));
    return 1;
  }
  try {
    base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    for (const auto &url : urls) {
      done = succeeded(openUrl(broker, url), url) && done;
    }
    for (std::span<const std::string> left(paths); !left.empty();) {
      auto together = left.first(std::min<size_t>(left.size(), open::Intent::kMaximumFiles));
      left = left.subspan(together.size());
      auto status = openFiles(broker, together);
      if (together.size() == 1 || status == SystemCallError::kSuccess ||
          status == SystemCallError::kCanceled) {
        done = succeeded(status, together.front()) && done;
        continue;
      }
      // Not together, as where no one application opens them all.
      for (const auto &path : together) {
        done = succeeded(openFiles(broker, {&path, 1}), path) && done;
      }
    }
  } catch (const std::exception &thrown) {
    fprintf(stderr, "open: %s\n", thrown.what());
    return 1;
  }
  return done ? 0 : 1;
}
