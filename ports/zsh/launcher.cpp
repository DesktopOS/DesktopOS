#include "desktop.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <desktop/types.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <unistd.h>

namespace desktop {
namespace {

size_t vectorLength(char *const values[]) {
  size_t count = 0;
  if (values) {
    while (values[count]) {
      ++count;
    }
  }
  return count;
}

bool passStream(ChannelHandle source, ChannelHandle &destination) {
  if (!source.isValid()) {
    return true;
  }
  return base::handleDuplicate(source, ChannelRights::kAll, &destination) ==
         SystemCallError::kSuccess;
}

base::Task launch(base::Executor &executor, const std::string &path, char *const arguments[],
                  char *const environment[], int &exitCode) {
  auto bootstrap = base::bootstrapChannel();
  if (!bootstrap.isValid()) {
    exitCode = 127;
    executor.stop();
    co_return;
  }

  base::rpc::Client registryTransport(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId);
  rpc::ServiceRegistry::Client registry(registryTransport);
  registryTransport.start();

  auto open = registry.openRequest();
  open.setName("loader");
  auto opened = co_await open.send();
  registryTransport.stop();
  if (!opened.ok()) {
    exitCode = 127;
    executor.stop();
    co_return;
  }

  auto loaderHandle = opened.handles.service;
  base::rpc::Client loaderTransport(executor, loaderHandle, rpc::Loader::kInterfaceId);
  rpc::Loader::Client loader(loaderTransport);
  loaderTransport.start();

  auto request = loader.launchRequest();
  request.setName(path.c_str());

  auto argumentList = request.initArguments(static_cast<unsigned>(vectorLength(arguments)));
  for (unsigned i = 0; i < argumentList.size(); ++i) {
    argumentList.set(i, arguments[i]);
  }

  auto environmentList = request.initEnvironment(static_cast<unsigned>(vectorLength(environment)));
  for (unsigned i = 0; i < environmentList.size(); ++i) {
    environmentList.set(i, environment[i]);
  }

  if (!passStream(base::standardInChannel(), request.handles.standardIn) ||
      !passStream(base::standardOutChannel(), request.handles.standardOut) ||
      !passStream(base::standardErrorChannel(), request.handles.standardError)) {
    exitCode = 127;
    loaderTransport.stop();
    base::handleClose(loaderHandle);
    executor.stop();
    co_return;
  }

  auto launched = co_await request.send();
  if (!launched.ok()) {
    exitCode = (launched.status() == SystemCallError::kAccess) ? 126 : 127;
  } else {
    auto child = launched.handles.process;
    if (co_await base::Awaitable(executor, child) == SystemCallError::kSuccess) {
      long code = 127;
      if (base::processGetExitCode(child, &code) == SystemCallError::kSuccess) {
        exitCode = static_cast<int>(code & 0xff);
      }
    }
    base::handleClose(child);
  }

  loaderTransport.stop();
  base::handleClose(loaderHandle);
  executor.stop();
}

} // namespace

extern "C" int desktop_zsh_launch(const char *path, char *const arguments[],
                                  char *const environment[]) {
  std::string absolute(path ? path : "");
  if (absolute.empty()) {
    return 127;
  }

  if (absolute.front() != '/') {
    char current[1024];
    if (!getcwd(current, sizeof(current))) {
      return 127;
    }
    absolute = std::string(current) + '/' + absolute;
  }

  base::Executor executor;
  if (!executor.valid()) {
    return 127;
  }

  int exitCode = 127;
  executor.spawn(launch(executor, absolute, arguments, environment, exitCode));
  executor.run();
  return exitCode;
}

} // namespace desktop
