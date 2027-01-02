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
#include "powerchip.h"
#include "tree.h"

#include <algorithm>
#include <cstdio>
#include <devicetree_builder.h>
#include <map>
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

enum : uint32_t {
  kAic = 1,
  kNub,
  kPins,
  kKeyPins,
  kFabric,
  kBus,
  kSpi,
  kLoop,
  kClock,
  kDart,
  kDisk,
  kMailbox,
  kFilter,
  kPowerMailbox,
  kStage,
  kFailedStarts,
  kPanics,
  kStayOff,
  kClockOffset,
  kSetting,
  kPowerPins,
  kUsbPower,
  kPhy,
  kCrossbar,
  kControllerEnd,
  kConnectorEnd,
  kScratch,
  kTables,
  kUnused,
  kHandoff,
  kSoundDma,
  kSoundClock,
  kSoundDart,
  kSoundPower,
  kDartPower,
  kPortPower,
  kMicrophoneDma
};

void domain(DevicetreeBuilder &tree, const char *name, uint32_t phandle, uint32_t offset,
            const std::vector<uint32_t> &needs, bool externallyClocked = false) {
  tree.begin(name).text("compatible",
                        std::string("apple,t6000-pmgr-pwrstate\0apple,pmgr-pwrstate", 45));
  tree.cells("reg", {offset, 4}).cells("#power-domain-cells", {0}).cells("phandle", {phandle});
  tree.cells("#reset-cells", {0});
  tree.text("label", name);
  if (externallyClocked) {
    tree.flag("apple,externally-clocked");
  }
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

  tree.begin("reserved-memory").flag("ranges");
  tree.cells("#address-cells", {2}).cells("#size-cells", {2});
  tree.begin("tables").cells("reg", {0x103, 0xfffb8000, 0, 0x4000}).cells("phandle", {kTables});
  tree.end().begin("unused").cells("reg", {0, 0, 0, 0}).text("status", "disabled");
  tree.cells("phandle", {kUnused}).end();
  tree.begin("handoff").cells("reg", {0x103, 0xfff70000, 0, 0x4000}).cells("phandle", {kHandoff});
  tree.end().end();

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
  domain(tree, "disk", kDisk, 0x3b8, {});
  domain(tree, "usb", kUsbPower, 0x3c0, {});
  domain(tree, "sound", kSoundPower, 0x3c8, {});
  domain(tree, "sound-dart", kDartPower, 0x3d0, {kSoundPower});
  domain(tree, "port", kPortPower, 0x3d8, {kSoundPower}, true);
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
  tree.cells("reg", {2, 0x920a1300, 0, 0x100});
  tree.cells("#address-cells", {2}).cells("#size-cells", {0});
  tree.begin("pmic@f").text("compatible", std::string("apple,maverick-pmic\0apple,spmi-nvmem", 36));
  tree.cells("reg", {0xf, 0});
  tree.begin("nvmem-layout").text("compatible", "fixed-layout");
  tree.cells("#address-cells", {1}).cells("#size-cells", {1});
  tree.begin("pm-setting@1405").cells("reg", {0x1405, 1}).cells("phandle", {kSetting}).end();
  tree.begin("rtc-offset@1411").cells("reg", {0x1411, 6}).cells("phandle", {kClockOffset}).end();
  tree.begin("boot-stage@6001").cells("reg", {0x6001, 1}).cells("phandle", {kStage}).end();
  tree.begin("boot-error-count@6002,0").cells("reg", {0x6002, 1}).cells("bits", {0, 4});
  tree.cells("phandle", {kFailedStarts}).end();
  tree.begin("panic-count@6002,4").cells("reg", {0x6002, 1}).cells("bits", {4, 4});
  tree.cells("phandle", {kPanics}).end();
  tree.begin("shutdown-flag@600f,3").cells("reg", {0x600f, 1}).cells("bits", {3, 1});
  tree.cells("phandle", {kStayOff}).end();
  tree.end().end().end();
  tree.begin("sep@25e400000").text("compatible", "apple,sep");
  tree.cells("reg", {2, 0x5e400000, 0, 0x4000}).end();
  tree.begin("dart@1").text("compatible", "apple,t6000-dart").cells("#iommu-cells", {1});
  tree.cells("reg", {0, 0x1000, 0, 0x4000}).cells("phandle", {kDart}).end();

  tree.begin("mbox@38f408000");
  tree.text("compatible", std::string("apple,t6000-asc-mailbox\0apple,asc-mailbox-v4", 44));
  tree.cells("reg", {3, 0x8f408000, 0, 0x4000}).cells("phandle", {kMailbox});
  tree.cells("interrupts", {0, 0, 1069, 4, 0, 0, 1070, 4, 0, 0, 1071, 4, 0, 0, 1072, 4});
  tree.text("interrupt-names",
            std::string("send-empty\0send-not-empty\0recv-empty\0recv-not-empty", 51));
  tree.cells("#mbox-cells", {0}).cells("power-domains", {kFabric}).end();
  tree.begin("sart@393c50000").text("compatible", "apple,t6000-sart");
  tree.cells("reg", {3, 0x93c50000, 0, 0x10000}).cells("phandle", {kFilter}).end();
  tree.begin("nvme@393cc0000").text("compatible", "apple,nvme-ans2");
  tree.cells("reg", {3, 0x93cc0000, 0, 0x40000, 3, 0x8f400000, 0, 0x4000});
  tree.cells("interrupts", {0, 0, 1613, 4}).cells("mboxes", {kMailbox});
  tree.cells("apple,sart", {kFilter}).cells("power-domains", {kDisk}).cells("resets", {kDisk});
  tree.end();

  tree.begin("mbox@290408000").text("compatible", "apple,asc-mailbox-v4");
  tree.cells("reg", {2, 0x90408000, 0, 0x4000}).cells("phandle", {kPowerMailbox});
  tree.cells("interrupts", {0, 0, 754, 4}).text("interrupt-names", "recv-not-empty").end();
  tree.begin("smc@290400000").text("compatible", "apple,smc");
  tree.cells("reg", {2, 0x90400000, 0, 0x4000}).cells("mboxes", {kPowerMailbox});
  tree.begin("gpio").text("compatible", "apple,smc-gpio").flag("gpio-controller");
  tree.cells("#gpio-cells", {2}).cells("phandle", {kPowerPins}).end();
  tree.begin("reboot").text("compatible", "apple,smc-reboot");
  tree.cells("nvmem-cells",
             {kStayOff, kStage, kFailedStarts, kPanics, kSetting, kClockOffset, kClock});
  std::string names("shutdown_flag\0boot_stage\0boot_error_count\0panic_count\0pm_setting\0", 65);
  tree.text("nvmem-cell-names", names + std::string("rtc_offset\0clock", 16)).end().end();

  tree.begin("i2c@39b040000").text("compatible", "apple,i2c");
  tree.cells("reg", {3, 0x9b040000, 0, 0x4000});
  tree.cells("#address-cells", {1}).cells("#size-cells", {0});
  tree.begin("usb-pd@38").text("compatible", "apple,cd321x").cells("reg", {0x38});
  tree.begin("connector").text("compatible", "usb-c-connector");
  tree.begin("ports").cells("#address-cells", {1}).cells("#size-cells", {0});
  tree.begin("port@0").cells("reg", {0}).begin("endpoint").cells("phandle", {kConnectorEnd});
  tree.cells("remote-endpoint", {kControllerEnd}).end().end();
  tree.begin("port@1").cells("reg", {1}).end().end().end().end().end();
  tree.begin("usb@702280000");
  tree.text("compatible", std::string("apple,t6000-dwc3\0apple,t8103-dwc3", 34));
  tree.cells("reg", {7, 0x02280000, 0, 0xcd00, 7, 0x0228cd00, 0, 0x3200});
  tree.cells("interrupts", {0, 0, 1190, 4}).cells("power-domains", {kUsbPower});
  tree.cells("phys", {kPhy, 4, kPhy, 3}).begin("ports");
  tree.cells("#address-cells", {1}).cells("#size-cells", {0});
  tree.begin("port@0").cells("reg", {0}).begin("endpoint").cells("phandle", {kControllerEnd});
  tree.cells("remote-endpoint", {kConnectorEnd}).end().end();
  tree.begin("port@1").cells("reg", {1}).end().end().end();
  tree.begin("phy@703000000");
  tree.text("compatible", std::string("apple,t6000-atcphy\0apple,t8103-atcphy", 38));
  tree.cells("reg", {7, 0x03000000, 0, 0x4c000, 7, 0x02a90000, 0, 0x4000});
  tree.cells("phandle", {kPhy}).cells("#phy-cells", {1}).end();

  // A display's coprocessor, which names registers in a node that is not a device's.
  tree.begin("dcp@38bc00000").text("compatible", "apple,t6000-dcp");
  tree.cells("reg", {3, 0x8bc00000, 0, 0x4000, 3, 0x8a000000, 0, 0x3000000});
  tree.cells("apple,bw-scratch", {kScratch, 0, 4, 0x988});
  tree.cells("memory-region", {kTables}).text("memory-region-names", "firmware").end();
  tree.begin("bw-scratch@28e3d0000").cells("reg", {2, 0x8e3d0000, 0, 0x4000});
  tree.cells("phandle", {kScratch}).end();

  // The GPU, whose driver has the memory it names.
  tree.begin("gpu@406400000");
  tree.text("compatible", std::string("apple,agx-t6000\0apple,agx-g13x", 31));
  tree.cells("reg", {4, 0x6400000, 0, 0x40000, 4, 0x4000000, 0, 0x1000000});
  tree.cells("mboxes", {kMailbox}).cells("memory-region", {kTables, kUnused, kHandoff});
  tree.text("memory-region-names", std::string("ttbs\0globals\0handoff", 20)).end();

  // The HDMI port's, which shares the other's registers in that node and has what connects it.
  tree.begin("dcp@289c00000").text("compatible", "apple,t6000-dcpext");
  tree.cells("reg", {2, 0x89c00000, 0, 0x4000}).cells("apple,bw-scratch", {kScratch, 0, 4, 0x990});
  tree.cells("phys", {kPhy, 6}).cells("mux-controls", {kCrossbar, 0}).end();
  tree.begin("mux@130304c000").text("compatible", "apple,t6000-display-crossbar");
  tree.cells("reg", {0x13, 0x304c000, 0, 0x4000}).cells("phandle", {kCrossbar}).end();

  // The sound ports, whose DMA controller has one of its four interrupts connected, and the
  // coprocessor the microphones are behind, whose sound names another.
  tree.begin("dart@39b004000").text("compatible", "apple,t6000-dart").cells("#iommu-cells", {1});
  tree.cells("reg", {3, 0x9b004000, 0, 0x4000}).cells("power-domains", {kDartPower});
  tree.cells("phandle", {kSoundDart}).end();
  tree.begin("nco@28e03c000").text("compatible", std::string("apple,t6000-nco\0apple,nco", 25));
  tree.cells("reg", {2, 0x8e03c000, 0, 0x14000}).cells("clocks", {kClock});
  tree.cells("#clock-cells", {1}).cells("phandle", {kSoundClock}).end();
  tree.begin("dma@39b400000").text("compatible", std::string("apple,t6000-admac\0apple,admac", 29));
  tree.cells("reg", {3, 0x9b400000, 0, 0x34000}).cells("phandle", {kSoundDma});
  tree.cells("interrupts-extended", {0, kAic, 0, 0, 1118, 4, 0, 0}).cells("#dma-cells", {1});
  tree.cells("power-domains", {kSoundPower}).cells("iommus", {kSoundDart, 2}).end();
  tree.begin("mca@39b600000").text("compatible", std::string("apple,t6000-mca\0apple,mca", 25));
  tree.cells("reg", {3, 0x9b600000, 0, 0x10000, 3, 0x9b500000, 0, 0x20000});
  tree.cells("interrupts", {0, 0, 1111, 4, 0, 0, 1112, 4}).cells("power-domains", {kPortPower});
  tree.cells("clocks", {kSoundClock, 0, kSoundClock, 1});
  tree.cells("dmas", {kSoundDma, 0, kSoundDma, 1}).end();
  tree.begin("dma@293980000").text("compatible", "apple,admac").cells("#dma-cells", {1});
  tree.cells("reg", {2, 0x93980000, 0, 0x34000}).cells("phandle", {kMicrophoneDma});
  tree.cells("interrupts-extended", {0, 0, kAic, 0, 0, 600, 4, 0}).end();
  tree.begin("aop@293c00000").text("compatible", "apple,t6000-aop");
  tree.cells("reg", {2, 0x93c00000, 0, 0x250000}).begin("light").cells("mboxes", {99}).end();
  tree.begin("audio").text("compatible", "apple,aop-audio");
  tree.cells("dmas", {kMicrophoneDma, 1}).end().end();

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

  tree.begin("pcie@590000000").text("compatible", std::string("apple,t6000-pcie\0apple,pcie", 27));
  tree.cells("reg", {5, 0x90000000, 0, 0x1000000, 5, 0x80000000, 0, 0x100000});
  tree.cells("#address-cells", {3}).cells("#size-cells", {2});
  tree.cells("ranges", {0x43000000, 5, 0xa0000000, 5, 0xa0000000, 0, 0x20000000, 0x02000000, 0,
                        0xc0000000, 5, 0xc0000000, 0, 0x40000000});
  tree.begin("pci@0,0").cells("reg", {0, 0, 0, 0, 0});
  tree.cells("reset-gpios", {kPins, 4, 1}).cells("pwren-gpios", {kPowerPins, 0xd, 0}).end().end();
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
      check("its interrupt", device.interrupt && (device.interrupt->line == 32 + 1109) &&
                                 device.moreInterrupts.empty());
      check("its registers",
            (device.registers.size() == 1) && (device.registers[0].address == 0x39b10c000));
    }
    if (device.path == "/soc/pcie@3f000000") {
      check("a PCI host's window and what is behind it calls it",
            (device.registers.size() == 2) && (device.registers[1].address == 0x50000000) &&
                (device.registers[1].busAddress == 0x10000000));
    }
    if (device.path == "/soc/pcie@590000000") {
      check("a Mac's has its own registers first",
            (device.registers.size() == 4) && (device.registers[1].address == 0x580000000) &&
                (device.registers[2].busAddress == 0x5a0000000) &&
                (device.registers[3].address == 0x5c0000000) &&
                (device.registers[3].busAddress == 0xc0000000));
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
  check("nor what only serves another device",
        !has("/soc/mbox@38f408000") && !has("/soc/sart@393c50000") && !has("/soc/phy@703000000") &&
            !has("/soc/mux@130304c000") && !has("/soc/dma@39b400000") &&
            !has("/soc/nco@28e03c000"));
  check("the flash chip's controller is no device", !has("/soc/spi@39b104000"));
  check("nor the power chips' bus or the Secure Enclave",
        !has("/soc/spmi@2920a1300") && !has("/soc/sep@25e400000"));
  check("and the log says so", tree.withheldDevices().size() == 3);
}

void companions(const Tree &tree) {
  std::string disk = "/soc/nvme@393cc0000";
  for (const auto &device : tree.devices()) {
    if (device.path == disk) {
      check("a device's registers, then its companions'",
            (device.registers.size() == 4) && (device.registers[1].address == 0x38f400000) &&
                (device.registers[2].address == 0x38f408000) &&
                (device.registers[3].address == 0x393c50000));
      check("and its interrupts, with the one of its mailbox's that is needed",
            device.interrupt && (device.interrupt->line == 32 + 1613) &&
                (device.moreInterrupts.size() == 1) &&
                (device.moreInterrupts[0].line == 32 + 1072));
    }
  }
  std::string power = "/soc/smc@290400000";
  for (const auto &device : tree.devices()) {
    if (device.path == power) {
      check("a mailbox's interrupt is not its device's own",
            !device.interrupt && (device.moreInterrupts.size() == 1) &&
                (device.moreInterrupts[0].line == 32 + 754));
    }
  }
  auto powerMailbox = tree.companion(power, "mboxes");
  check("and is the first to ask for", powerMailbox && (powerMailbox->interrupt == 1));

  auto mailbox = tree.companion(disk, "mboxes");
  check("where its mailbox is among them",
        mailbox && (mailbox->registers == 2) && (mailbox->registerCount == 1) &&
            (mailbox->interrupt == 1) && (mailbox->path == "/soc/mbox@38f408000"));
  auto phy = tree.companion("/soc/usb@702280000", "phys");
  check("one with more than one window",
        phy && (phy->registers == 2) && (phy->registerCount == 2) && !phy->interrupt);
  auto filter = tree.companion(disk, "apple,sart");
  check("and its filter, which has no interrupt",
        filter && (filter->registers == 3) && !filter->interrupt);
  auto scratch = tree.companion("/soc/dcp@38bc00000", "apple,bw-scratch");
  check("one that is not compatible with anything",
        scratch && (scratch->registers == 2) && (scratch->registerCount == 1));
  auto crossbar = tree.companion("/soc/dcp@289c00000", "mux-controls");
  check("one after a device's others",
        crossbar && (crossbar->registers == 3) && (crossbar->registerCount == 1));
  check("a device with no mailbox", !tree.companion("/soc/spi@39b10c000", "mboxes"));
  check("a property that names something else", !tree.companion(disk, "power-domains"));

  std::string ports = "/soc/mca@39b600000";
  auto dma = tree.companion(ports, "dmas");
  auto clocks = tree.companion(ports, "clocks");
  check("the first interrupt that is connected, of a part that names none",
        dma && (dma->registers == 2) && (dma->interrupt == 2));
  check("and one after it with none", clocks && (clocks->registers == 3) && !clocks->interrupt);
  for (const auto &device : tree.devices()) {
    if (device.path == ports) {
      check("which of its device's that is",
            (device.moreInterrupts.size() == 2) && (device.moreInterrupts[1].line == 32 + 1118));
    }
  }
  auto sound = tree.companion("/soc/aop@293c00000", "dmas");
  check("one that a part of the device names", sound && (sound->path == "/soc/dma@293980000") &&
                                                   (sound->registers == 1) &&
                                                   (sound->interrupt == 1));
  auto powered = tree.powerDomains(ports);
  check("the domains of a device's IOMMU, after the device's own",
        powered && (powered->size() == 3) && ((*powered)[0].label == "sound") &&
            ((*powered)[1].label == "port") && ((*powered)[2].label == "sound-dart"));
  check("one that is clocked from outside",
        powered && !(*powered)[0].externallyClocked && (*powered)[1].externallyClocked);

  auto domains = tree.powerDomains(disk);
  check("a device's domains and its companions'", domains && (domains->size() == 2) &&
                                                      ((*domains)[0].label == "disk") &&
                                                      ((*domains)[1].label == "fabric"));
  auto resets = tree.resets(disk);
  check("what resets it", resets && (resets->size() == 1) && ((*resets)[0].address == 0x28e5803b8));
  check("a device nothing resets", !tree.resets("/soc/spi@39b10c000"));
}

void memory(const Tree &tree) {
  std::string gpu = "/soc/gpu@406400000";
  auto tables = tree.memory(gpu, "ttbs");
  auto handoff = tree.memory(gpu, "handoff");
  check("memory set aside for a device, after its companions' registers",
        tables && (*tables == 3) && handoff && (*handoff == 4));
  for (const auto &device : tree.devices()) {
    if (device.path == gpu) {
      check("and where it is", (device.registers.size() == 5) &&
                                   (device.registers[3].address == 0x103fffb8000) &&
                                   (device.registers[4].address == 0x103fff70000) &&
                                   (device.registers[4].size == 0x4000));
    }
    if (device.path == "/soc/dcp@38bc00000") {
      check("one whose memory is its firmware's has no window on it", device.registers.size() == 3);
    }
  }
  check("memory that is not in use", !tree.memory(gpu, "globals"));
  check("a name it does not have", !tree.memory(gpu, "firmware"));
  check("memory that is its firmware's", !tree.memory("/soc/dcp@38bc00000", "firmware"));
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
  auto power = tree.pin("/soc/pcie@590000000/pci@0,0", "pwren-gpios", 0);
  check("one of a controller that is part of a device",
        power && (power->controller == "/soc/smc@290400000") && (power->pin == 0xd) &&
            !power->flags);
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

  check("what a device is connected to",
        tree.connected("/soc/usb@702280000", 0) == "/soc/i2c@39b040000/usb-pd@38");
  check("a port connected to nothing", !tree.connected("/soc/usb@702280000", 1));
  check("a device with no ports", !tree.connected("/soc/spi@39b10c000", 0));
  check("which machine it is", tree.machine() == std::vector<std::string>{"dt:apple,j316s"});

  auto children = tree.children("/soc/spi@39b10c000");
  check("the devices on a bus, but one that is off",
        (children.size() == 1) && (children[0].path == keyboard) && !children[0].address);
  check("a property",
        tree.property(keyboard, "spien-gpios").value_or(std::vector<uint8_t>{}).size() == 12);
  check("one it does not have", !tree.property(keyboard, "reg-names"));
}

// The bus of a power chip, which notes each byte written.
class Chip : public ChipBus {
public:
  struct Write {
    uint16_t address;
    uint8_t value;
  };
  std::map<uint16_t, uint8_t> bytes;
  std::vector<Write> writes;
  bool answers = true;
  bool takes = true;

  // A word left from an earlier command.
  void leave(uint32_t word) { words_.push_back(word); }

  uint32_t read(uint32_t at) override {
    if (!at) {
      return (1u << 8) | (words_.empty() ? 1u << 24 : 0);
    }
    if ((at != 8) || words_.empty()) {
      check("a register that is read", false);
      return 0;
    }
    auto word = words_.front();
    words_.erase(words_.begin());
    return word;
  }

  void write(uint32_t at, uint32_t value) override {
    check("the register that is written", at == 4);
    if (writing_) {
      auto address = static_cast<uint16_t>(command_ >> 16);
      writes.push_back({address, static_cast<uint8_t>(value)});
      if (takes) {
        bytes[address] = static_cast<uint8_t>(value);
      }
      writing_ = false;
      reply(command_ & 0x7fff, 1u << 15);
      return;
    }
    command_ = value;
    check("what the bus is told", (value & 0xffff) == 0x8f30 || (value & 0xffff) == 0x8f38);
    writing_ = (value & 0xff) == 0x30;
    if (!writing_) {
      reply(value & 0x7fff, 1u << 16);
      if (answers) {
        words_.push_back(bytes[static_cast<uint16_t>(value >> 16)]);
      }
    }
  }

private:
  void reply(uint32_t command, uint32_t well) {
    if (answers) {
      words_.push_back(command | well);
    }
  }

  std::vector<uint32_t> words_;
  uint32_t command_ = 0;
  bool writing_ = false;
};

void powerChip(const Tree &tree) {
  std::string restarter = "/soc/smc@290400000/reboot";
  auto stage = tree.chipValue(restarter, "boot_stage");
  check("a value of the power chip's", stage && (stage->bus == 0x2920a1300) &&
                                           (stage->chip == 0xf) && (stage->address == 0x6001) &&
                                           !stage->shift && (stage->bits == 8));
  auto stayOff = tree.chipValue(restarter, "shutdown_flag");
  check("one that is a bit",
        stayOff && (stayOff->address == 0x600f) && (stayOff->shift == 3) && (stayOff->bits == 1));
  auto failed = tree.chipValue(restarter, "boot_error_count");
  auto panics = tree.chipValue(restarter, "panic_count");
  auto setting = tree.chipValue(restarter, "pm_setting");
  check("two in a byte, and another", failed && panics && setting);
  auto offset = tree.chipValue(restarter, "rtc_offset");
  check("one of more than a byte",
        offset && (offset->address == 0x1411) && !offset->shift && (offset->bits == 48));
  check("one that is something else", !tree.chipValue(restarter, "clock"));
  check("a name the node does not have", !tree.chipValue(restarter, "fault_shadow"));
  check("a node with none", !tree.chipValue("/soc/smc@290400000", "boot_stage"));
  if (!stage || !stayOff || !failed || !panics || !setting || !offset) {
    return;
  }

  constexpr auto kSuccess = SystemCallError::kSuccess;
  Chip chip;
  chip.bytes = {{0x6001, 0x2f}, {0x6002, 0x21}, {0x600f, 0xa5}, {0x1405, 0x12}};
  chip.leave(0x12345678);
  for (uint8_t byte = 0; byte < 6; ++byte) {
    chip.bytes[static_cast<uint16_t>(0x1411 + byte)] = static_cast<uint8_t>(byte + 1);
  }
  uint64_t value = 0;
  check("reading one, past an old answer",
        (readChip(chip, *stage, value) == kSuccess) && (value == 0x2f));
  check("reading some of a byte", (readChip(chip, *panics, value) == kSuccess) && (value == 2));
  check("reading several bytes",
        (readChip(chip, *offset, value) == kSuccess) && (value == 0x060504030201));
  check("reading writes nothing", chip.writes.empty());

  check("setting a bit", writeChip(chip, *stayOff, 1) == kSuccess);
  check("leaves the rest of its byte", chip.bytes[0x600f] == 0xad);
  check("setting it again", writeChip(chip, *stayOff, 1) == kSuccess);
  check("writes nothing", chip.writes.size() == 1);
  check("clearing it", (writeChip(chip, *stayOff, 0) == kSuccess) && (chip.bytes[0x600f] == 0xa5));
  check("clearing one count of two",
        (writeChip(chip, *failed, 0) == kSuccess) && (chip.bytes[0x6002] == 0x20));
  check("and the other", (writeChip(chip, *panics, 0) == kSuccess) && !chip.bytes[0x6002]);
  check("clearing the stage", (writeChip(chip, *stage, 0) == kSuccess) && !chip.bytes[0x6001]);

  auto written = chip.writes.size();
  constexpr auto kDenied = SystemCallError::kAccessDenied;
  check("a value that is not to be read", readChip(chip, *setting, value) == kDenied);
  check("nor set", writeChip(chip, *setting, 0) == kDenied);
  check("one that is only read", writeChip(chip, *offset, 0) == kDenied);
  check("one set to what it is not to be", writeChip(chip, *stage, 1) == kDenied);
  check("one with bits that are not its own",
        writeChip(chip, {stayOff->bus, stayOff->chip, 0x600f, 2, 1}, 1) == kDenied);
  check("one in another chip", writeChip(chip, {stayOff->bus, 0xe, 0x600f, 3, 1}, 1) == kDenied);
  check("none of which wrote anything", chip.writes.size() == written);

  chip.takes = false;
  check("a write that does nothing", writeChip(chip, *stayOff, 1) == SystemCallError::kUnexpected);
  chip.answers = false;
  check("a chip that does not answer", readChip(chip, *stage, value) == SystemCallError::kTimedOut);
}
} // namespace
} // namespace desktop::devicetree

int main() {
  using namespace desktop::devicetree;
  desktop::DevicetreeBuilder builder;
  Tree tree(build(builder));
  devices(tree);
  companions(tree);
  memory(tree);
  power(tree);
  wiring(tree);
  powerChip(tree);
  if (!failures) {
    std::printf("The devicetree's devices: every check passed.\n");
  }
  return failures ? 1 : 0;
}
