"""Boot the ARM build on a stand-in for a MacBook Pro with an M1 Pro, for tools/run.py --mac.

QEMU has no model of one. tools/macmodel/monitor.cpp makes the virt board look like one to the kernel, and this puts
together what the monitor and the kernel are given: memory at 1 TB, as the Mac has it, holding the kernel, the ramdisk
and a devicetree, all placed as m1n1 places them. tools/macmodel/README.md says what is modeled and what is not."""

from __future__ import annotations

import os
import struct
import subprocess
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCES = os.path.join(ROOT, "tools", "macmodel")
TOOLCHAIN = os.path.join(ROOT, "build", "toolchain", "install", "bin")

# What a run writes beside the mode's media: the monitor, which QEMU runs as the board's firmware, and what it reads.
MONITOR = "MacModel.bin"
DEVICETREE = "MacModel.dtb"
PARAMETERS = "MacModel.parameters"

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
MEGABYTES_2 = 0x200000

# The 16-inch model's panel, whose pixels are at the end of memory, past what the tree says the kernel may use.
SCREEN_WIDTH, SCREEN_HEIGHT = 3456, 2234
SCREEN_STRIDE = SCREEN_WIDTH * 4
SCREEN_MEMORY = 0x2000000

# An M1 Pro's processors: affinity, core name and relative capacity.
PROCESSORS = [(0x00000 + n, "icestorm", 714) for n in range(2)] + [
    (0x10000 | cluster << 8 | n, "firestorm", 1024) for cluster in (1, 2) for n in range(4)
]

# Interrupt specifiers: kind, die, number, flags. The board's wired line n is the Mac's kWiredLines + n; see
# monitor.cpp.
AIC_IRQ, AIC_FIQ = 0, 1
LEVEL_HIGH = 4
WIRED_LINES = 1024

AIC, MESSAGES, IOMMU = 1, 2, 3

# The built-in keyboard and touchpad, and what is between them and the processors, as in the tree of the 16-inch model.
# tools/macmodel/input.cpp has the registers.
CLOCK, PINS, NUB_PINS, SPI_PINS = 4, 5, 6, 7
KEYBOARD_ENABLE_PIN, KEYBOARD_INTERRUPT_PIN = 194, 6
LEVEL_LOW = 8

# Each power manager's registers, and its domains: where each is, its name, and those it needs. One that is always on
# is marked.
POWER_MANAGERS = [
    (
        0x28E080000,
        0x1C000,
        [
            (0x1D8, "afi", [], True),
            (0x118, "pms", [], True),
            (0x120, "gpio", ["pms", "sio"], False),
        ],
    ),
    (
        0x28E580000,
        0xC000,
        [
            (0x148, "afnc2_ioa", ["afi"], True),
            (0x150, "afnc2_ls", ["afnc2_ioa"], True),
            (0x160, "afnc2_lw1", ["afnc2_ls"], True),
            (0x180, "sio", ["afnc2_lw1"], False),
            (0x1E8, "spi_p", ["sio"], False),
            (0x208, "spi3", ["spi_p"], False),
        ],
    ),
    (0x292280000, 0x4000, [(0x80, "nub_gpio", [], True)]),
]
DOMAINS = {
    name: 16 + index for index, name in enumerate(name for _, _, domains in POWER_MANAGERS for _, name, _, _ in domains)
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
                    more={"#power-domain-cells": 0}
                    | ({"apple,always-on": True} if always else {})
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


def devicetree(memory: int, tree_at: int, ramdisk: tuple[int, int], arguments: str, iommu: bool, screen: int) -> bytes:
    """What m1n1 would hand the kernel: Linux's tree for an M1 Pro, as far as the system reads it, with the board's
    devices among the Mac's, its IOMMU in front of PCIe if `iommu`, and a screen, keyboard and touchpad if the screen's
    pixels are anywhere."""
    processors = [
        Node(
            f"cpu@{affinity:x}",
            compatible="apple," + core,
            reg=wide(affinity),
            enable_method="spin-table",
            cpu_release_addr=wide(MEMORY_BASE + index * 8),
            capacity_dmips_mhz=capacity,
            more={"device_type": "cpu"},
        )
        for index, (affinity, core, capacity) in enumerate(PROCESSORS)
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
        *keyboard(bool(screen)),
        # The rest is the board's.
        Node(
            "clock@9010000",
            compatible=["arm,pl031", "arm,primecell"],
            reg=wide(0x9010000, 0x1000),
            interrupts=interrupt(WIRED_LINES + 2),
        ),
        Node(
            "messages@8020000",
            compatible="arm,gic-v2m-frame",
            msi_controller=True,
            reg=wide(0x8020000, 0x1000),
            phandle=MESSAGES,
        ),
        *transports,
        *(units if iommu else []),
        Node(
            "pcie@3f000000",
            compatible="pci-host-ecam-generic",
            reg=wide(0x3F000000, 0x1000000),
            bus_range=cells(0, 15),
            ranges=cells(0x02000000) + wide(0x10000000, 0x10000000, 0x2EFF0000),
            msi_map=cells(0, MESSAGES, 0, 0x10000),
            dma_coherent=True,
            more={"device_type": "pci", "#address-cells": 3, "#size-cells": 2}
            | ({"iommu-map": cells(0, IOMMU, 0, 0x10000)} if iommu else {}),
        ),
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
        Node(f"memory@{MEMORY_BASE:x}", reg=wide(MEMORY_BASE, memory), more={"device_type": "memory"}),
        Node(
            "timer",
            compatible="arm,armv8-timer",
            interrupt_names=["phys", "virt", "hyp-phys", "hyp-virt"],
            interrupts=b"".join(interrupt(number, AIC_FIQ) for number in (2, 3, 0, 1)),
        ),
        Node("clock-ref", compatible="fixed-clock", clock_frequency=24000000, phandle=CLOCK, more={"#clock-cells": 0}),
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

        for name in ("monitor", "input"):
            run("clang++", target, *options, "-c", os.path.join(SOURCES, name + ".cpp"), "-o", name + ".o")
        run("clang", target, "-c", os.path.join(SOURCES, "monitor.S"), "-o", "entry.o")
        run("ld.lld", "-T", os.path.join(SOURCES, "monitor.ld"), "entry.o", "monitor.o", "input.o", "-o", "monitor.elf")
        run("llvm-objcopy", "-O", "binary", "monitor.elf", os.path.abspath(output))


def convert(command: list[str], directory: str, panel: bool) -> list[str]:
    """The virt board's command, complete with its -append, made to boot the same media on the model. With `panel` it
    has the Mac's own screen in place of the board's virtio GPU, and its keyboard and touchpad in place of the USB
    keyboard."""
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
    iommu = ",iommu=smmuv3" if ",iommu=smmuv3" in command[command.index("-M") + 1] else ""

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
        output.write(devicetree(usable, tree_at, (ramdisk_at, ramdisk_size), arguments, bool(iommu), screen))
    with open(os.path.join(directory, PARAMETERS), "wb") as output:
        output.write(PARAMETERS_MAGIC + struct.pack("<5Q", memory, kernel_at, tree_at, MEMORY_BASE, len(PROCESSORS)))

    # EL2 is the monitor's, and message interrupts go through the GICv2m frame, which the Mac's interrupt controller can
    # stand behind as the ITS cannot. The configuration space and window PCIe has below 4 GB stay where they are
    # wherever memory is.
    command[command.index("-M") + 1] = (
        "virt,gic-version=3,virtualization=on,msi=gicv2m,highmem-ecam=off,highmem-mmio=off" + iommu
    )
    command[command.index("-cpu") + 1] = "cortex-a72"
    command[command.index("-smp") + 1] = str(len(PROCESSORS))

    placed = [(kernel, kernel_at), (DEVICETREE, tree_at), (ramdisk, ramdisk_at), (PARAMETERS, PARAMETERS_ADDRESS)]
    return [
        *command,
        "-bios",
        MONITOR,
        "-m",
        f"{BOARD_MEMORY},slots=1,maxmem=1100G",
        "-object",
        f"memory-backend-ram,id=mac,size={memory}",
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


def picture(pixels: bytes) -> bytes:
    """The panel's pixels, 10 bits a channel, as 8 bits each of red, green and blue."""
    whole = int.from_bytes(pixels, "little")
    rgb = bytearray(len(pixels) // 4 * 3)
    for channel, shift in enumerate((22, 12, 2)):
        rgb[channel::3] = (whole >> shift).to_bytes(len(pixels), "little")[::4]
    return bytes(rgb)
