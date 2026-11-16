/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Lists a display's outputs
 *   Desktop Applications
 **********************************************************/
#include <base/async.h>
#include <base/executor.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <display.capnp.h>
#include <display.rpc.h>
#include <display/edid.h>
#include <string>

// displays [N]: each output of display/N, display/0 by default, with whether a display is
// connected to it, what its EDID says, the modes it offers and the mode it is lit at. See
// drivers/display.capnp.
namespace {

void printMode(::OutputMode::Reader mode) {
  printf("%ux%u", mode.getWidth(), mode.getHeight());
  if (auto refresh = mode.getRefreshMillihertz()) {
    printf(" at %u.%03u Hz", refresh / 1000, refresh % 1000);
  }
}

void printOutput(::OutputInfo::Reader output) {
  printf("%u %s%s: ", output.getIdentifier(), output.getConnector().cStr(),
         output.getBuiltIn() ? ", built in" : "");
  if (!output.getConnected()) {
    printf("nothing connected\n");
    return;
  }
  if (output.getLit()) {
    printf("lit at ");
    printMode(output.getMode());
    printf("\n");
  } else {
    printf("connected, not lit\n");
  }

  auto bytes = output.getEdid();
  if (bytes.size()) {
    if (auto edid = desktop::display::parseEdid(std::span(bytes.begin(), bytes.size()))) {
      printf("  %s, %s, %ux%u mm\n", edid->name.empty() ? "unnamed" : edid->name.c_str(),
             edid->identity().c_str(), edid->widthMillimeters, edid->heightMillimeters);
    } else {
      printf("  an EDID of %zu bytes that does not parse\n", bytes.size());
    }
  }

  auto modes = output.getModes();
  for (unsigned index = 0; index < modes.size(); ++index) {
    printf("  %s", index == 0 ? "prefers " : "offers ");
    printMode(modes[index]);
    printf("\n");
  }
}

desktop::base::Task list(desktop::base::Executor &executor, std::string name, int &result) {
  result = 1;
  auto opened = co_await desktop::base::openService(executor, "devices");
  if (!opened.ok()) {
    fprintf(stderr, "displays: cannot reach the devices (%ld).\n",
            static_cast<long>(opened.status()));
    executor.stop();
    co_return;
  }
  desktop::base::rpc::Client registryTransport(executor, opened.handles.service.take(),
                                               desktop::rpc::DeviceRegistry::kInterfaceId);
  desktop::rpc::DeviceRegistry::Client registry(registryTransport);
  registryTransport.start();
  auto request = registry.openRequest();
  request.setName(name.c_str());
  auto device = co_await request.send();
  registryTransport.stop();
  if (!device.ok()) {
    fprintf(stderr, "displays: cannot open %s (%ld).\n", name.c_str(),
            static_cast<long>(device.status()));
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client transport(executor, device.handles.device.take(),
                                       desktop::rpc::Display::kInterfaceId);
  desktop::rpc::Display::Client display(transport);
  transport.start();
  auto asked = display.outputsRequest();
  asked.setSince(0);
  auto listed = co_await asked.send();
  transport.stop();
  if (!listed.ok()) {
    fprintf(stderr, "displays: %s did not list its outputs (%ld).\n", name.c_str(),
            static_cast<long>(listed.status()));
    executor.stop();
    co_return;
  }
  for (auto output : listed.results().getOutputs()) {
    printOutput(output);
  }
  result = 0;
  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  if ((argc > 2) || ((argc == 2) && (strspn(argv[1], "0123456789") != strlen(argv[1])))) {
    fprintf(stderr, "usage: displays [N]\nLists the outputs of display/N, display/0 if none.\n");
    return 2;
  }
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  int result = 1;
  executor.spawn(list(executor, std::string("display/") + ((argc == 2) ? argv[1] : "0"), result));
  executor.run();
  return result;
}
