/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AccessProbe
 *   Desktop Core Program
 **********************************************************/
#include <base/async.h>
#include <base/executor.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cstdio>
#include <cstring>
#include <desktop/types.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <service_registry.capnp.h>
#include <string>

// A program for the suite to start under a known manifest, which reports whether it was let open
// what it asked for. The suite's own manifest grants it nearly everything, so refusals have to be
// checked from a program with less. See library/loader.md#declared-use.
//
//   AccessProbe service <name>   opens the service <name>
//   AccessProbe device <name>    opens `devices`, then the device <name>
//   AccessProbe list             opens `devices` and lists every device
//   AccessProbe rescan           opens `devices` and asks it to rescan
//
// The exit code is kAllowed, kRefused for kAccessDenied, or kFailed for anything else, so the suite
// can tell a refusal from a failure.
namespace {

using desktop::SystemCallError;

constexpr int kAllowed = 0;
constexpr int kFailed = 1;
constexpr int kRefused = 13;

int exitFor(SystemCallError status) {
  if (status == SystemCallError::kSuccess) {
    return kAllowed;
  }
  return status == SystemCallError::kAccessDenied ? kRefused : kFailed;
}

desktop::base::Task probe(desktop::base::Executor &executor, std::string action, std::string name,
                          int &result) {
  auto opened =
      co_await desktop::base::openService(executor, action == "service" ? name.c_str() : "devices");
  if (!opened.ok() || (action == "service")) {
    result = exitFor(opened.ok() ? SystemCallError::kSuccess : opened.status());
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client transport(executor, opened.handles.service.take(),
                                       desktop::rpc::DeviceRegistry::kInterfaceId);
  desktop::rpc::DeviceRegistry::Client devices(transport);
  transport.start();

  auto status = SystemCallError::kNoCall;
  if (action == "device") {
    auto request = devices.openRequest();
    request.setName(name.c_str());
    auto answered = co_await request.send();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
  } else if (action == "list") {
    auto answered = co_await devices.listRequest().send();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
  } else if (action == "rescan") {
    auto answered = co_await devices.rescanRequest().send();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
  }

  transport.stop();
  result = exitFor(status);
  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  const bool named = (argc == 3) && (!strcmp(argv[1], "service") || !strcmp(argv[1], "device"));
  const bool bare = (argc == 2) && (!strcmp(argv[1], "list") || !strcmp(argv[1], "rescan"));
  if (!named && !bare) {
    fprintf(stderr, "usage: AccessProbe service|device <name> | list | rescan\n");
    return kFailed;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return kFailed;
  }

  int result = kFailed;
  executor.spawn(probe(executor, argv[1], named ? argv[2] : "", result));
  executor.run();
  return result;
}
