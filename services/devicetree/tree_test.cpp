/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the devicetree says of devices, test
 *   Desktop Devicetree Service
 **********************************************************/
// The service's answers, on the build machine, about a tree with what a Mac's has around its
// keyboard: pins, power domains that depend on others, an SPI bus, and the devices nothing may
// drive.
#include "tree.h"

#include <algorithm>
#include <cstdio>
#include <devicetree_builder.h>
#include <string>
#include <vector>

namespace desktop::devicetree {
namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

enum : uint32_t { kAic = 1, kNub, kPins, kKeyPins, kFabric, kBus, kSpi, kLoop, kClock, kDart };

void domain(DevicetreeBuilder &tree, const char *name, uint32_t phandle, uint32_t offset,
            const std::vector<uint32_t> &needs) {
  tree.begin(name).text("compatible",
                        std::string("apple,t6000-pmgr-pwrstate\0apple,pmgr-pwrstate", 45));
  tree.cells("reg", {offset, 4}).cells("#power-domain-cells", {0}).cells("phandle", {phandle});
  tree.text("label", name);
  if (!needs.empty()) {
    tree.cells("power-domains", needs);
  }
  tree.end();
}

const FdtHeader *build(DevicetreeBuilder &tree) {
  tree.begin("").cells("#address-cells", {2}).cells("#size-cells", {2});
  tree.cells("interrupt-parent", {kAic}).text("compatible", "apple,j316s");
  tree.begin("chosen").cells("#address-cells", {2}).cells("#size-cells", {2}).flag("ranges");
  tree.begin("framebuffer@0").text("compatible", "simple-framebuffer");
  tree.cells("reg", {0x103, 0, 0, 0x1000}).end().end();
  tree.begin("clock-ref").text("compatible", "fixed-clock").cells("#clock-cells", {0});
  tree.cells("clock-frequency", {24000000}).cells("phandle", {kClock}).end();

  tree.begin("soc").text("compatible", "simple-bus").flag("ranges");
  tree.cells("#address-cells", {2}).cells("#size-cells", {2});
  tree.begin("aic@28e100000").text("compatible", "apple,aic2").cells("phandle", {kAic});
  tree.cells("reg", {2, 0x8e100000, 0, 0xc000}).cells("#interrupt-cells", {4}).end();

  tree.begin("power@28e580000").text("compatible", std::string("apple,pmgr\0syscon", 17));
  tree.cells("reg", {2, 0x8e580000, 0, 0xc000});
  tree.cells("#address-cells", {1}).cells("#size-cells", {1});
  domain(tree, "spi3", kSpi, 0x208, {kBus});
  domain(tree, "bus", kBus, 0x1e8, {kFabric});
  domain(tree, "fabric", kFabric, 0x148, {});
  domain(tree, "loop", kLoop, 0x300, {kLoop});
  tree.end();

  for (auto [name, phandle] :
       {std::pair{"pins@39b028000", kPins}, std::pair{"nub@2921f0000", kNub}}) {
    tree.begin(name).text("compatible", "apple,pinctrl").cells("phandle", {phandle});
    tree.cells("reg", {phandle, 0x1000, 0, 0x4000}).flag("gpio-controller");
    tree.cells("#gpio-cells", {2}).cells("#interrupt-cells", {2});
    tree.cells("interrupts", {0, 0, 427, 4, 0, 0, 428, 4});
    if (phandle == kPins) {
      tree.begin("keys").cells("pinmux", {0x10034, 0x10035}).cells("phandle", {kKeyPins}).end();
    }
    tree.end();
  }

  tree.begin("spi@39b10c000").text("compatible", std::string("apple,t6000-spi\0apple,spi", 25));
  tree.cells("reg", {3, 0x9b10c000, 0, 0x4000}).cells("interrupts", {0, 0, 1109, 4});
  tree.cells("#address-cells", {1}).cells("#size-cells", {0}).cells("clocks", {kClock});
  tree.cells("power-domains", {kFabric, kSpi}).cells("pinctrl-0", {kKeyPins});
  tree.begin("keyboard@0").text("compatible", "apple,spi-hid-transport").cells("reg", {0});
  tree.cells("spien-gpios", {kPins, 194, 1}).cells("interrupts-extended", {kNub, 6, 8}).end();
  tree.begin("off@1").text("compatible", "test,off").text("status", "disabled").end();
  tree.end();

  tree.begin("spi@39b104000").text("compatible", "apple,spi");
  tree.cells("reg", {3, 0x9b104000, 0, 0x4000});
  tree.cells("#address-cells", {1}).cells("#size-cells", {0});
  tree.begin("flash@0").text("compatible", "jedec,spi-nor").cells("reg", {0}).end().end();
  tree.begin("spmi@2920a1300").text("compatible", "apple,spmi");
  tree.cells("reg", {2, 0x920a1300, 0, 0x100}).end();
  tree.begin("sep@25e400000").text("compatible", "apple,sep");
  tree.cells("reg", {2, 0x5e400000, 0, 0x4000}).end();
  tree.begin("dart@1").text("compatible", "apple,t6000-dart").cells("#iommu-cells", {1});
  tree.cells("reg", {0, 0x1000, 0, 0x4000}).cells("phandle", {kDart}).end();

  tree.begin("looped@2").text("compatible", "test,looped").cells("reg", {0, 0x2000, 0, 4});
  tree.cells("power-domains", {kLoop}).end();
  tree.begin("dangling@3").text("compatible", "test,dangling").cells("reg", {0, 0x3000, 0, 4});
  tree.cells("power-domains", {kFabric, 99}).end();
  tree.begin("foreign@4").text("compatible", "test,foreign").cells("reg", {0, 0x4000, 0, 4});
  tree.cells("power-domains", {kClock}).end();

  tree.begin("pcie@3f000000").text("compatible", "pci-host-ecam-generic");
  tree.cells("reg", {0, 0x3f000000, 0, 0x1000000});
  tree.cells("#address-cells", {3}).cells("#size-cells", {2});
  tree.cells("ranges", {0x02000000, 0, 0x10000000, 0, 0x50000000, 0, 0x2eff0000}).end();
  tree.end().end();
  return tree.finish();
}

void devices(const Tree &tree) {
  std::vector<std::string> paths;
  for (const auto &device : tree.devices()) {
    paths.push_back(device.path);
    if (device.path == "/soc/spi@39b10c000") {
      check("a device's identifiers, in order",
            device.identifiers == std::vector<std::string>{"dt:apple,t6000-spi", "dt:apple,spi"});
      check("its interrupt", device.interrupt && (device.interrupt->line == 32 + 1109));
      check("its registers",
            (device.registers.size() == 1) && (device.registers[0].address == 0x39b10c000));
    }
    if (device.path == "/soc/pcie@3f000000") {
      check("a PCI host's window and what is behind it calls it",
            (device.registers.size() == 2) && (device.registers[1].address == 0x50000000) &&
                (device.registers[1].busAddress == 0x10000000));
    }
  }
  auto has = [&](const char *path) {
    return std::find(paths.begin(), paths.end(), path) != paths.end();
  };
  check("what a processor reaches is a device",
        has("/soc/spi@39b10c000") && has("/soc/pins@39b028000") && has("/soc/pcie@3f000000"));
  check("what is behind another device is not", !has("/soc/spi@39b10c000/keyboard@0"));
  check("nor what has no registers", !has("/clock-ref"));
  check("nor what the kernel or the service has",
        !has("/chosen/framebuffer@0") && !has("/soc/dart@1") && !has("/soc/power@28e580000"));
  check("the flash chip's controller is no device", !has("/soc/spi@39b104000"));
  check("nor the power chips' bus or the Secure Enclave",
        !has("/soc/spmi@2920a1300") && !has("/soc/sep@25e400000"));
  check("and the log says so", tree.withheldDevices().size() == 3);
}

void power(const Tree &tree) {
  auto domains = tree.powerDomains("/soc/spi@39b10c000");
  check("a device's domains, each after those it needs, and once",
        domains && (domains->size() == 3) && ((*domains)[0].address == 0x28e580148) &&
            ((*domains)[1].address == 0x28e5801e8) && ((*domains)[2].address == 0x28e580208) &&
            ((*domains)[2].label == "spi3"));
  domains = tree.powerDomains("/soc/pcie@3f000000");
  check("a device with none", domains && domains->empty());
  check("a domain that needs itself", !tree.powerDomains("/soc/looped@2"));
  check("one the tree does not have", !tree.powerDomains("/soc/dangling@3"));
  check("one that is something else", !tree.powerDomains("/soc/foreign@4"));
  check("a device that is not there", !tree.powerDomains("/soc/nothing"));
}

void wiring(const Tree &tree) {
  std::string keyboard = "/soc/spi@39b10c000/keyboard@0";
  auto pin = tree.pin(keyboard, "spien-gpios", 0);
  check("a pin", pin && (pin->controller == "/soc/pins@39b028000") && (pin->pin == 194) &&
                     (pin->flags == 1));
  check("one past the last", !tree.pin(keyboard, "spien-gpios", 1));
  auto interrupt = tree.pinInterrupt(keyboard);
  check("an interrupt that is a pin", interrupt &&
                                          (interrupt->controller == "/soc/nub@2921f0000") &&
                                          (interrupt->pin == 6) && (interrupt->flags == 8));
  check("one that is not", !tree.pinInterrupt("/soc/spi@39b10c000"));

  auto functions = tree.pinFunctions("/soc/spi@39b10c000");
  check("the functions of a device's pins",
        (functions.size() == 2) && (functions[0].controller == "/soc/pins@39b028000") &&
            (functions[1].pin == 0x35) && (functions[1].flags == 1));
  check("a clock", tree.clock("/soc/spi@39b10c000", 0) == 24000000);
  check("one there is not", !tree.clock("/soc/spi@39b10c000", 1));

  auto children = tree.children("/soc/spi@39b10c000");
  check("the devices on a bus, but one that is off",
        (children.size() == 1) && (children[0].path == keyboard) && !children[0].address);
  check("a property",
        tree.property(keyboard, "spien-gpios").value_or(std::vector<uint8_t>{}).size() == 12);
  check("one it does not have", !tree.property(keyboard, "reg-names"));
}
} // namespace
} // namespace desktop::devicetree

int main() {
  using namespace desktop::devicetree;
  desktop::DevicetreeBuilder builder;
  Tree tree(build(builder));
  devices(tree);
  power(tree);
  wiring(tree);
  if (!failures) {
    std::printf("The devicetree's devices: every check passed.\n");
  }
  return failures ? 1 : 0;
}
