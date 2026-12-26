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
#include <display/color.h>
#include <display/edid.h>
#include <optional>
#include <string>
#include <utility>

// displays [N]: each output of display/N, display/0 by default, with whether a display is
// connected to it, what its EDID says, what it is taken to show with no color chosen for it, the
// modes it offers and the mode it is lit at. See drivers/display.capnp and
// services/color.md.
namespace {

void printMode(::OutputMode::Reader mode) {
  printf("%ux%u", mode.getWidth(), mode.getHeight());
  if (auto refresh = mode.getRefreshMillihertz()) {
    printf(" at %u.%03u Hz", refresh / 1000, refresh % 1000);
  }
  if (auto minimum = mode.getMinimumRefreshMillihertz()) {
    printf(", variable down to %u.%03u Hz", minimum / 1000, minimum % 1000);
  }
  if (mode.getHdr()) {
    printf(", HDR");
  }
}

// What an EDID says of color: its primaries and white, its gamma, whether it shows sRGB by
// default, its bits a component, and its CTA-861 colorimetry, range and HDR blocks.
void printColor(const desktop::display::EdidColor &color) {
  namespace edid = desktop::display::edid;
  auto point = [](desktop::display::EdidChromaticity at) {
    printf(" %.3f %.3f", at.x / 1024.0, at.y / 1024.0);
  };
  printf("  colors: red");
  point(color.red);
  printf(", green");
  point(color.green);
  printf(", blue");
  point(color.blue);
  printf(", white");
  point(color.white);
  printf("\n ");
  if (color.gammaHundredths) {
    printf(" gamma %u.%02u", color.gammaHundredths / 100, color.gammaHundredths % 100);
  } else {
    printf(" gamma in an extension");
  }
  printf("%s", color.srgbDefault ? ", sRGB by default" : "");
  if (color.bitsPerComponent) {
    printf(", %u bits a component", color.bitsPerComponent);
  }
  printf("\n");

  const std::pair<uint16_t, const char *> kColorimetries[] = {
      {edid::kColorimetryXvYcc601, "xvYCC 601"},    {edid::kColorimetryXvYcc709, "xvYCC 709"},
      {edid::kColorimetrySYcc601, "sYCC 601"},      {edid::kColorimetryOpYcc601, "opYCC 601"},
      {edid::kColorimetryOpRgb, "opRGB"},           {edid::kColorimetryBt2020CYcc, "BT.2020 cYCC"},
      {edid::kColorimetryBt2020Ycc, "BT.2020 YCC"}, {edid::kColorimetryBt2020Rgb, "BT.2020 RGB"},
      {edid::kColorimetryDciP3, "DCI-P3"},
  };
  std::string extended;
  for (auto [flag, name] : kColorimetries) {
    if (color.colorimetry & flag) {
      extended += extended.empty() ? "" : ", ";
      extended += name;
    }
  }
  if (!extended.empty()) {
    printf("  colorimetry: %s\n", extended.c_str());
  }
  if (color.rgbRangeSelectable || color.ycbcrRangeSelectable) {
    printf("  takes a stated range for%s%s\n", color.rgbRangeSelectable ? " RGB" : "",
           color.ycbcrRangeSelectable ? (color.rgbRangeSelectable ? " and YCbCr" : " YCbCr") : "");
  }
  if (color.hdrTransfers) {
    printf("  HDR:%s%s%s%s", (color.hdrTransfers & edid::kHdrSdr) ? " SDR" : "",
           (color.hdrTransfers & edid::kHdrGamma) ? " HDR gamma" : "",
           (color.hdrTransfers & edid::kHdrPq) ? " PQ" : "",
           (color.hdrTransfers & edid::kHdrHlg) ? " HLG" : "");
    if (color.maxLuminanceCode) {
      printf(", up to %.0f cd/m²", color.maxLuminance());
    }
    if (color.maxFrameAverageLuminanceCode) {
      printf(", %.0f a frame", color.maxFrameAverageLuminance());
    }
    if (color.minLuminanceCode) {
      printf(", down to %.4f", color.minLuminance());
    }
    printf("\n");
  }
}

// What the display is taken to show with no color chosen for it (system.display.displays), and
// how much of sRGB's and Display P3's gamuts that covers.
void printCharacterization(const desktop::display::color::Characterization &color) {
  using desktop::display::color::coverage;
  printf("  shows %s\n", desktop::display::color::describe(color).c_str());
  printf("  covers %.1f%% of sRGB and %.1f%% of Display P3\n",
         coverage(color.primaries, desktop::display::color::kSrgb) * 100,
         coverage(color.primaries, desktop::display::color::kDisplayP3) * 100);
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
  std::optional<desktop::display::Edid> edid;
  if (bytes.size()) {
    edid = desktop::display::parseEdid(std::span(bytes.begin(), bytes.size()));
    if (edid) {
      printf("  %s, %s, %ux%u mm\n", edid->name.empty() ? "unnamed" : edid->name.c_str(),
             edid->identity().c_str(), edid->widthMillimeters, edid->heightMillimeters);
      printColor(edid->color);
    } else {
      printf("  an EDID of %zu bytes that does not parse\n", bytes.size());
    }
  }
  printCharacterization(desktop::display::color::characterize(edid ? &edid->color : nullptr,
                                                              output.getEmulated(), std::nullopt));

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
