/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   loglevel
 *   Desktop Log Utility
 **********************************************************/
#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cstdio>
#include <cstring>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// Shows and changes which log lines the Logger keeps, while the system runs. See
// services/output.md.
namespace {

int usage(int status) {
  auto *output = status ? stderr : stdout;
  fprintf(output, "usage: loglevel [specification]\n");
  fprintf(output, "  With no specification, prints the default level and each tag's own level.\n");
  fprintf(output,
          "  A specification is a default level and tag=level items separated by commas,\n");
  fprintf(output, "  as log= takes on the command line: loglevel info,Vfs=debug\n");
  fprintf(output, "  tag=default removes a tag's own level. Changes last until the next boot.\n");
  return status;
}

// One item of a specification: a level for a tag, or with no tag, the default; or with no level,
// removing the tag's own.
struct Change {
  std::optional<std::string> tag;
  std::optional<desktop::base::LogLevel> level;
};

// Every item, or nothing if any item is not understood: unlike the boot command line, a person
// typing this can correct the mistake, and applying the rest would leave a filter nobody asked for.
bool parse(const char *specification, std::vector<Change> &changes) {
  bool understood = true;
  desktop::base::logWalkSpecification(
      specification,
      [&](const char *tag, size_t length, desktop::base::LogLevel level) {
        changes.push_back(
            {tag ? std::optional<std::string>(std::string(tag, length)) : std::nullopt, level});
      },
      [&](const char *text, size_t length) {
        static constexpr char kDefault[] = "=default";
        constexpr auto kSuffix = sizeof(kDefault) - 1;
        if ((length > kSuffix) && !strncmp(text + length - kSuffix, kDefault, kSuffix)) {
          changes.push_back({std::string(text, length - kSuffix), std::nullopt});
          return;
        }

        fprintf(stderr, "loglevel: \"%.*s\" names no level.\n", static_cast<int>(length), text);
        understood = false;
      });
  return understood;
}

desktop::base::Task show(desktop::base::Executor &executor, desktop::rpc::Logger::Client &logger,
                         int &result) {
  auto answered = co_await logger.levelsRequest().send();
  if (!answered.ok()) {
    fprintf(stderr, "loglevel: asking the Logger failed (%ld).\n",
            static_cast<long>(answered.status()));
    result = 1;
    executor.stop();
    co_return;
  }

  auto results = answered.results();
  auto rules = results.getRules();

  size_t width = strlen("(default)");
  for (auto rule : rules) {
    width = std::max<size_t>(width, rule.getTag().size());
  }

  auto name = [](::Level level) {
    return desktop::base::logLevelName(
        static_cast<desktop::base::LogLevel>(static_cast<uint32_t>(level)));
  };

  printf("%-*s  %s\n", static_cast<int>(width), "(default)", name(results.getDefaultLevel()));
  for (auto rule : rules) {
    printf("%-*s  %s\n", static_cast<int>(width), rule.getTag().cStr(), name(rule.getLevel()));
  }

  executor.stop();
}

desktop::base::Task change(desktop::base::Executor &executor, desktop::rpc::Logger::Client &logger,
                           std::vector<Change> changes, int &result) {
  for (const auto &item : changes) {
    auto tag = item.tag.value_or("");
    long status = 0;

    if (item.level) {
      auto request = logger.setLevelRequest();
      request.setTag(tag);
      request.setLevel(static_cast<::Level>(static_cast<uint32_t>(*item.level)));
      auto answered = co_await request.send();
      status = static_cast<long>(answered.status());
    } else {
      auto request = logger.clearLevelRequest();
      request.setTag(tag);
      auto answered = co_await request.send();
      if (answered.status() == desktop::SystemCallError::kNotFound) {
        // Already what was asked for.
        continue;
      }

      status = static_cast<long>(answered.status());
    }

    if (status) {
      fprintf(stderr, "loglevel: changing %s failed (%ld).\n",
              item.tag ? tag.c_str() : "the default", status);
      result = 1;
    }
  }

  executor.stop();
}

desktop::base::Task open(desktop::base::Executor &executor, desktop::base::Channel &found) {
  auto opened = co_await desktop::base::openService(executor, "logger");
  if (opened.ok()) {
    found = opened.handles.service.take();
  } else {
    fprintf(stderr, "loglevel: opening the Logger failed (%ld).\n",
            static_cast<long>(opened.status()));
  }

  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  if (argc > 2) {
    return usage(1);
  }

  if ((argc == 2) && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
    return usage(0);
  }

  std::vector<Change> changes;
  if ((argc == 2) && (!parse(argv[1], changes) || changes.empty())) {
    return usage(1);
  }

  if (!desktop::base::bootstrapChannel().isValid()) {
    fprintf(stderr, "loglevel: no service registry is available.\n");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "loglevel: could not create an executor.\n");
    return 1;
  }

  desktop::base::Channel channel;
  executor.spawn(open(executor, channel));
  executor.run();
  if (!channel.valid()) {
    return 1;
  }

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Logger::kInterfaceId);
  desktop::rpc::Logger::Client logger(transport);
  transport.start();

  int result = 0;
  if (changes.empty()) {
    executor.spawn(show(executor, logger, result));
  } else {
    executor.spawn(change(executor, logger, std::move(changes), result));
  }

  executor.run();
  transport.close();
  return result;
}
