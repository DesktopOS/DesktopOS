"""Boot the ARM build on a stand-in for a MacBook Pro with an M1 Pro, for tools/run.py --mac.

QEMU has no model of one. tools/macmodel/monitor.cpp makes the virt board look like one to the kernel, and this puts
together what the monitor and the kernel are given: memory at 1 TB, as the Mac has it, holding the kernel, the ramdisk
and a devicetree, all placed as m1n1 places them. tools/macmodel/README.md says what is modeled and what is not."""

from __future__ import annotations

import os
import struct
import subprocess
import tempfile
import time

import gpt
import mkfatimage

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCES = os.path.join(ROOT, "tools", "macmodel")
TOOLCHAIN = os.path.join(ROOT, "build", "toolchain", "install", "bin")

# What a run writes beside the mode's media: the monitor, which QEMU runs as the board's firmware, and what it reads.
MONITOR = "MacModel.bin"
DEVICETREE = "MacModel.dtb"
PARAMETERS = "MacModel.parameters"
DISK = "MacModel.disk"

# Where the monitor looks for its parameters, and the magic number they start with; see monitor.cpp.
PARAMETERS_ADDRESS = 0x43FFF000
PARAMETERS_MAGIC = b"MACMODEL"

# The Mac's memory, and the RAM of the board's own that the monitor runs in, whose size is also the most QEMU loads of
# one file.
MEMORY_BASE = 1 << 40
BOARD_MEMORY = "1G"

# The first megabytes are m1n1's: its processors' release addresses are there, and the tree reserves them, as it does
# the ramdisk. The kernel goes at a multiple of 2 MB, which is all its boot protocol asks, and not at the start of a
# gigabyte.
LOADER_SIZE = 0x200000

# What m1n1 reserves for the tree of the 16-inch model, which is more than the tree takes.
TREE_SIZE = 0x2E754
KERNEL_OFFSET = 0x2600000

# What the model prints when it is told to turn off and stay off (tools/macmodel/smc.cpp).
TURNED_OFF = "The Mac model's SMC was told to turn the machine off."

MEGABYTES_2 = 0x200000

# The 16-inch model's panel, whose pixels are at the end of memory, past what the tree says the kernel may use.
SCREEN_WIDTH, SCREEN_HEIGHT = 3456, 2234
SCREEN_STRIDE = SCREEN_WIDTH * 4
SCREEN_MEMORY = 0x2000000

# The count of the times the model has drawn the screen there, at the end of that memory, where the tables of the
# display's IOMMUs are too (tools/macmodel/display.cpp).
SCREEN_DRAWN = SCREEN_MEMORY - 8

# How many of the panel's first rows the devicetree says are beside its camera, which has ten fewer.
NOTCH_HEIGHT = 74

# An M1 Pro's processors: affinity, core name, what each does per cycle against the others, and cluster.
PROCESSORS = [(0x00000 + n, "icestorm", 714, 0) for n in range(2)] + [
    (0x10000 | cluster << 8 | n, "firestorm", 1024, cluster) for cluster in (1, 2) for n in range(4)
]

# What each kind runs at, in MHz, from its first level, and how many of the last only some of a cluster's processors
# reach at once. tools/macmodel/processors.cpp has the clusters' registers.
EFFICIENT_SPEEDS = [600, 972, 1332, 1704, 2064]
FAST_SPEEDS = [600, 828, 1056, 1296, 1524, 1752, 1980, 2208, 2448, 2676, 2904, 3036, 3132, 3168, 3228]
SPEED_TABLES = [(EFFICIENT_SPEEDS, 0), (FAST_SPEEDS, 3)]

# Interrupt specifiers: kind, die, number, flags. The board's wired line n is the Mac's kWiredLines + n; see
# monitor.cpp.
AIC_IRQ, AIC_FIQ = 0, 1
LEVEL_HIGH = 4
WIRED_LINES = 1024

AIC, MESSAGES, IOMMU = 1, 2, 3

# The built-in keyboard and touchpad, and what is between them and the processors, as in the tree of the 16-inch model.
# tools/macmodel/input.cpp has the registers. Those of the power domains, the SSD, the SMC, the power chip, PCIe, the
# USB-C port, the displays, the HDMI port, the headphone jack and the microphones are in power.cpp, storage.cpp,
# smc.cpp, powerchip.cpp, pcie.cpp, usb.cpp, display.cpp, hdmi.cpp, sound.cpp and alwayson.cpp beside it.
CLOCK, PINS, NUB_PINS, SPI_PINS = 4, 5, 6, 7
SSD_MAILBOX, SSD_FILTER, SMC_MAILBOX = 8, 9, 10
CHIP_VALUES = 11
SMC_PINS, PCIE_PINS, PCIE_UNITS = 20, 21, 22
BUS_PINS, PORT_PHY, PORT_CONNECTOR, PORT_CONTROLLER = 17, 18, 19, 29
DISPLAY_MAILBOX, DISPLAY_PROCESSOR, DISPLAY_UNIT, DISPLAY_PROCESSOR_UNIT, DISPLAY_CLOCK, DISPLAY_MANAGER = range(70, 76)
HDMI_MAILBOX, HDMI_PROCESSOR, HDMI_UNIT, HDMI_PROCESSOR_UNIT, HDMI_PHY, HDMI_CROSSBAR = range(76, 82)
SOUND_CLOCK, SOUND_CLOCKS, SOUND_DMA, SOUND_BUS_PINS, ALWAYS_ON_MAILBOX, ALWAYS_ON_UNIT, ALWAYS_ON_DMA = range(82, 89)
SOUND_UNITS = (89, 90)
SPEAKER_BUS_PINS = (91, 92)

# The speed tables' numbers, and the clusters'.
SPEEDS, CLUSTERS = 24, 26
KEYBOARD_ENABLE_PIN, KEYBOARD_INTERRUPT_PIN = 194, 6
LEVEL_LOW = 8

# Each power manager's registers, and its domains: where each is, its name, and those it needs. One that is always on
# is marked. The sound ports' run on a clock from outside them.
CLOCKED_DOMAINS = {"mca0", "mca1", "mca2", "mca3"}
POWER_MANAGERS = [
    (
        0x28E080000,
        0x1C000,
        [
            (0x1D8, "afi", [], True),
            (0x118, "pms", [], True),
            (0x120, "gpio", ["pms", "sio"], False),
            (0x140, "pcie1_ref", [], False),
            (0x148, "apcie_st", ["pcie1_ref"], False),
            (0x2E8, "apcie_st_sys", ["apcie_st", "ans2"], False),
            (0x2F0, "apcie_st1_sys", ["apcie_st", "ans2"], False),
            (0x220, "afnc1_lw2", [], True),
            (0x138, "pcie0_ref", [], False),
            (0x150, "apcie_gp", ["pcie0_ref"], False),
            (0x320, "apcie_gp_sys", ["afnc1_lw2", "apcie_gp"], False),
            (0x238, "atc0_common", [], False),
            (0x300, "atc3_common", [], True),
            (0x258, "dispext0_fe", ["afi"], False),
            (0x280, "dispext0_cpu0", ["dispext0_fe"], False),
        ],
    ),
    (
        0x28E580000,
        0xC000,
        [
            (0x148, "afnc2_ioa", ["afi"], True),
            (0x150, "afnc2_ls", ["afnc2_ioa"], True),
            (0x158, "afnc2_lw0", ["afnc2_ls"], True),
            (0x160, "afnc2_lw1", ["afnc2_ls"], True),
            (0x180, "sio", ["afnc2_lw1"], False),
            (0x1A8, "i2c0", ["sio"], False),
            (0x1E8, "spi_p", ["sio"], False),
            (0x208, "spi3", ["spi_p"], False),
            (0x3B8, "ans2", ["afnc2_lw0"], False),
            (0x328, "disp0_fe", ["afnc2_lw0"], False),
            (0x350, "disp0_cpu0", ["disp0_fe"], False),
            (0x230, "uart_p", ["sio"], False),
            (0x278, "audio_p", ["sio"], False),
            (0x280, "sio_adma", ["audio_p", "sio"], False),
            *((0x288 + port * 8, f"mca{port}", ["audio_p", "sio_adma"], False) for port in range(4)),
            (0x188, "sio_cpu", ["sio", "uart_p", "spi_p", "audio_p"], False),
            (0x1B8, "i2c2", ["sio"], False),
            (0x1B0, "i2c1", ["sio"], False),
            (0x1C0, "i2c3", ["sio"], False),
        ],
    ),
    (
        0x292280000,
        0x4000,
        [
            (0x80, "nub_gpio", [], True),
            (0x88, "atc0_usb_aon", [], True),
            (0xD0, "atc0_usb", ["atc0_usb_aon", "atc0_common"], False),
            (0xA0, "atc3_usb_aon", [], True),
            (0xE8, "atc3_usb", ["atc3_usb_aon", "atc3_common"], False),
        ],
    ),
]
DOMAINS = {
    name: 128 + index
    for index, name in enumerate(name for _, _, domains in POWER_MANAGERS for _, name, _, _ in domains)
}


class Node:
    """A devicetree node, whose properties are written before its children, as the format requires."""

    def __init__(self, name: str, *children: Node, **properties: object) -> None:
        self.name = name
        self.children = list(children)
        # A Python keyword cannot hold the punctuation a property's name does, so "_" stands for "-", and the few names
        # with "#", "," or an underscore of their own are passed in a dictionary named `more`.
        more = properties.pop("more", {})
        self.properties = {key.replace("_", "-"): value for key, value in properties.items()} | dict(more)


def cells(*values: int) -> bytes:
    return struct.pack(f">{len(values)}I", *values)


def wide(*values: int) -> bytes:
    return struct.pack(f">{len(values)}Q", *values)


def encode(value: object) -> bytes:
    if isinstance(value, bytes):
        return value
    if isinstance(value, bool):
        return b""
    if isinstance(value, int):
        return cells(value)
    if isinstance(value, str):
        return value.encode() + b"\0"
    if isinstance(value, (list, tuple)):
        return b"".join(encode(item) for item in value)
    raise TypeError(value)


def flatten(root: Node, reservations: list[tuple[int, int]]) -> bytes:
    """The tree as a flattened devicetree, version 17."""
    names = bytearray()
    offsets: dict[str, int] = {}
    structure = bytearray()

    def pad() -> None:
        structure.extend(b"\0" * (-len(structure) % 4))

    def add(node: Node) -> None:
        structure.extend(cells(1) + node.name.encode() + b"\0")
        pad()
        for key, value in node.properties.items():
            if key not in offsets:
                offsets[key] = len(names)
                names.extend(key.encode() + b"\0")
            data = encode(value)
            structure.extend(cells(3, len(data), offsets[key]) + data)
            pad()
        for child in node.children:
            add(child)
        structure.extend(cells(2))

    add(root)
    structure.extend(cells(9))

    reserved = b"".join(wide(*entry) for entry in [*reservations, (0, 0)])
    header = 40
    structure_at = header + len(reserved)
    names_at = structure_at + len(structure)
    total = names_at + len(names)
    return (
        cells(0xD00DFEED, total, structure_at, names_at, header, 17, 16, 0, len(names), len(structure))
        + reserved
        + bytes(structure)
        + bytes(names)
    )


def interrupt(number: int, kind: int = AIC_IRQ) -> bytes:
    return cells(kind, 0, number, LEVEL_HIGH)


def power_managers() -> list[Node]:
    return [
        Node(
            f"power-management@{address:x}",
            *(
                Node(
                    f"power-controller@{offset:x}",
                    compatible=["apple,t6000-pmgr-pwrstate", "apple,pmgr-pwrstate"],
                    reg=cells(offset, 4),
                    label=name,
                    phandle=DOMAINS[name],
                    more={"#power-domain-cells": 0, "#reset-cells": 0}
                    | ({"apple,always-on": True} if always else {})
                    | ({"apple,externally-clocked": True} if name in CLOCKED_DOMAINS else {})
                    | ({"power-domains": cells(*(DOMAINS[parent] for parent in parents))} if parents else {}),
                )
                for offset, name, parents, always in domains
            ),
            compatible=["apple,t6000-pmgr", "apple,pmgr", "syscon", "simple-mfd"],
            reg=wide(address, size),
            more={"#address-cells": 1, "#size-cells": 1},
        )
        for address, size, domains in POWER_MANAGERS
    ]


def pin_controller(address: int, pins: int, line: int, domain: str, phandle: int, *children: Node) -> Node:
    return Node(
        f"pinctrl@{address:x}",
        *children,
        compatible=["apple,t6000-pinctrl", "apple,pinctrl"],
        reg=wide(address, 0x4000),
        interrupts=b"".join(interrupt(line + group) for group in range(7)),
        power_domains=DOMAINS[domain],
        gpio_controller=True,
        interrupt_controller=True,
        phandle=phandle,
        more={"apple,npins": pins, "#gpio-cells": 2, "#interrupt-cells": 2},
    )


def keyboard(present: bool) -> list[Node]:
    """What the keyboard and touchpad need, and the two themselves if they are `present`."""
    transport = Node(
        "hid-transport@0",
        compatible="apple,spi-hid-transport",
        reg=0,
        spi_max_frequency=8000000,
        spi_cs_setup_delay_ns=65000,
        spi_cs_hold_delay_ns=65000,
        spi_cs_inactive_delay_ns=250000,
        spien_gpios=cells(PINS, KEYBOARD_ENABLE_PIN, 0),
        interrupts_extended=cells(NUB_PINS, KEYBOARD_INTERRUPT_PIN, LEVEL_LOW),
    )
    return [
        *power_managers(),
        pin_controller(0x2921F0000, 16, 0x26F, "nub_gpio", NUB_PINS),
        pin_controller(
            0x39B028000,
            255,
            0x1AB,
            "gpio",
            PINS,
            Node("spi3-pins", pinmux=cells(*(1 << 16 | pin for pin in range(52, 56))), phandle=SPI_PINS),
            Node("pcie-pins", pinmux=cells(*(1 << 16 | pin for pin in range(4))), phandle=PCIE_PINS),
            Node("i2c0-pins", pinmux=cells(1 << 16 | 92, 1 << 16 | 93), phandle=BUS_PINS),
            Node("i2c2-pins", pinmux=cells(1 << 16 | 96, 1 << 16 | 97), phandle=SOUND_BUS_PINS),
            Node("i2c1-pins", pinmux=cells(1 << 16 | 94, 1 << 16 | 95), phandle=SPEAKER_BUS_PINS[0]),
            Node("i2c3-pins", pinmux=cells(1 << 16 | 98, 1 << 16 | 99), phandle=SPEAKER_BUS_PINS[1]),
        ),
        Node(
            "spi@39b10c000",
            *([transport] if present else []),
            compatible=["apple,t6000-spi", "apple,spi"],
            reg=wide(0x39B10C000, 0x4000),
            interrupts=interrupt(0x455),
            clocks=CLOCK,
            pinctrl_0=SPI_PINS,
            pinctrl_names="default",
            power_domains=DOMAINS["spi3"],
            status="okay",
            more={"#address-cells": 1, "#size-cells": 0},
        ),
    ]


def mailbox(address: int, line: int, phandle: int, **properties: object) -> Node:
    return Node(
        f"mbox@{address:x}",
        compatible=["apple,t6000-asc-mailbox", "apple,asc-mailbox-v4"],
        reg=wide(address, 0x4000),
        interrupts=b"".join(interrupt(line + place) for place in range(4)),
        interrupt_names=["send-empty", "send-not-empty", "recv-empty", "recv-not-empty"],
        phandle=phandle,
        more={"#mbox-cells": 0},
        **properties,
    )


# The values of the power chip that the SMC's node names: what it calls each, its node's name, the byte it starts at,
# how many it has, and which of one byte's bits it is.
CHIP_VALUE_NODES = [
    ("shutdown_flag", "shutdown-flag@600f,3", 0x600F, 1, (3, 1)),
    ("boot_stage", "boot-stage@6001", 0x6001, 1, None),
    ("boot_error_count", "boot-error-count@6002,0", 0x6002, 1, (0, 4)),
    ("panic_count", "panic-count@6002,4", 0x6002, 1, (4, 4)),
    ("pm_setting", "pm-setting@1405", 0x1405, 1, None),
    ("rtc_offset", "rtc-offset@1411", 0x1411, 6, None),
]
RESTARTER_VALUES = 5

# What the SMC measures: what it calls each, and its key.
SENSORS = [
    ("power", "Total System Power", "PSTR"),
    ("temperature", "Battery Hotspot", "TB0T"),
    ("temperature", "WiFi/BT Module Temp", "TW0P"),
    ("temperature", "NAND Flash Temperature", "TH0x"),
    ("fan", "Fan 1", "F0Ac"),
]


def power_chip() -> Node:
    """The power chip, on the bus it is on."""
    layout = Node(
        "nvmem-layout",
        *(
            Node(
                name, reg=cells(address, size), phandle=CHIP_VALUES + index, **({"bits": cells(*bits)} if bits else {})
            )
            for index, (_, name, address, size, bits) in enumerate(CHIP_VALUE_NODES)
        ),
        compatible="fixed-layout",
        more={"#address-cells": 1, "#size-cells": 1},
    )
    return Node(
        "spmi@2920a1300",
        Node("pmic@f", layout, compatible=["apple,maverick-pmic", "apple,spmi-nvmem"], reg=cells(0xF, 0)),
        compatible=["apple,t6000-spmi", "apple,spmi"],
        reg=wide(0x2920A1300, 0x100),
        more={"#address-cells": 2, "#size-cells": 0},
    )


def controller() -> list[Node]:
    """The system management controller and its mailbox, and the power chip."""
    return [
        power_chip(),
        mailbox(0x290408000, 0x2F2, SMC_MAILBOX),
        Node(
            "smc@290400000",
            Node(
                "reboot",
                compatible="apple,smc-reboot",
                nvmem_cells=cells(*(CHIP_VALUES + index for index in range(RESTARTER_VALUES))),
                more={"nvmem-cell-names": [name for name, *_ in CHIP_VALUE_NODES[:RESTARTER_VALUES]]},
            ),
            Node(
                "rtc",
                compatible="apple,smc-rtc",
                nvmem_cells=CHIP_VALUES + RESTARTER_VALUES,
                more={"nvmem-cell-names": "rtc_offset"},
            ),
            Node(
                "hwmon",
                *(
                    Node(
                        f"{kind}-{key}",
                        label=label,
                        more={"apple,key-id": key, **({"apple,fan-maximum": "F0Mx"} if kind == "fan" else {})},
                    )
                    for kind, label, key in SENSORS
                ),
                compatible="apple,smc-hwmon",
            ),
            Node("gpio", compatible="apple,smc-gpio", gpio_controller=True, phandle=SMC_PINS, more={"#gpio-cells": 2}),
            compatible=["apple,t6000-smc", "apple,smc"],
            reg=wide(0x290400000, 0x4000, 0x291E00000, 0x100000),
            reg_names=["smc", "sram"],
            mboxes=SMC_MAILBOX,
        ),
    ]


# The SMC's pin that turns on the power of each port's device, the wireless card's and the card reader's.
PCIE_POWER_PINS = (0x0D, 0x1A)


def pcie() -> list[Node]:
    """The Mac's PCIe host, with two of its ports, and the IOMMU of each. The modeled device is where the wireless card
    is."""
    nodes = {"#address-cells": 3, "#size-cells": 2}
    device = Node("dma@0,0", compatible="pci1b36,5", reg=cells(0x10000, 0, 0, 0, 0))
    return [
        *(
            Node(
                f"iommu@{address:x}",
                compatible="apple,t6000-dart",
                reg=wide(address, 0x4000),
                interrupts=interrupt(line),
                power_domains=DOMAINS["apcie_gp_sys"],
                phandle=PCIE_UNITS + index,
                more={"#iommu-cells": 1},
            )
            for index, (address, line) in enumerate([(0x581008000, 0x4F7), (0x582008000, 0x4FA)])
        ),
        Node(
            "pcie@590000000",
            *(
                Node(
                    f"pci@{port},0",
                    *([] if port else [device]),
                    reg=cells(port << 11, 0, 0, 0, 0),
                    reset_gpios=cells(PINS, 4 + port, 1),
                    pwren_gpios=cells(SMC_PINS, pin, 0),
                    bus_range=cells(port + 1, port + 1),
                    ranges=True,
                    more={"device_type": "pci"} | nodes,
                )
                for port, pin in enumerate(PCIE_POWER_PINS)
            ),
            compatible=["apple,t6000-pcie", "apple,pcie"],
            reg=wide(0x590000000, 0x1000000, 0x580000000, 0x100000, 0x581000000, 0x4000, 0x582000000, 0x4000),
            reg_names=["config", "rc", "port0", "port1"],
            interrupts=interrupt(0x4F6) + interrupt(0x4F9),
            msi_controller=True,
            msi_ranges=cells(AIC, AIC_IRQ, 0, 0x62D, 1, 32),
            iommu_map=cells(0x100, PCIE_UNITS, 1, 1, 0x200, PCIE_UNITS + 1, 1, 1),
            iommu_map_mask=0xFF00,
            bus_range=cells(0, 4),
            ranges=cells(0x43000000)
            + wide(0x5A0000000, 0x5A0000000, 0x20000000)
            + cells(0x02000000)
            + wide(0xC0000000, 0x5C0000000, 0x40000000),
            power_domains=DOMAINS["apcie_gp_sys"],
            pinctrl_0=PCIE_PINS,
            pinctrl_names="default",
            dma_coherent=True,
            more={"device_type": "pci"} | nodes,
        ),
    ]


# A PHY's windows, from where it starts.
PHY_WINDOWS = ((0x3000000, 0x4C000), (0x3050000, 0x8000), (0, 0x4000), (0x2A90000, 0x4000), (0x2A84000, 0x4000))


def phy(base: int, domain: str, phandle: int) -> Node:
    """A port's PHY. What m1n1 has it calibrated to is made up."""
    names = ("axi2af", "common-a", "common-b", "lane0-usb", "lane1-usb", "lane0-dp", "lane1-dp")
    return Node(
        f"phy@{base + 0x3000000:x}",
        compatible=["apple,t6000-atcphy", "apple,t8103-atcphy"],
        reg=b"".join(wide(base + offset, size) for offset, size in PHY_WINDOWS),
        reg_names=["core", "lpdptx", "axi2af", "usb2phy", "pipehandler"],
        power_domains=DOMAINS[domain],
        phandle=phandle,
        more={"#phy-cells": 1} | {f"apple,tunable-{name}": cells(0x80, 0xFF00, 0x1200) for name in names},
    )


def display(described: bool) -> list[Node]:
    """The coprocessors of the built-in display and the HDMI port's, which the boot loader leaves running. Each has its
    mailbox, the two IOMMUs in front of it and its display, and the register it says its need of memory's bandwidth in.
    An IOMMU's stream comes with the addresses there are for it. The HDMI port's has a PHY, the crossbar that connects
    the two, and pins. The panel is there if `described`."""

    def stream(unit: int, number: int) -> bytes:
        return cells(unit, number) + wide(0, 0xFC000000)

    def units(addresses: tuple[int, int], line: int, domain: str, phandles: tuple[int, int]) -> list[Node]:
        return [
            Node(
                f"iommu@{address:x}",
                compatible="apple,t6000-dart",
                reg=wide(address, 0x4000),
                interrupts=interrupt(line),
                power_domains=DOMAINS[domain],
                phandle=phandle,
                more={"#iommu-cells": 5},
            )
            for address, phandle in zip(addresses, phandles, strict=True)
        ]

    def processor(
        base: int,
        kind: str,
        domain: str,
        phandles: tuple[int, int, int, int],
        scratch: int,
        *parts: Node,
        **more: object,
    ) -> Node:
        own, box, unit, own_unit = phandles
        return Node(
            f"dcp@{base + 0x1C00000:x}",
            Node("piodma", iommus=stream(unit, 4)),
            *parts,
            compatible=[f"apple,t6000-{kind}", f"apple,{kind}"],
            reg=wide(base + 0x1C00000, 0x4000, base, 0x3000000, base + 0x1320000, 0x4000)
            + wide(base + 0x1344000, 0x4000, base + 0x1800000, 0x800000),
            reg_names=["coproc", "disp-0", "disp-1", "disp-2", "disp-3"],
            mboxes=box,
            iommus=stream(own_unit, 0),
            power_domains=DOMAINS[domain],
            resets=DOMAINS[domain],
            clocks=DISPLAY_CLOCK,
            phandle=own,
            more={
                "apple,bw-scratch": cells(DISPLAY_MANAGER, 0, 4, scratch),
                "apple,firmware-compat": cells(13, 5, 0),
                "#address-cells": 2,
                "#size-cells": 2,
            }
            | {name.replace("_", "-").replace("apple-", "apple,"): value for name, value in more.items()},
        )

    return [
        *units((0x38B304000, 0x38B30C000), 0x335, "disp0_cpu0", (DISPLAY_UNIT, DISPLAY_PROCESSOR_UNIT)),
        mailbox(0x38BC08000, 0x34A, DISPLAY_MAILBOX, power_domains=DOMAINS["disp0_cpu0"]),
        Node(
            "power-management@28e3d0000",
            reg=wide(0x28E3D0000, 0x4000),
            reg_names="dcp-fw-pmgr",
            phandle=DISPLAY_MANAGER,
            more={"#apple,bw-scratch-cells": 3},
        ),
        processor(
            0x38A000000,
            "dcp",
            "disp0_cpu0",
            (DISPLAY_PROCESSOR, DISPLAY_MAILBOX, DISPLAY_UNIT, DISPLAY_PROCESSOR_UNIT),
            0x988,
            *([Node("panel", compatible="apple,panel-j316", width_mm=346, height_mm=223)] if described else []),
            apple_notch_height=NOTCH_HEIGHT,
        ),
        Node(
            "display-subsystem",
            compatible="apple,display-subsystem",
            iommus=stream(DISPLAY_UNIT, 0) + stream(HDMI_UNIT, 0),
        ),
        *units((0x289304000, 0x28930C000), 0x369, "dispext0_cpu0", (HDMI_UNIT, HDMI_PROCESSOR_UNIT)),
        mailbox(0x289C08000, 0x37E, HDMI_MAILBOX, power_domains=DOMAINS["dispext0_cpu0"]),
        processor(
            0x288000000,
            "dcpext",
            "dispext0_cpu0",
            (HDMI_PROCESSOR, HDMI_MAILBOX, HDMI_UNIT, HDMI_PROCESSOR_UNIT),
            0x990,
            apple_connector_type="HDMI-A",
            apple_dptx_phy=3,
            hdmi_hpd_gpios=cells(NUB_PINS, 15, 0),
            hdmi_pwren_gpios=cells(SMC_PINS, 0x17, 0),
            dp2hdmi_pwren_gpios=cells(SMC_PINS, 0x06, 0),
            phys=cells(HDMI_PHY, 6),
            phy_names="dp-phy",
            mux_controls=cells(HDMI_CROSSBAR, 0),
            mux_control_names="dp-xbar",
            mux_index=0,
        ),
        phy(0x1300000000, "atc3_usb", HDMI_PHY),
        Node(
            "mux@130304c000",
            compatible="apple,t6000-display-crossbar",
            reg=wide(0x130304C000, 0x4000),
            power_domains=DOMAINS["atc3_usb"],
            phandle=HDMI_CROSSBAR,
            more={"#mux-control-cells": 1},
        ),
    ]


def sound() -> list[Node]:
    """The headphone jack: its codec, the sound ports, and their DMA controller, clocks and IOMMUs. The speakers'
    amplifiers. And the processor the microphones are behind, with its mailbox, IOMMU and the DMA controller beside
    it."""

    def unit(address: int, line: int, phandle: int, **more: object) -> Node:
        return Node(
            f"iommu@{address:x}",
            compatible="apple,t6000-dart",
            reg=wide(address, 0x4000),
            interrupts=interrupt(line),
            phandle=phandle,
            more={"#iommu-cells": 1},
            **more,
        )

    def mover(address: int, line: int, output: int, phandle: int, iommus: bytes, **more: object) -> Node:
        wired = [cells(AIC) + interrupt(line) if index == output else cells(0) for index in range(4)]
        return Node(
            f"dma-controller@{address:x}",
            compatible=["apple,t6000-admac", "apple,admac"],
            reg=wide(address, 0x34000),
            interrupts_extended=b"".join(wired),
            iommus=iommus,
            dma_channels=16,
            phandle=phandle,
            more={"#dma-cells": 1},
            **more,
        )

    def amplifier(address: int, name: str, place: int) -> Node:
        return Node(
            f"codec@{address:x}",
            compatible=["ti,sn012776", "ti,tas2764"],
            reg=address,
            shutdown_gpios=cells(PINS, 178, 0),
            sound_name_prefix=name,
            interrupts_extended=cells(PINS, 179, LEVEL_LOW),
            more={"ti,imon-slot-no": place * 4, "ti,vmon-slot-no": place * 4 + 2},
        )

    def amplifiers(address: int, line: int, pins: int, domain: str, *each: Node) -> Node:
        return Node(
            f"i2c@{address:x}",
            *each,
            compatible=["apple,t6000-i2c", "apple,i2c"],
            reg=wide(address, 0x4000),
            interrupts=interrupt(line),
            clocks=CLOCK,
            pinctrl_0=pins,
            pinctrl_names="default",
            power_domains=DOMAINS[domain],
            more={"#address-cells": 1, "#size-cells": 0},
        )

    processor = DOMAINS["sio_cpu"]
    return [
        amplifiers(
            0x39B044000,
            0x460,
            SPEAKER_BUS_PINS[0],
            "i2c1",
            amplifier(0x3A, "Left Tweeter", 2),
            amplifier(0x38, "Left Woofer 1", 0),
            amplifier(0x39, "Left Woofer 2", 4),
        ),
        amplifiers(
            0x39B04C000,
            0x462,
            SPEAKER_BUS_PINS[1],
            "i2c3",
            amplifier(0x3D, "Right Tweeter", 3),
            amplifier(0x3B, "Right Woofer 1", 1),
            amplifier(0x3C, "Right Woofer 2", 5),
        ),
        Node(
            "clock-controller@28e03c000",
            compatible=["apple,t6000-nco", "apple,nco"],
            reg=wide(0x28E03C000, 0x14000),
            clocks=SOUND_CLOCK,
            phandle=SOUND_CLOCKS,
            more={"#clock-cells": 1},
        ),
        unit(0x39B004000, 0x46A, SOUND_UNITS[0], power_domains=processor),
        unit(0x39B008000, 0x46A, SOUND_UNITS[1], power_domains=processor),
        mover(
            0x39B400000,
            0x45E,
            1,
            SOUND_DMA,
            cells(SOUND_UNITS[0], 2, SOUND_UNITS[1], 2),
            power_domains=DOMAINS["sio_adma"],
            resets=DOMAINS["audio_p"],
        ),
        Node(
            "mca@39b600000",
            compatible=["apple,t6000-mca", "apple,mca"],
            reg=wide(0x39B600000, 0x10000, 0x39B500000, 0x20000),
            clocks=b"".join(cells(SOUND_CLOCKS, port) for port in range(4)),
            dmas=b"".join(cells(SOUND_DMA, channel) for channel in range(16)),
            interrupts=b"".join(interrupt(0x457 + port) for port in range(4)),
            power_domains=cells(*(DOMAINS[name] for name in ("audio_p", "mca0", "mca1", "mca2", "mca3"))),
            resets=DOMAINS["audio_p"],
        ),
        Node(
            "i2c@39b048000",
            Node(
                "codec@4b",
                compatible="cirrus,cs42l84",
                reg=0x4B,
                reset_gpios=cells(NUB_PINS, 4, 0),
                interrupts_extended=cells(PINS, 180, LEVEL_LOW),
            ),
            compatible=["apple,t6000-i2c", "apple,i2c"],
            reg=wide(0x39B048000, 0x4000),
            interrupts=interrupt(0x461),
            clocks=CLOCK,
            pinctrl_0=SOUND_BUS_PINS,
            pinctrl_names="default",
            power_domains=DOMAINS["i2c2"],
            more={"#address-cells": 1, "#size-cells": 0},
        ),
        mailbox(0x293408000, 0x246, ALWAYS_ON_MAILBOX),
        unit(0x293808000, 0x255, ALWAYS_ON_UNIT),
        mover(0x293980000, 0x258, 2, ALWAYS_ON_DMA, cells(ALWAYS_ON_UNIT, 7)),
        Node(
            "aop@293c00000",
            Node("audio", compatible=["apple,t6000-aop-audio", "apple,aop-audio"], dmas=cells(ALWAYS_ON_DMA, 1)),
            compatible="apple,t6000-aop",
            reg=wide(0x293C00000, 0x250000, 0x293400000, 0x6C000),
            mboxes=ALWAYS_ON_MAILBOX,
            iommus=cells(ALWAYS_ON_UNIT, 0),
        ),
    ]


# The slot of the board's PCIe host whose USB controller is behind the modeled USB-C port instead, where the kernel
# does not see it, and the board's wired line it interrupts with.
PORT_SLOT = 31
PORT_LINE = 3 + PORT_SLOT % 4

PORT_CHIP_PIN = 174


def usb_port() -> list[Node]:
    """The first USB-C port: the chip that runs it, its USB controller and the PHY between the controller and the
    plug."""

    def end(port: int, phandle: int, other: int) -> Node:
        return Node(f"port@{port}", Node("endpoint", phandle=phandle, remote_endpoint=other), reg=port)

    graph = {"#address-cells": 1, "#size-cells": 0}
    return [
        Node(
            "i2c@39b040000",
            Node(
                "usb-pd@38",
                Node(
                    "connector",
                    Node("ports", end(0, PORT_CONNECTOR, PORT_CONTROLLER), more=graph),
                    compatible="usb-c-connector",
                    label="USB-C Left Back",
                ),
                compatible="apple,cd321x",
                reg=0x38,
                interrupts_extended=cells(PINS, PORT_CHIP_PIN, LEVEL_LOW),
                interrupt_names="irq",
            ),
            compatible=["apple,t6000-i2c", "apple,i2c"],
            reg=wide(0x39B040000, 0x4000),
            interrupts=interrupt(0x45F),
            clocks=CLOCK,
            pinctrl_0=BUS_PINS,
            pinctrl_names="default",
            power_domains=DOMAINS["i2c0"],
            more=graph,
        ),
        Node(
            "usb@702280000",
            Node("ports", end(0, PORT_CONTROLLER, PORT_CONNECTOR), more=graph),
            compatible=["apple,t6000-dwc3", "apple,t8103-dwc3"],
            reg=wide(0x702280000, 0xCD00, 0x70228CD00, 0x3200),
            reg_names=["dwc3-core", "dwc3-apple"],
            interrupts=interrupt(WIRED_LINES + PORT_LINE),
            power_domains=DOMAINS["atc0_usb"],
            phys=cells(PORT_PHY, 4, PORT_PHY, 3),
            phy_names=["usb2-phy", "usb3-phy"],
        ),
        phy(0x700000000, "atc0_usb", PORT_PHY),
    ]


def board_pcie(iommu: bool) -> list[Node]:
    """The board's own PCIe host, and the frame its message interrupts go to."""
    return [
        Node(
            "messages@8020000",
            compatible="arm,gic-v2m-frame",
            msi_controller=True,
            reg=wide(0x8020000, 0x1000),
            phandle=MESSAGES,
        ),
        Node(
            "pcie@3f000000",
            compatible="pci-host-ecam-generic",
            reg=wide(0x3F000000, 0x1000000),
            bus_range=cells(0, 15),
            # Short of the 64 KB at the end that the USB-C port's controller is in (tools/macmodel/usb.cpp).
            ranges=cells(0x02000000) + wide(0x10000000, 0x10000000, 0x2EFE0000),
            msi_map=cells(0, MESSAGES, 0, 0x10000),
            dma_coherent=True,
            more={"device_type": "pci", "#address-cells": 3, "#size-cells": 2}
            | ({"iommu-map": cells(0, IOMMU, 0, 0x10000)} if iommu else {}),
        ),
    ]


def storage() -> list[Node]:
    """The SSD, its coprocessor's mailbox, and the filter that says which memory the coprocessor may reach."""
    return [
        mailbox(0x38F408000, 0x42D, SSD_MAILBOX, power_domains=DOMAINS["ans2"]),
        Node(
            "sart@393c50000",
            compatible="apple,t6000-sart",
            reg=wide(0x393C50000, 0x10000),
            power_domains=DOMAINS["ans2"],
            phandle=SSD_FILTER,
        ),
        Node(
            "nvme@393cc0000",
            compatible=["apple,t6000-nvme-ans2", "apple,nvme-ans2"],
            reg=wide(0x393CC0000, 0x40000, 0x38F400000, 0x4000),
            reg_names=["nvme", "ans"],
            interrupts=interrupt(0x64D),
            mboxes=SSD_MAILBOX,
            power_domains=cells(*(DOMAINS[name] for name in ("ans2", "apcie_st_sys", "apcie_st1_sys"))),
            power_domain_names=["ans", "apcie0", "apcie1"],
            resets=DOMAINS["ans2"],
            more={"apple,sart": SSD_FILTER},
        ),
    ]


# The SSD's blocks, and its partitions in the order a Mac with DesktopOS has them: what is before those that may be
# written, those, and what is after. Each has a name, a type and how many blocks, of which a system slot has what the
# system volume needs. macOS names none of the partitions it makes with a type of DesktopOS's. The EFI system partition
# is the size of the 16-inch laptop's.
DISK_BLOCK = 4096
DISK_FIRST = 6
EFI_BLOCKS = 73461
BEFORE_OURS = [
    ("iBootSystemContainer", gpt.GPT_TYPE_APPLE_BOOT, 1024),
    ("Container", gpt.GPT_TYPE_APPLE_APFS, 4096),
]
OURS = [
    ("EFI - MODEL", gpt.GPT_TYPE_ESP, EFI_BLOCKS),
    ("", gpt.GPT_TYPE_SYSTEM, 0),
    ("", gpt.GPT_TYPE_SYSTEM, 0),
    ("", gpt.GPT_TYPE_VOLUME, 1024),
]
# macOS's diskutil makes a booter behind a partition of a type it does not know, out of that partition's length.
AFTER_OURS = [("", gpt.GPT_TYPE_APPLE_BOOTER, 1024), ("RecoveryOSContainer", gpt.GPT_TYPE_APPLE_RECOVERY, 1024)]

# What the EFI system partition holds before an install: a file of the first stage's, which nothing may change.
FIRST_STAGE = "/m1n1/boot.bin"


def disk(system: str, output: str) -> tuple[int, int, int]:
    """Writes the SSD's contents: Apple's partitions, filled with a pattern, and between them DesktopOS's, the first of
    whose system slots has the one partition of the disk image `system`. Returns its size, and the first block and the
    blocks of what may be written."""
    with open(system, "rb") as source:
        record = source.read(gpt.SECTOR_SIZE)
        start, sectors = struct.unpack_from("<2I", record, 446 + 8)
        source.seek(start * gpt.SECTOR_SIZE)
        contents = source.read(sectors * gpt.SECTOR_SIZE)

    entries = bytearray(gpt.GPT_ENTRY_COUNT * gpt.GPT_ENTRY_SIZE)
    entry_blocks = len(entries) // DISK_BLOCK
    placed = []
    at = DISK_FIRST
    for index, (name, kind, blocks) in enumerate([*BEFORE_OURS, *OURS, *AFTER_OURS]):
        blocks = blocks or align(len(contents), DISK_BLOCK) // DISK_BLOCK
        entry = gpt.gpt_entry(kind, gpt.stable_guid("mac-model", str(index)), at, at + blocks - 1, name)
        entries[index * gpt.GPT_ENTRY_SIZE : (index + 1) * gpt.GPT_ENTRY_SIZE] = entry
        placed.append((at, blocks))
        at += blocks
    ours = placed[len(BEFORE_OURS) : -len(AFTER_OURS)]
    size = align((at + entry_blocks + 1) * DISK_BLOCK, MEGABYTES_2)
    last = size // DISK_BLOCK - 1

    def header(own: int, other: int, array: int) -> bytes:
        usable = (DISK_FIRST, last - entry_blocks - 1)
        return gpt.gpt_header(own, other, array, *usable, gpt.stable_guid("mac-model", "disk"), bytes(entries))

    with open(output, "wb") as target:
        target.truncate(size)
        target.write(gpt.partitions([(1, last, gpt.PARTITION_TYPE_PROTECTIVE, False)]))
        target.seek(DISK_BLOCK)
        target.write(header(1, last, 2))
        target.seek(2 * DISK_BLOCK)
        target.write(entries)
        for first, blocks in placed:
            if (first, blocks) not in ours:
                target.seek(first * DISK_BLOCK)
                target.write(b"macOS's " * (blocks * DISK_BLOCK // 8))
        target.seek(ours[1][0] * DISK_BLOCK)
        target.write(contents)
        target.seek((last - entry_blocks) * DISK_BLOCK)
        target.write(entries)
        target.write(header(last, 1, last - entry_blocks))

    efi = mkfatimage.Volume(output, ours[0][0] * DISK_BLOCK, "EFI", "4d6f646c")
    efi.format(ours[0][1], DISK_BLOCK)
    efi.write(FIRST_STAGE, b"The first stage's.\n")
    return size, ours[0][0], ours[-1][0] + ours[-1][1] - ours[0][0]


def devicetree(
    memory: int,
    tree_at: int,
    ramdisk: tuple[int, int],
    arguments: str,
    iommu: bool,
    own_pcie: bool,
    screen: int,
    described: bool,
    ssd: bool,
) -> bytes:
    """What m1n1 would hand the kernel: Linux's tree for an M1 Pro, as far as the system reads it, with the board's
    devices among the Mac's, its IOMMU in front of PCIe if `iommu`, or the Mac's PCIe host in place of its own if
    `own_pcie`, a display, keyboard, touchpad and sound if the screen's pixels are anywhere, what the display's panel is
    if `described`, and its SSD if `ssd`."""
    processors = [
        Node(
            f"cpu@{affinity:x}",
            compatible="apple," + core,
            reg=wide(affinity),
            enable_method="spin-table",
            cpu_release_addr=wide(MEMORY_BASE + index * 8),
            capacity_dmips_mhz=capacity,
            operating_points_v2=SPEEDS + bool(cluster),
            performance_domains=CLUSTERS + cluster,
            more={"device_type": "cpu"},
        )
        for index, (affinity, core, capacity, cluster) in enumerate(PROCESSORS)
    ]
    speeds = [
        Node(
            f"opp-table-{number}",
            *(
                Node(
                    f"opp{level:02}",
                    opp_hz=wide(megahertz * 1000000),
                    opp_level=level,
                    **({"turbo_mode": True} if level > len(table) - boosted else {}),
                )
                for level, megahertz in enumerate(table, 1)
            ),
            compatible="operating-points-v2",
            phandle=SPEEDS + number,
        )
        for number, (table, boosted) in enumerate(SPEED_TABLES)
    ]
    transports = [
        Node(
            f"virtio@{0xA000000 + index * 0x200:x}",
            compatible="virtio,mmio",
            reg=wide(0xA000000 + index * 0x200, 0x200),
            interrupts=interrupt(WIRED_LINES + 16 + index),
            dma_coherent=True,
        )
        for index in range(32)
    ]
    units = [
        Node(
            "iommu@9050000",
            compatible="arm,smmu-v3",
            reg=wide(0x9050000, 0x20000),
            interrupts=b"".join(interrupt(WIRED_LINES + line) for line in range(74, 78)),
            interrupt_names=["eventq", "priq", "cmdq-sync", "gerror"],
            dma_coherent=True,
            phandle=IOMMU,
            more={"#iommu-cells": 1},
        )
    ]
    screens = [
        Node(
            "framebuffer@0",
            compatible=["apple,simple-framebuffer", "simple-framebuffer"],
            reg=wide(screen, SCREEN_STRIDE * SCREEN_HEIGHT),
            width=SCREEN_WIDTH,
            height=SCREEN_HEIGHT,
            stride=SCREEN_STRIDE,
            format="x2r10g10b10",
        )
    ]
    address_cells = {"#address-cells": 2, "#size-cells": 2}
    soc = Node(
        "soc",
        Node(
            "interrupt-controller@28e100000",
            compatible=["apple,t6000-aic", "apple,aic2"],
            interrupt_controller=True,
            reg=wide(0x28E100000, 0xC000, 0x28E10C000, 4),
            reg_names=["core", "event"],
            phandle=AIC,
            more={"#interrupt-cells": 4},
        ),
        Node(
            "watchdog@2922b0000",
            compatible=["apple,t6000-wdt", "apple,wdt"],
            reg=wide(0x2922B0000, 0x4000),
            interrupts=interrupt(631),
        ),
        Node(
            "serial@39b200000",
            compatible="apple,s5l-uart",
            reg=wide(0x39B200000, 0x1000),
            reg_io_width=4,
            interrupts=interrupt(1097),
            status="okay",
        ),
        *(
            Node(
                f"cpufreq@{0x210E20000 + cluster * 0x1000000:x}",
                compatible=["apple,t6000-cluster-cpufreq", "apple,t8103-cluster-cpufreq", "apple,cluster-cpufreq"],
                reg=wide(0x210E20000 + cluster * 0x1000000, 0x1000),
                phandle=CLUSTERS + cluster,
                more={"#performance-domain-cells": 0},
            )
            for cluster in range(3)
        ),
        *keyboard(bool(screen)),
        *controller(),
        *(storage() if ssd else []),
        *(display(described) if screen else []),
        *(sound() if screen else []),
        *(pcie() if own_pcie else []),
        *(usb_port() if has_usb_port(iommu, own_pcie) else []),
        # The rest is the board's.
        *transports,
        *(units if iommu else []),
        *([] if own_pcie else board_pcie(iommu)),
        compatible="simple-bus",
        ranges=True,
        nonposted_mmio=True,
        more=address_cells,
    )
    root = Node(
        "",
        Node("aliases", serial0="/soc/serial@39b200000"),
        Node(
            "chosen",
            *(screens if screen else []),
            ranges=True,
            stdout_path="serial0",
            bootargs=arguments,
            kaslr_seed=os.urandom(8),
            rng_seed=os.urandom(32),
            more={
                "linux,initrd-start": wide(ramdisk[0]),
                "linux,initrd-end": wide(ramdisk[0] + ramdisk[1]),
            }
            | address_cells,
        ),
        Node("cpus", *processors, more={"#address-cells": 2, "#size-cells": 0}),
        *speeds,
        Node(f"memory@{MEMORY_BASE:x}", reg=wide(MEMORY_BASE, memory), more={"device_type": "memory"}),
        Node(
            "timer",
            compatible="arm,armv8-timer",
            interrupt_names=["phys", "virt", "hyp-phys", "hyp-virt"],
            interrupts=b"".join(interrupt(number, AIC_FIQ) for number in (2, 3, 0, 1)),
        ),
        Node("clock-ref", compatible="fixed-clock", clock_frequency=24000000, phandle=CLOCK, more={"#clock-cells": 0}),
        Node(
            "clock-disp0",
            compatible="fixed-clock",
            clock_frequency=237333328,
            phandle=DISPLAY_CLOCK,
            more={"#clock-cells": 0},
        ),
        Node(
            "clock-ref-nco",
            compatible="fixed-clock",
            clock_frequency=1068000000,
            phandle=SOUND_CLOCK,
            more={"#clock-cells": 0},
        ),
        soc,
        compatible=["apple,j316s", "apple,t6000", "apple,arm-platform"],
        model="Apple MacBook Pro (16-inch, M1 Pro, 2021)",
        interrupt_parent=AIC,
        more=address_cells,
    )
    # m1n1 reserves what it passes, the tree with room to spare after it.
    return flatten(root, [(MEMORY_BASE, LOADER_SIZE), (tree_at, TREE_SIZE), ramdisk])


def align(value: int, alignment: int) -> int:
    return (value + alignment - 1) // alignment * alignment


def take(command: list[str], option: str) -> str:
    """Removes an option from the command and returns its value."""
    at = command.index(option)
    value = command[at + 1]
    del command[at : at + 2]
    return value


def take_nvme(command: list[str]) -> str | None:
    """Removes the NVMe controller and its drive from the command and returns the drive's file, or None without one."""
    device = next((word for word in command if word.startswith("nvme,")), None)
    if not device:
        return None
    name = dict(part.split("=", 1) for part in device.split(",")[1:])["drive"]
    drive = next(word for word in command if word.startswith("if=none") and f"id={name}," in word + ",")
    for word in (device, drive):
        at = command.index(word)
        del command[at - 1 : at + 1]
    return dict(part.split("=", 1) for part in drive.split(","))["file"]


def has_usb_port(iommu: bool, own_pcie: bool) -> bool:
    """Whether the first USB controller is behind a USB-C port, rather than with the others: not with the board's IOMMU,
    which would refuse a device the kernel has not told it of."""
    return not iommu and not own_pcie


def remove_usb(command: list[str]) -> None:
    """Removes the USB controllers, which are on the board's PCIe host, and what is plugged into them."""
    for at in reversed(range(len(command) - 1)):
        if command[at] == "-device" and command[at + 1].startswith(("qemu-xhci", "usb-")):
            del command[at : at + 2]


def megabytes(size: str) -> int:
    """QEMU's -m, whose plain number is in megabytes."""
    unit = {"M": 1, "G": 1024}.get(size[-1].upper())
    return int(size[:-1]) * unit if unit else int(size)


def screen_address(memory: int) -> int:
    return MEMORY_BASE + memory - SCREEN_MEMORY


def build(output: str) -> None:
    """Compiles the monitor, which takes less time than asking whether it needs to be."""
    target = "--target=aarch64-none-elf"
    options = [
        *("-ffreestanding", "-fno-builtin", "-fno-exceptions", "-fno-rtti", "-fno-stack-protector"),
        *("-mgeneral-regs-only", "-mstrict-align", "-mno-outline-atomics"),
        *("-std=c++23", "-O2", "-Wall", "-Wextra", "-Werror"),
    ]
    with tempfile.TemporaryDirectory(prefix="desktop-macmodel-") as work:

        def run(tool: str, *arguments: str) -> None:
            subprocess.run([os.path.join(TOOLCHAIN, tool), *arguments], check=True, cwd=work)

        parts = (
            "monitor",
            "power",
            "input",
            "coprocessor",
            "storage",
            "smc",
            "powerchip",
            "dart",
            "pcie",
            "processors",
        )
        parts += ("usb", "display", "phy", "hdmi", "i2c", "rings", "admac", "sound", "speakers", "alwayson")
        for name in parts:
            run("clang++", target, *options, "-c", os.path.join(SOURCES, name + ".cpp"), "-o", name + ".o")
        run("clang", target, "-c", os.path.join(SOURCES, "monitor.S"), "-o", "entry.o")
        objects = [name + ".o" for name in parts]
        run("ld.lld", "-T", os.path.join(SOURCES, "monitor.ld"), "entry.o", *objects, "-o", "monitor.elf")
        run("llvm-objcopy", "-O", "binary", "monitor.elf", os.path.abspath(output))


def convert(
    command: list[str],
    directory: str,
    panel: bool,
    own_pcie: bool = False,
    monitor: bool = False,
    wide: bool = False,
) -> list[str]:
    """The virt board's command, complete with its -append, made to boot the same media on the model. With `panel` it
    has the Mac's own screen in place of the board's virtio GPU, its keyboard and touchpad in place of the USB keyboard,
    and its SSD in place of an NVMe disk, if the board has one. With `own_pcie` it has the Mac's PCIe host and IOMMUs
    in place of the board's host and the USB controllers there. With `monitor` there is one in the HDMI port, which is
    among what comes with `panel`. With `wide` the devicetree describes the panel, whose driver then takes it for
    the Display P3 one it is."""
    build(os.path.join(directory, MONITOR))

    command = list(command)
    kernel = take(command, "-kernel")
    ramdisk = take(command, "-initrd")
    arguments = take(command, "-append")
    memory = megabytes(take(command, "-m")) * 0x100000
    screen = 0
    usable = memory
    if panel:
        for replaced in ("virtio-gpu", "usb-kbd"):
            at = next(index for index, word in enumerate(command) if word.startswith(replaced))
            del command[at - 1 : at + 1]
        usable -= SCREEN_MEMORY
        screen = screen_address(memory)
    ssd = take_nvme(command) if panel else None
    disk_size, first_writable, writable = (0, 0, 0)
    if ssd:
        disk_size, first_writable, writable = disk(os.path.join(directory, ssd), os.path.join(directory, DISK))
    if own_pcie:
        remove_usb(command)
    iommu = ",iommu=smmuv3" if ",iommu=smmuv3" in command[command.index("-M") + 1] else ""
    if has_usb_port(bool(iommu), own_pcie):
        at = next(index for index, word in enumerate(command) if word.startswith("qemu-xhci,"))
        command[at] += f",addr={PORT_SLOT:#x}"

    with open(os.path.join(directory, kernel), "rb") as image:
        header = image.read(64)
    kernel_size = struct.unpack_from("<Q", header, 16)[0]
    kernel_at = MEMORY_BASE + KERNEL_OFFSET
    tree_at = align(kernel_at + kernel_size, MEGABYTES_2)
    ramdisk_at = tree_at + MEGABYTES_2
    ramdisk_size = os.path.getsize(os.path.join(directory, ramdisk))
    if ramdisk_at + ramdisk_size > MEMORY_BASE + usable:
        raise SystemExit("The ramdisk does not fit in the model's memory; give it more with --memory.")

    with open(os.path.join(directory, DEVICETREE), "wb") as output:
        ramdisk_range = (ramdisk_at, ramdisk_size)
        output.write(
            devicetree(usable, tree_at, ramdisk_range, arguments, bool(iommu), own_pcie, screen, wide, bool(ssd))
        )

    # The SSD's contents are after the memory the Mac has.
    disk_at = MEMORY_BASE + memory
    with open(os.path.join(directory, PARAMETERS), "wb") as output:
        described = (memory + disk_size, kernel_at, tree_at, MEMORY_BASE, len(PROCESSORS))
        disk_described = (disk_at, disk_size, first_writable, writable)
        output.write(
            PARAMETERS_MAGIC + struct.pack("<12Q", *described, *disk_described, int(time.time()), screen, monitor)
        )

    # EL2 is the monitor's, and message interrupts go through the GICv2m frame, which the Mac's interrupt controller can
    # stand behind as the ITS cannot. The configuration space and window PCIe has below 4 GB stay where they are
    # wherever memory is.
    command[command.index("-M") + 1] = (
        "virt,gic-version=3,virtualization=on,msi=gicv2m,highmem-ecam=off,highmem-mmio=off" + iommu
    )
    command[command.index("-cpu") + 1] = "cortex-a72"
    command[command.index("-smp") + 1] = str(len(PROCESSORS))

    placed = [(kernel, kernel_at), (DEVICETREE, tree_at), (ramdisk, ramdisk_at), (PARAMETERS, PARAMETERS_ADDRESS)]
    if ssd:
        placed.append((DISK, disk_at))
    return [
        *command,
        "-bios",
        MONITOR,
        "-m",
        f"{BOARD_MEMORY},slots=1,maxmem=1100G",
        "-object",
        f"memory-backend-ram,id=mac,size={memory + disk_size}",
        "-device",
        f"pc-dimm,memdev=mac,addr={MEMORY_BASE:#x}",
        *(
            word
            for name, address in placed
            for word in ("-device", f"loader,file={name},addr={address:#x},force-raw=on")
        ),
    ]


# What reaches the modeled keyboard and touchpad: lines written to the board's serial port, laid out as README.md says.

# The usage of each key on the HID keyboard page, by its name in QEMU.
USAGES = (
    {letter: 4 + index for index, letter in enumerate("abcdefghijklmnopqrstuvwxyz")}
    | {digit: 30 + index for index, digit in enumerate("1234567890")}
    | {f"f{number}": 57 + number for number in range(1, 13)}
    | {"ret": 40, "esc": 41, "backspace": 42, "tab": 43, "spc": 44, "minus": 45, "equal": 46, "bracket_left": 47}
    | {"bracket_right": 48, "backslash": 49, "semicolon": 51, "apostrophe": 52, "grave_accent": 53, "comma": 54}
    | {"dot": 55, "slash": 56, "caps_lock": 57, "right": 79, "left": 80, "down": 81, "up": 82}
)
MODIFIERS = {name: index for index, name in enumerate(["ctrl", "shift", "alt", "meta_l", "ctrl_r", "shift_r", "alt_r"])}

# The touchpad's surface in hundredths of a millimeter, which are its units, with the origin in its middle.
TOUCHPAD_WIDTH, TOUCHPAD_HEIGHT = 16000, 10000


def report(device: int, body: bytes) -> bytes:
    return f"~{device:02x}{body.hex()}\n".encode()


def key_report(held: set[str]) -> bytes:
    """The keyboard with these keys down. A KeyError is a key it does not have."""
    modifiers = sum(1 << MODIFIERS[name] for name in held if name in MODIFIERS)
    keys = sorted(USAGES[name] for name in held - {"fn"} if name not in MODIFIERS)[:6]
    return report(1, bytes([1, modifiers, 0, *keys, *[0] * (6 - len(keys)), 2 * ("fn" in held)]))


def touch_report(fingers: list[tuple[int, int]], button: bool) -> bytes:
    """The touchpad with fingers at these places, in hundredths of a millimeter from its top left corner."""
    header = bytearray(48)
    header[0], header[31] = 2, button
    contacts = b"".join(
        struct.pack("<2x2h10xH12x", x - TOUCHPAD_WIDTH // 2, TOUCHPAD_HEIGHT // 2 - y, 500) for x, y in fingers
    )
    return report(2, bytes(header) + contacts)


def key_change(name: str, value: int) -> bytes:
    """One of the SMC's keys taking another value."""
    return report(3, name.encode() + value.to_bytes(4, "big"))


def notice(what: int) -> bytes:
    """The SMC saying that something happened, by the upper half of its message."""
    return report(4, what.to_bytes(4, "big"))


# What the chip that runs the USB-C port says with each of these in it: its status, and what the port carries.
PLUGS = {"out": (0, 0), "charger": (0x01, 0), "in": (0x01, 0x31), "flipped": (0x11, 0x31)}


def plug_change(name: str) -> bytes:
    """Something else in the USB-C port. What is on its USB controller stays there, and is reached while the plug is a
    device's."""
    return report(5, b"".join(value.to_bytes(4, "big") for value in PLUGS[name]))


def monitor_change(present: bool) -> bytes:
    """A monitor put into the HDMI port, or taken out."""
    return report(7, bytes([present]))


# What the speakers' amplifiers measure is silence from now on.
BREAK_SPEAKERS = report(8, b"\0")


# Has the model draw what is on the panel where the boot loader's picture was, and count that it has.
DRAW = report(6, b"\0")


def picture(pixels: bytes) -> bytes:
    """The panel's pixels, 10 bits a channel, as 8 bits each of red, green and blue."""
    whole = int.from_bytes(pixels, "little")
    rgb = bytearray(len(pixels) // 4 * 3)
    for channel, shift in enumerate((22, 12, 2)):
        rgb[channel::3] = (whole >> shift).to_bytes(len(pixels), "little")[::4]
    return bytes(rgb)
