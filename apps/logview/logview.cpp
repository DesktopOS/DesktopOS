/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   logview
 *   Desktop Log Utility
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <unistd.h>

namespace {

constexpr useconds_t kPollMicroseconds = 100 * 1000;

int usage(int status) {
  auto *output = status ? stderr : stdout;
  fprintf(output, "usage: logview [--once]\n");
  fprintf(output, "  Print the retained system log and follow new output.\n");
  fprintf(output, "  --once  print available output and exit\n");
  return status;
}

bool writeAll(const unsigned char *data, size_t length) {
  while (length) {
    auto written = write(STDOUT_FILENO, data, length);
    if (written < 0 && errno == EINTR) {
      continue;
    }
    if (written <= 0) {
      return false;
    }

    data += written;
    length -= static_cast<size_t>(written);
  }
  return true;
}

desktop::base::Task follow(desktop::base::Executor &executor, bool once, int &result) {
  auto bootstrap = desktop::base::bootstrapChannel();
  if (!bootstrap.isValid()) {
    fprintf(stderr, "logview: no service registry is available.\n");
    result = 1;
    executor.stop();
    co_return;
  }

  desktop::ChannelHandle found;
  {
    desktop::base::rpc::Client transport(executor, bootstrap,
                                         desktop::rpc::ServiceRegistry::kInterfaceId);
    desktop::rpc::ServiceRegistry::Client registry(transport);
    transport.start();

    auto request = registry.openRequest();
    request.setName("logger");
    auto opened = co_await request.send();
    if (opened.ok()) {
      found = opened.handles.service;
    } else {
      fprintf(stderr, "logview: opening Logger failed (%ld).\n",
              static_cast<long>(opened.status()));
    }
    transport.stop();
  }

  if (!found.isValid()) {
    result = 1;
    executor.stop();
    co_return;
  }

  desktop::base::Channel channel{desktop::base::ChannelRef(found)};
  desktop::base::rpc::Client transport(executor, channel.handle(),
                                       desktop::rpc::Logger::kInterfaceId);
  desktop::rpc::Logger::Client logger(transport);
  transport.start();

  uint64_t position = 0;
  for (;;) {
    auto request = logger.readRequest();
    request.setPosition(position);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      fprintf(stderr, "logview: reading Logger failed (%ld).\n",
              static_cast<long>(answer.status()));
      result = 1;
      break;
    }

    auto start = answer.results().getStart();
    auto data = answer.results().getData();
    if (start > position) {
      fprintf(stderr, "logview: %llu log bytes were overwritten.\n",
              static_cast<unsigned long long>(start - position));
    }
    position = start + data.size();

    if (!data.size()) {
      if (once) {
        break;
      }
      usleep(kPollMicroseconds);
      continue;
    }

    if (!writeAll(data.begin(), data.size())) {
      fprintf(stderr, "logview: writing output failed (%d).\n", errno);
      result = 1;
      break;
    }
  }

  transport.stop();
  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  bool once = false;
  for (int index = 1; index < argc; ++index) {
    if (!std::strcmp(argv[index], "--once")) {
      once = true;
    } else if (!std::strcmp(argv[index], "--help") || !std::strcmp(argv[index], "-h")) {
      return usage(0);
    } else {
      fprintf(stderr, "logview: unknown option %s.\n", argv[index]);
      return usage(1);
    }
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "logview: could not create an executor.\n");
    return 1;
  }

  int result = 0;
  executor.spawn(follow(executor, once, result));
  executor.run();
  return result;
}
