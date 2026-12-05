#!/usr/bin/env bash
#
# Surveys a laptop from Linux before DesktopOS is brought up on it: the firmware's ACPI tables and
# the UEFI variables Intel's wireless drivers and Cirrus's amplifier driver read, the processor's
# identification, hybrid topology, performance and idle states, model-specific registers, power
# limits and thermal zones, every PCI, USB, I2C, HID, SoundWire, WMI and ACPI device with its
# driver and the firmware Linux loaded for it, the sound codecs' registers as Linux left them, the
# panel's EDID and backlight, the sleep states, and at idle, where interrupts, wakeups and package
# C-state time go. The GPU, Wi-Fi and Bluetooth have scripts of their own
# (capture-intel-gpu-linux.sh, capture-wifi-linux.sh, capture-bluetooth-linux.sh).
#
#   sudo tools/capture-laptop-linux.sh [--suspend] [--keys] [--touchpad] [--all] [--platform]
#     [--idle] [--touchpad-i2c] [--s2idle-isolate] [--wake-sources] [--audio] [--round2]
#     [directory]
#
# Run it from a terminal in the desktop session, on battery, with nothing else running: it ends by
# measuring the idle machine for 30 seconds. Each option adds a step:
#   --suspend         suspends to idle (s2idle) for 30 seconds, the real-time clock waking it, with
#                     Linux's power-management debugging on, to record how deep the package went
#                     and the low-power constraints firmware listed.
#   --keys            records which device reports the brightness, volume and other special keys
#                     while you press them, with the keyboard controller's raw bytes and the ACPI
#                     events.
#   --touchpad        reads the touchpad's feature reports and records its raw input reports
#                     while you make gestures.
#   --all             all three.
#   --platform        reads the local APIC's mode and whether firmware locked it, whether PIT
#                     channel 2 counts, and the processor flags and timers Linux found. Quick, and
#                     needs nothing from you.
#   --idle            measures the idle machine for 30 seconds four times, about 3 minutes without
#                     touching it: with the screen on, the screen off, the deepest idle state
#                     disabled, and every state but polling and C1 disabled.
#   --touchpad-i2c    traces the touchpad's I2C traffic while its driver is unbound and bound
#                     again and while you touch it, under a minute, then reads the I2C
#                     controller's registers and input clock and the GPIO controllers' registers.
#   --s2idle-isolate  suspends to idle for 30 seconds four times, about 4 minutes without touching
#                     it: as it is, then with Bluetooth, then also Wi-Fi, then also the ISH and NPU
#                     taken from their drivers, recording the PMC's SLP_S0 and package C10
#                     residency and its low-power blockers each time.
#   --wake-sources    suspends to idle five times, a few minutes, for you to wake it with a key,
#                     the power button, the lid, the AC adapter and a USB device, recording what
#                     woke it. The real-time clock wakes it after 90 seconds if the source does not.
#   --audio           plays a test tone through the speakers, about a minute, recording the
#                     codec's and amplifiers' registers, SoundWire and the DSP firmware while it
#                     plays. Booted with snd_intel_dspcfg.dsp_driver=1 (legacy HD Audio), it
#                     records the HD Audio codecs instead and asks which HDMI device plays on a
#                     monitor on USB-C.
#   --round2          the last six.
# Suspend to RAM (deep, S3) is never used: the XPS 13 DX13260 never woke from it.
#
# --touchpad-i2c maps the I2C and GPIO controllers' registers, which a kernel built with
# CONFIG_IO_STRICT_DEVMEM (as Arch's is) refuses while their drivers hold them unless it was
# booted with iomem=relaxed; the refusal is recorded and the rest goes on.
#
# dmidecode, the USB and NVMe descriptions and the battery's description hold serial numbers, and
# --keys logs the keyboard's bytes while it runs; keep the capture within this work.
set -u

suspend=0
keys=0
touchpad=0
platform=0
idle_states=0
touchpad_i2c=0
s2idle_isolate=0
wake_sources=0
audio=0
directory=""
while [ $# -gt 0 ]; do
  case "$1" in
    --suspend) suspend=1 ;;
    --keys) keys=1 ;;
    --touchpad) touchpad=1 ;;
    --all) suspend=1; keys=1; touchpad=1 ;;
    --platform) platform=1 ;;
    --idle) idle_states=1 ;;
    --touchpad-i2c) touchpad_i2c=1 ;;
    --s2idle-isolate) s2idle_isolate=1 ;;
    --wake-sources) wake_sources=1 ;;
    --audio) audio=1 ;;
    --round2) platform=1; idle_states=1; touchpad_i2c=1; s2idle_isolate=1; wake_sources=1
              audio=1 ;;
    -h|--help) sed -n 3,56p "$0"; exit 0 ;;
    *) directory="$1" ;;
  esac
  shift
done

if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root: the ACPI tables, model-specific registers, debugfs and descriptors need it." >&2
  exit 1
fi

directory="${directory:-laptop-capture-$(date +%Y%m%d-%H%M%S)}"
mkdir -p "$directory"
cd "$directory" || exit 1
echo "Writing to $PWD"

debugfs=/sys/kernel/debug
[ -d "$debugfs/dri" ] || mount -t debugfs nodev "$debugfs" 2>/dev/null
tracing=/sys/kernel/tracing
[ -d "$tracing/events" ] || mount -t tracefs nodev "$tracing" 2>/dev/null
modprobe msr 2>/dev/null
modprobe i2c-dev 2>/dev/null

# Runs a command into a file, recording a failure in the file rather than stopping.
capture() {
  local file="$1"; shift
  mkdir -p "$(dirname "$file")"
  { echo "\$ $*"; "$@" 2>&1 || echo "(exit status $?)"; } > "$file"
}

have() {
  command -v "$1" > /dev/null
}

# Prints each readable file given as "path: value", one line per line of the file.
values() {
  grep -sH . "$@" 2>/dev/null
}

# Writes a line to the kernel log, and to the trace while one runs, and prints the kernel log from
# the last such line on.
marker() {
  echo "capture: $*" > /dev/kmsg
  if [ ${#traced[@]} -gt 0 ]; then
    echo "capture: $*" > "$tracing/trace_marker" 2>/dev/null
  fi
}
dmesg_since() {
  dmesg | awk -v line="capture: $1" 'index($0, line) { found = NR; buffer = "" } found { buffer = buffer $0 "\n" } END { printf "%s", buffer }'
}

# The user's session, for commands that talk to the compositor or the sound server.
as_user() {
  [ -n "${SUDO_USER:-}" ] || return 1
  sudo -u "$SUDO_USER" XDG_RUNTIME_DIR="/run/user/$(id -u "$SUDO_USER")" "$@"
}

# The compositor's control socket, as the desktop's user.
hyprland() {
  pgrep -x Hyprland > /dev/null && as_user hyprctl -i 0 "$@"
}

# Turns every display off or on. Hyprland reads its configuration in its own language or in Lua,
# and hyprctl's dispatch speaks the same one, evaluating hl.dispatch(<argument>) with Lua; the
# original form is tried first, and the Lua one when Hyprland rejects it.
hyprland_dpms() {
  local answer
  answer=$(hyprland dispatch dpms "$1" 2>&1)
  echo "$answer"
  case "$answer" in
    *"expected near"*|*"hl.dispatch"*)
      hyprland dispatch "hl.dsp.dpms({ action = \"$1\" })" 2>&1 ;;
  esac
}

# Writes a value to a sysfs, debugfs or tracefs file, keeping what the file held so that
# restore_knobs writes it back, the last change first. A file that refuses the value is left
# alone and the call fails.
knob_files=()
knob_values=()
set_knob() {
  local file="$1" value="$2" previous
  previous=$(cat "$file" 2>/dev/null) || return 1
  # Until tracing first runs, buffer_size_kb reads "7 (expanded: 1408)": 1408 is its size in use.
  case "$previous" in
    *"(expanded: "*) previous=${previous##*expanded: }; previous=${previous%%)*} ;;
  esac
  previous=${previous%%[[:space:]]*}
  { echo "$value" > "$file"; } 2>/dev/null || return 1
  knob_files+=("$file")
  knob_values+=("$previous")
}
restore_knobs() {
  local i
  for ((i = ${#knob_files[@]} - 1; i >= 0; i--)); do
    { echo "${knob_values[i]}" > "${knob_files[i]}"; } 2>/dev/null
  done
  knob_files=()
  knob_values=()
}

# Turns on the dynamic debug messages a query matches, such as "module snd_sof" or
# "file drivers/soundwire/*"; dyndbg_off turns them off again.
dyndbg_control=$debugfs/dynamic_debug/control
[ -w "$dyndbg_control" ] || dyndbg_control=/proc/dynamic_debug/control
dyndbg_queries=()
dyndbg_on() {
  { echo "$1 +p" > "$dyndbg_control"; } 2>/dev/null || return 1
  dyndbg_queries+=("$1")
}
dyndbg_off() {
  local query
  for query in "${dyndbg_queries[@]}"; do
    { echo "$query -p" > "$dyndbg_control"; } 2>/dev/null
  done
  dyndbg_queries=()
}

# Takes a device from its driver (a directory under /sys/bus/*/drivers), keeping it as
# "driver|device" so that rebind binds it again, the last taken first.
unbound=()
unbind() {
  local driver="$1" device="$2"
  if [ ! -e "$driver/$device" ]; then
    echo "$device is not bound to $(basename "$driver")."
    return 1
  fi
  if { echo "$device" > "$driver/unbind"; } 2>/dev/null; then
    unbound+=("$driver|$device")
    echo "Unbound $device from $(basename "$driver")."
  else
    echo "Could not unbind $device from $(basename "$driver")."
    return 1
  fi
}
rebind() {
  local i driver device message
  for ((i = ${#unbound[@]} - 1; i >= 0; i--)); do
    driver=${unbound[i]%%|*}
    device=${unbound[i]#*|}
    if { echo "$device" > "$driver/bind"; } 2>/dev/null; then
      echo "Bound $device to $(basename "$driver") again."
    else
      message="Could not bind $device to $(basename "$driver") again: echo $device | sudo tee $driver/bind"
      echo "$message"
      [ -t 1 ] || echo "$message" >&2
    fi
  done
  unbound=()
}

# Processes left running in the background, which restore ends.
background=()
stop_background() {
  local pid
  for pid in "${background[@]}"; do
    kill "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
  done
  background=()
}
forget() {
  local pid kept=()
  for pid in "${background[@]}"; do
    [ "$pid" = "$1" ] || kept+=("$pid")
  done
  background=("${kept[@]}")
}

# Holds a logind inhibitor lock until restore: "idle", so that an idle daemon that honors it does
# not start a screensaver, lock or blank the screen; "handle-power-key:handle-lid-switch", so that
# logind does not act on the power button or the lid.
inhibit() {
  have systemd-inhibit || return 1
  systemd-inhibit --what="$1" --who=capture-laptop-linux --why="$2" sleep 1800 > /dev/null 2>&1 &
  background+=("$!")
}

# Turns on trace events, each a system (all its events) or system/event, into an emptied buffer
# of the size given in KB per processor. restore turns them off and puts the buffer back.
traced=()
start_trace() {
  local kilobytes="$1" name enable enables=() present=()
  shift
  for name in "$@"; do
    if [[ "$name" == */* ]]; then
      enables+=("$tracing/events/$name/enable")
    else
      enables+=("$tracing/events/$name"/*/enable)
    fi
  done
  for enable in "${enables[@]}"; do
    [ -e "$enable" ] && present+=("$enable")
  done
  [ ${#present[@]} -gt 0 ] || return 1
  set_knob "$tracing/tracing_on" 0
  set_knob "$tracing/buffer_size_kb" "$kilobytes"
  echo > "$tracing/trace"
  traced=()
  for enable in "${present[@]}"; do
    if set_knob "$enable" 1; then
      name=${enable#"$tracing/events/"}
      traced+=("${name%/enable}")
    fi
  done
  set_knob "$tracing/tracing_on" 1
}
# Stops tracing and saves the trace, gzipped, and the events traced beside the name given.
stop_trace() {
  local name="$1"
  [ ${#traced[@]} -gt 0 ] || return
  echo 0 > "$tracing/tracing_on"
  printf '%s\n' "${traced[@]}" > "$name-events.txt"
  grep -H overrun "$tracing"/per_cpu/cpu*/stats > "$name-overruns.txt" 2>/dev/null
  gzip -c "$tracing/trace" > "$name.txt.gz"
  traced=()
}

# The change in the last field of the first line matching a pattern, from one file to another.
change() {
  [ -r "$2" ] && [ -r "$3" ] || { echo unknown; return; }
  awk -v pattern="$1" -v first="$2" '
    $0 ~ pattern { if (FILENAME == first) { if (before == "") before = $NF } else if (after == "") after = $NF }
    END { if (before == "" || after == "") print "unknown"; else printf "%.0f (from %s to %s)\n", after - before, before, after }' "$2" "$3"
}

# The lines of two files whose count, the second field, differs, matched by the first field.
count_changes() {
  [ -r "$1" ] && [ -r "$2" ] || return
  awk -v first="$1" '
    FILENAME == first { before[$1] = $2; next }
    ($1 in before) && $2 != before[$1] { printf "%-40s %s -> %s (%+.0f)\n", $1, before[$1], $2, $2 - before[$1] }' "$1" "$2"
}

# Puts back what the steps change, at the end of each step and however the script ends: what
# set_knob wrote (sysfs and module settings, runtime power management, idle states, tracing),
# dynamic debug, driver bindings, the panel, and whatever runs in the background.
panel_off=0
restore() {
  stop_background
  if [ "$panel_off" -eq 1 ]; then
    hyprland_dpms on > /dev/null 2>&1
    panel_off=0
  fi
  rebind
  dyndbg_off
  restore_knobs
}
trap restore EXIT
trap 'exit 130' INT TERM HUP

# Tools this script uses and the Arch packages that provide them.
missing=()
for pair in iasl:acpica acpidump:acpica dmidecode:dmidecode lspci:pciutils lsusb:usbutils \
    turbostat:turbostat i2cdetect:i2c-tools edid-decode:v4l-utils nvme:nvme-cli \
    fwupdmgr:fwupd libinput:libinput python3:python alsactl:alsa-utils efibootmgr:efibootmgr \
    tpm2_getcap:tpm2-tools boltctl:bolt upower:upower; do
  have "${pair%%:*}" || missing+=("${pair##*:}")
done
if [ ${#missing[@]} -gt 0 ]; then
  echo "Missing, so their parts are skipped: sudo pacman -S --needed $(printf '%s\n' "${missing[@]}" | sort -u | tr '\n' ' ')" \
    | tee missing-tools.txt
fi

machine() {
  echo "The machine and its firmware."
  capture machine/uname.txt uname -a
  capture machine/cmdline.txt cat /proc/cmdline
  capture machine/os-release.txt cat /etc/os-release
  capture machine/dmi.txt sh -c 'cd /sys/class/dmi/id && for f in sys_vendor product_name product_family product_sku product_version board_vendor board_name board_version bios_vendor bios_version bios_date bios_release ec_firmware_release chassis_type; do echo "$f: $(cat $f 2>/dev/null)"; done'
  have dmidecode && capture machine/dmidecode.txt dmidecode
  have fwupdmgr && capture machine/fwupd-devices.txt fwupdmgr get-devices --show-all
  have efibootmgr && capture machine/efibootmgr.txt efibootmgr -v
  have bootctl && capture machine/bootctl.txt bootctl status --no-pager
  # The firmware's setup options (Dell's through dell-wmi-sysman), read without changing them.
  capture machine/bios-settings.txt sh -c 'for attribute in /sys/class/firmware-attributes/*/attributes/*; do echo "$(basename $attribute) = $(cat $attribute/current_value 2>/dev/null) [$(cat $attribute/possible_values 2>/dev/null)]"; done'
  capture machine/management-engine.txt sh -c 'for mei in /sys/class/mei/*; do echo "== $(basename $mei)"; grep -sH . $mei/fw_ver $mei/fw_status $mei/hbm_ver $mei/kind $mei/trc; done'
  capture machine/lsmod.txt lsmod
  capture machine/dmesg.txt dmesg
  capture machine/journal-kernel.txt journalctl -k -b -o short-monotonic --no-pager
  [ -r /proc/config.gz ] && cp /proc/config.gz machine/kernel-config.gz
  capture machine/meminfo.txt cat /proc/meminfo
  capture machine/iomem.txt cat /proc/iomem
  capture machine/ioports.txt cat /proc/ioports
  capture machine/memory-map.txt sh -c "dmesg | grep -iE 'e820|BIOS-provided|efi: mem|Reserving|reserve setup'"
  capture machine/module-parameters.txt sh -c '
    for module in xe i915 snd_sof snd_sof_pci snd_sof_intel_hda_common snd_sof_intel_hda_generic \
        snd_intel_dspcfg snd_hda_intel snd_soc_sdw_utils soundwire_intel iwlwifi iwlmld iwlmvm \
        btusb btintel btintel_pcie intel_idle processor intel_pstate i2c_hid_acpi hid_multitouch \
        intel_lpss_pci i2c_designware_platform intel_quicki2c intel_quickspi intel_ish_ipc \
        processor_thermal_device_pci int3400_thermal intel_hid intel_vbtn dell_laptop dell_wmi \
        dell_smm_hwmon intel_pmc_core intel_vsec thunderbolt typec ucsi_acpi intel_pmc_mux nvme \
        nvme_core vmd tpm_crb tpm_tis pcie_aspm i8042 atkbd video acpi; do
      [ -d /sys/module/$module/parameters ] || continue
      for f in /sys/module/$module/parameters/*; do echo "$module.$(basename $f) = $(cat $f 2>/dev/null)"; done
    done'
  # The firmware files Linux loaded: every name its drivers logged, and with
  # firmware_class.dyndbg=+p on the command line, every file the loader read.
  mkdir -p firmware
  dmesg | grep -i 'direct-loading' > firmware/loaded.txt
  { dmesg | grep -oE '[A-Za-z0-9_./+-]+\.(bin|ucode|pnvm|sfi|ddc|ri|tplg|wmfw|sbin|seq|fw)\b'
    sed -n 's/.*direct-loading //p' firmware/loaded.txt; } | sed 's|^/||' | sort -u > firmware/named.txt
  : > firmware/files.txt
  while read -r name; do
    for file in /usr/lib/firmware/"$name" /usr/lib/firmware/"$name".zst /usr/lib/firmware/"$name".xz; do
      [ -f "$file" ] && sha256sum "$file" >> firmware/files.txt
    done
  done < firmware/named.txt
}

firmware_tables() {
  echo "ACPI tables, devices and events; UEFI variables."
  mkdir -p acpi/tables
  for table in /sys/firmware/acpi/tables/* /sys/firmware/acpi/tables/dynamic/*; do
    [ -f "$table" ] || continue
    case "$table" in */dynamic/*) name="dynamic-$(basename "$table")" ;; *) name=$(basename "$table") ;; esac
    cp "$table" "acpi/tables/$name.dat"
  done
  have acpidump && capture acpi/acpidump.txt acpidump
  if have iasl; then
    (cd acpi/tables && iasl -d ./*.dat > ../iasl.txt 2>&1)
  fi
  capture acpi/devices.txt acpi_devices
  capture acpi/gpes.txt values /sys/firmware/acpi/interrupts/*
  capture acpi/wakeup.txt cat /proc/acpi/wakeup
  capture acpi/profiles.txt values /sys/firmware/acpi/pm_profile /sys/firmware/acpi/platform_profile \
    /sys/firmware/acpi/platform_profile_choices /sys/class/platform-profile/*/name \
    /sys/class/platform-profile/*/profile /sys/class/platform-profile/*/choices
  have powerprofilesctl && capture acpi/power-profiles.txt powerprofilesctl list
  capture acpi/wmi.txt sh -c 'for d in /sys/bus/wmi/devices/*; do echo "$(basename $d) guid $(cat $d/guid 2>/dev/null) driver $(basename "$(readlink $d/driver)" 2>/dev/null)"; done'
  capture acpi/platform-devices.txt sh -c 'for d in /sys/bus/platform/devices/*; do echo "$(basename $d) driver $(basename "$(readlink $d/driver 2>/dev/null)" 2>/dev/null)"; done'
  capture acpi/dmesg.txt sh -c "dmesg | grep -iE 'ACPI|_OSC|_DSM|LPS0|LPI|EC:|GPE|WMI|intel-hid|vbtn|dell'"

  mkdir -p uefi
  ls /sys/firmware/efi/efivars > uefi/variables.txt 2>&1
  # Intel's connectivity variables (Wi-Fi SAR, geographic, regulatory and UATS tables, Bluetooth
  # settings, the CNVi setup), the speaker amplifiers' calibration and the boot state. The first
  # four bytes of each are its attributes.
  for variable in /sys/firmware/efi/efivars/UefiCnv* /sys/firmware/efi/efivars/CnvUefiWlanUATS-* \
      /sys/firmware/efi/efivars/CnvSetup-* /sys/firmware/efi/efivars/IntelUefiCnvBt*-* \
      /sys/firmware/efi/efivars/CirrusSmartAmpCalibrationData-* \
      /sys/firmware/efi/efivars/SecureBoot-* /sys/firmware/efi/efivars/SetupMode-* \
      /sys/firmware/efi/efivars/BootCurrent-* /sys/firmware/efi/efivars/OsIndicationsSupported-*; do
    [ -f "$variable" ] && cp "$variable" "uefi/$(basename "$variable").bin"
  done
  capture uefi/variables-hex.txt sh -c 'for f in uefi/*.bin; do echo "== $f"; od -An -tx1 -v "$f"; done'
}

# Every ACPI device Linux created: its namespace path, identifiers, status, the device it became
# and that device's driver.
acpi_devices() {
  local device node
  for device in /sys/bus/acpi/devices/*; do
    printf '%s path %s hid %s uid %s adr %s status %s' "$(basename "$device")" \
      "$(cat "$device/path" 2>/dev/null)" "$(cat "$device/hid" 2>/dev/null)" \
      "$(cat "$device/uid" 2>/dev/null)" "$(cat "$device/adr" 2>/dev/null)" \
      "$(cat "$device/status" 2>/dev/null)"
    for node in "$device"/physical_node*; do
      [ -e "$node" ] || continue
      printf ' -> %s (%s)' "$(readlink -f "$node" | sed 's|/sys/devices/||')" \
        "$(basename "$(readlink "$node/driver" 2>/dev/null)" 2>/dev/null)"
    done
    echo
  done
}

read_msr() {
  local value
  value=$(dd if="/dev/cpu/$1/msr" bs=8 count=1 iflag=skip_bytes skip=$(($2)) status=none 2>/dev/null | od -An -tx8 | tr -d ' ')
  echo "${value:--}"
}

# Model-specific registers for performance, idle and power. Package-scope registers are read on
# the first processor of each kind of core, since some differ between them; thread-scope ones on
# every processor. Linux returns an error for a register the processor lacks, shown as -.
msrs() {
  local package=(0xce:PLATFORM_INFO 0xe2:PKG_CST_CONFIG_CONTROL 0x1a2:TEMPERATURE_TARGET
    0x1ad:TURBO_RATIO_LIMIT 0x1ae:TURBO_RATIO_LIMIT1 0x1af:TURBO_RATIO_LIMIT2 0x1fc:POWER_CTL
    0x35:CORE_THREAD_COUNT 0x3a:FEATURE_CONTROL 0x606:RAPL_POWER_UNIT 0x610:PKG_POWER_LIMIT
    0x614:PKG_POWER_INFO 0x611:PKG_ENERGY_STATUS 0x639:PP0_ENERGY_STATUS 0x641:PP1_ENERGY_STATUS
    0x64d:PLATFORM_ENERGY_STATUS 0x65c:PLATFORM_POWER_LIMIT 0x601:PP0_CURRENT_CONFIG
    0x648:CONFIG_TDP_NOMINAL 0x649:CONFIG_TDP_LEVEL1 0x64a:CONFIG_TDP_LEVEL2
    0x64b:CONFIG_TDP_CONTROL 0x64c:TURBO_ACTIVATION_RATIO 0x64f:CORE_PERF_LIMIT_REASONS
    0x6b0:GFX_PERF_LIMIT_REASONS 0x6b1:RING_PERF_LIMIT_REASONS 0x770:PM_ENABLE
    0x772:HWP_REQUEST_PKG 0x1b1:PACKAGE_THERM_STATUS 0x1b2:PACKAGE_THERM_INTERRUPT
    0x17d0:HW_FEEDBACK_PTR 0x17d1:HW_FEEDBACK_CONFIG 0x60a:PKGC3_IRTL 0x60b:PKGC6_IRTL
    0x60c:PKGC7_IRTL 0x633:PKGC8_IRTL 0x634:PKGC9_IRTL 0x635:PKGC10_IRTL 0x60d:PKG_C2_RESIDENCY
    0x3f8:PKG_C3_RESIDENCY 0x3f9:PKG_C6_RESIDENCY 0x3fa:PKG_C7_RESIDENCY 0x630:PKG_C8_RESIDENCY
    0x631:PKG_C9_RESIDENCY 0x632:PKG_C10_RESIDENCY 0x1aa:MISC_PWR_MGMT 0x1a4:MISC_FEATURE_CONTROL)
  local thread=(0x8b:BIOS_SIGN_ID 0x198:PERF_STATUS 0x199:PERF_CTL 0x19c:THERM_STATUS
    0x1a0:MISC_ENABLE 0x1b0:ENERGY_PERF_BIAS 0x771:HWP_CAPABILITIES 0x773:HWP_INTERRUPT
    0x774:HWP_REQUEST 0x777:HWP_STATUS 0x17d2:THREAD_FEEDBACK_CHAR 0x17d4:HW_FEEDBACK_THREAD_CONFIG
    0x3fc:CORE_C3_RESIDENCY 0x3fd:CORE_C6_RESIDENCY 0x3fe:CORE_C7_RESIDENCY 0x660:MODULE_C6_RESIDENCY
    0x1ad:TURBO_RATIO_LIMIT 0xe7:MPERF 0xe8:APERF)
  local cpu entry firsts=() pmu
  for pmu in /sys/devices/cpu_*/cpus /sys/devices/cpu/cpus; do
    [ -r "$pmu" ] && firsts+=("$(cut -d, -f1 < "$pmu" | cut -d- -f1)")
  done
  [ ${#firsts[@]} -gt 0 ] || firsts=(0)
  for cpu in $(printf '%s\n' "${firsts[@]}" | sort -nu); do
    echo "== package-scope registers read on cpu$cpu"
    for entry in "${package[@]}"; do
      printf '%-28s %-7s %s\n' "${entry#*:}" "${entry%%:*}" "$(read_msr "$cpu" "${entry%%:*}")"
    done
  done
  local cpus
  cpus=$(ls /dev/cpu | grep -E '^[0-9]+$' | sort -n)
  echo "== thread-scope registers, one column per processor: $(echo $cpus)"
  for entry in "${thread[@]}"; do
    printf '%-28s %-7s' "${entry#*:}" "${entry%%:*}"
    for cpu in $cpus; do
      printf ' %s' "$(read_msr "$cpu" "${entry%%:*}")"
    done
    echo
  done
}

read_cpuid() {
  dd if="/dev/cpu/$1/cpuid" bs=16 count=1 iflag=skip_bytes skip=$((($3 << 32) | $2)) status=none 2>/dev/null | od -An -tx4 | xargs
}

# Every CPUID leaf on every processor, as eax ebx ecx edx, through the kernel's cpuid device:
# leaf 0x1a says which kind of core each is, 6 its power-management features (HWP, HFI and
# Thread Director among them), 0x1f the topology. Leaves with subleaves are read to the count
# below, which covers what these processors report.
cpuid_leaves() {
  local cpu leaf subleaf last maximum base
  modprobe cpuid 2>/dev/null
  for cpu in $(ls /dev/cpu | grep -E '^[0-9]+$' | sort -n); do
    for base in 0 $((0x80000000)); do
      maximum=$(read_cpuid "$cpu" "$base" 0 | awk '{print $1}')
      [ -n "$maximum" ] || continue
      for ((leaf = base; leaf <= 0x$maximum && leaf < base + 0x40; leaf++)); do
        case $leaf in
          4|24) last=7 ;; 7|11|31) last=5 ;; 13) last=19 ;; 15|16|18|23|27|35) last=3 ;;
          20|29|30|32|36) last=1 ;; *) last=0 ;;
        esac
        for ((subleaf = 0; subleaf <= last; subleaf++)); do
          printf 'cpu%s 0x%08x.%d: %s\n' "$cpu" "$leaf" "$subleaf" "$(read_cpuid "$cpu" "$leaf" "$subleaf")"
        done
      done
    done
  done
}

processor() {
  echo "The processor: identification, topology, performance and idle states, registers."
  capture cpu/cpuinfo.txt cat /proc/cpuinfo
  capture cpu/lscpu.txt lscpu
  capture cpu/lscpu-extended.txt lscpu --extended=CPU,CORE,SOCKET,NODE,CLUSTER,CACHE,MAXMHZ,MINMHZ,ONLINE
  capture cpu/cpuid-raw.txt cpuid_leaves
  have cpuid && capture cpu/cpuid.txt cpuid
  # Which kind of core each processor is: each hybrid PMU lists its processors.
  capture cpu/core-types.txt sh -c 'for pmu in /sys/devices/cpu /sys/devices/cpu_*; do [ -r $pmu/cpus ] && echo "$(basename $pmu): $(cat $pmu/cpus)"; done'
  capture cpu/topology.txt sh -c 'cd /sys/devices/system/cpu && for cpu in cpu[0-9]*; do printf "%s" $cpu; for f in core_id cluster_id die_id physical_package_id core_cpus_list cluster_cpus_list; do printf " %s=%s" $f "$(cat $cpu/topology/$f 2>/dev/null)"; done; echo; done'
  capture cpu/caches.txt sh -c 'cd /sys/devices/system/cpu && for cache in cpu[0-9]*/cache/index*; do echo "$cache level $(cat $cache/level) $(cat $cache/type) $(cat $cache/size) ways $(cat $cache/ways_of_associativity 2>/dev/null) shared $(cat $cache/shared_cpu_list)"; done'
  capture cpu/cpufreq.txt values /sys/devices/system/cpu/cpufreq/policy*/* /sys/devices/system/cpu/intel_pstate/*
  capture cpu/cppc.txt values /sys/devices/system/cpu/cpu*/acpi_cppc/*
  capture cpu/scheduler.txt values /proc/sys/kernel/sched_itmt_enabled /proc/sys/kernel/sched_energy_aware \
    /sys/kernel/debug/sched/domains/cpu*/domain*/name /sys/kernel/debug/sched/domains/cpu*/domain*/flags
  capture cpu/cpuidle.txt cpuidle_states
  capture cpu/dmesg.txt sh -c "dmesg | grep -iE 'intel_idle|intel_pstate|hwp|hfi|itmt|hybrid|cpufreq|microcode|smpboot|x86/|Thread Director|thermal'"
  capture cpu/msrs.txt msrs
  # turbostat's header decodes the platform, turbo, power-limit, C-state and HWP registers.
  have turbostat && capture cpu/turbostat-header.txt turbostat --debug --num_iterations 1 --interval 1
}

cpuidle_states() {
  local state f
  echo "driver $(cat /sys/devices/system/cpu/cpuidle/current_driver 2>/dev/null)," \
    "governor $(cat /sys/devices/system/cpu/cpuidle/current_governor 2>/dev/null)"
  values /sys/module/intel_idle/parameters/*
  for state in /sys/devices/system/cpu/cpu[0-9]*/cpuidle/state*; do
    printf '%s' "${state#/sys/devices/system/cpu/}"
    for f in name desc latency residency target_residency disable default_status usage time above below; do
      [ -r "$state/$f" ] && printf ' %s="%s"' "$f" "$(cat "$state/$f")"
    done
    echo
  done
}

thermal() {
  echo "Thermal zones, power limits and the platform's thermal framework."
  capture thermal/zones.txt sh -c '
    for zone in /sys/class/thermal/thermal_zone*; do
      echo "== $(basename $zone) $(cat $zone/type) temp $(cat $zone/temp 2>/dev/null) policy $(cat $zone/policy 2>/dev/null) mode $(cat $zone/mode 2>/dev/null)"
      for trip in $zone/trip_point_*_type; do
        [ -e "$trip" ] || continue
        point=${trip%_type}
        echo "  $(basename $point): $(cat $trip) $(cat ${point}_temp 2>/dev/null) hysteresis $(cat ${point}_hyst 2>/dev/null)"
      done
    done
    for device in /sys/class/thermal/cooling_device*; do
      echo "$(basename $device): $(cat $device/type) $(cat $device/cur_state)/$(cat $device/max_state)"
    done'
  capture thermal/powercap.txt sh -c 'for zone in /sys/class/powercap/*; do grep -sH . $zone/name $zone/enabled $zone/constraint_* $zone/max_energy_range_uj $zone/energy_uj; done'
  capture thermal/hwmon.txt sh -c 'for hwmon in /sys/class/hwmon/*; do echo "== $(basename $hwmon) $(cat $hwmon/name)"; grep -sH . $hwmon/*_input $hwmon/*_label $hwmon/*_max $hwmon/*_crit $hwmon/pwm*; done'
  # Intel's Dynamic Tuning: the INT3400 device's policies and its data vault, and the processor
  # thermal device's power limits and workload hints.
  local device name
  for device in /sys/bus/platform/drivers/*int3400*/*:*; do
    [ -d "$device" ] || continue
    name=$(basename "$device")
    capture "thermal/dptf-$name.txt" sh -c "grep -sH . '$device'/* '$device'/uuids/* 2>/dev/null"
    [ -r "$device/data_vault" ] && cp "$device/data_vault" "thermal/dptf-$name-data-vault.bin"
  done
  for device in /sys/bus/pci/drivers/proc_thermal*/0000:*; do
    [ -d "$device" ] || continue
    capture "thermal/processor-thermal-$(basename "$device").txt" sh -c "grep -sH . '$device'/power_limits/* '$device'/workload_request/* '$device'/workload_hint/* '$device'/*_celsius '$device'/*tcc* 2>/dev/null"
  done
}

pci_devices() {
  local device
  for device in /sys/bus/pci/devices/*; do
    printf '%s %s:%s sub %s:%s class %s rev %s driver %s power %s runtime %s d3cold %s group %s acpi %s irq %s msi %s\n' \
      "$(basename "$device")" "$(cat "$device/vendor")" "$(cat "$device/device")" \
      "$(cat "$device/subsystem_vendor")" "$(cat "$device/subsystem_device")" \
      "$(cat "$device/class")" "$(cat "$device/revision" 2>/dev/null)" \
      "$(basename "$(readlink "$device/driver" 2>/dev/null)" 2>/dev/null)" \
      "$(cat "$device/power_state" 2>/dev/null)" "$(cat "$device/power/runtime_status" 2>/dev/null)" \
      "$(cat "$device/d3cold_allowed" 2>/dev/null)" \
      "$(basename "$(readlink "$device/iommu_group" 2>/dev/null)" 2>/dev/null)" \
      "$(cat "$device/firmware_node/path" 2>/dev/null)" "$(cat "$device/irq" 2>/dev/null)" \
      "$(ls "$device/msi_irqs" 2>/dev/null | wc -l)"
  done
}

pci() {
  echo "PCI devices."
  capture pci/lspci.txt lspci -nnk
  capture pci/lspci-tree.txt lspci -tvnn
  capture pci/lspci-verbose.txt lspci -vvv -nn
  lspci -nn -xxxx 2>&1 | gzip > pci/config-space.txt.gz
  capture pci/devices.txt pci_devices
  # A controller in RAID mode (Intel VMD) hides the NVMe disks behind it from the PCI bus.
  capture pci/vmd.txt lspci -nnk -d ::0104
}

usb_devices() {
  local device port
  for device in /sys/bus/usb/devices/*; do
    [ -r "$device/idVendor" ] || continue
    printf '%s %s:%s "%s %s" speed %s removable %s control %s runtime %s autosuspend %s drivers %s\n' \
      "$(basename "$device")" "$(cat "$device/idVendor")" "$(cat "$device/idProduct")" \
      "$(cat "$device/manufacturer" 2>/dev/null)" "$(cat "$device/product" 2>/dev/null)" \
      "$(cat "$device/speed")" "$(cat "$device/removable" 2>/dev/null)" \
      "$(cat "$device/power/control" 2>/dev/null)" "$(cat "$device/power/runtime_status" 2>/dev/null)" \
      "$(cat "$device/power/autosuspend_delay_ms" 2>/dev/null)" \
      "$(for interface in "$device"/*:*; do basename "$(readlink "$interface/driver" 2>/dev/null)" 2>/dev/null; done | sort -u | tr '\n' ' ')"
  done
  echo "== ports"
  for port in /sys/bus/usb/devices/*/*-port*; do
    [ -d "$port" ] || continue
    echo "$(basename "$port") connect_type $(cat "$port/connect_type" 2>/dev/null) location $(cat "$port/location" 2>/dev/null) acpi $(cat "$port/firmware_node/path" 2>/dev/null) peer $(basename "$(readlink "$port/peer" 2>/dev/null)" 2>/dev/null)"
  done
}

usb() {
  echo "USB, Thunderbolt and USB-C."
  capture usb/lsusb.txt lsusb
  capture usb/lsusb-tree.txt lsusb -tv
  capture usb/lsusb-verbose.txt lsusb -v
  capture usb/devices.txt usb_devices
  capture usb/typec.txt sh -c '
    for object in /sys/class/typec/* /sys/class/typec/*/* /sys/class/usb_power_delivery/* /sys/class/usb_role/*; do
      [ -d "$object" ] || continue
      echo "== $object"
      for file in "$object"/*; do
        [ -f "$file" ] && [ -r "$file" ] && echo "  $(basename "$file"): $(cat "$file" 2>&1 | head -c 200)"
      done
    done'
  capture usb/thunderbolt.txt sh -c 'for device in /sys/bus/thunderbolt/devices/*; do echo "== $(basename $device)"; grep -sH . $device/device_name $device/vendor_name $device/generation $device/security $device/iommu_dma_protection $device/authorized $device/nvm_version $device/rx_speed $device/tx_speed $device/deauthorization; done'
  have boltctl && capture usb/boltctl.txt boltctl list -a
  capture usb/dmesg.txt sh -c "dmesg | grep -iE 'usb|xhci|thunderbolt|typec|ucsi|pmc_mux|retimer|usb4'"
}

hid_devices() {
  local device name
  mkdir -p input/hid
  for device in /sys/bus/hid/devices/*; do
    name=$(basename "$device")
    {
      cat "$device/uevent"
      echo "driver: $(basename "$(readlink "$device/driver" 2>/dev/null)" 2>/dev/null)"
      echo "nodes: $(ls "$device"/hidraw "$device"/input 2>/dev/null | tr '\n' ' ')"
      echo "parent: $(readlink -f "$device/.." | sed 's|/sys/devices/||')"
    } > "input/hid/$name.txt"
    if [ -r "$device/report_descriptor" ]; then
      cp "$device/report_descriptor" "input/hid/$name.descriptor"
      od -An -tx1 -v "$device/report_descriptor" >> "input/hid/$name.txt"
    fi
  done
}

buses() {
  echo "I2C, HID, input, GPIO and sensors."
  have i2cdetect && capture input/i2c-adapters.txt i2cdetect -l
  capture input/i2c-devices.txt sh -c 'for device in /sys/bus/i2c/devices/*; do echo "$(basename $device) name $(cat $device/name 2>/dev/null) modalias $(cat $device/modalias 2>/dev/null) acpi $(cat $device/firmware_node/path 2>/dev/null) driver $(basename "$(readlink $device/driver 2>/dev/null)" 2>/dev/null)"; done'
  hid_devices
  capture input/devices.txt cat /proc/bus/input/devices
  have libinput && capture input/libinput-devices.txt libinput list-devices
  capture input/gpio.txt cat "$debugfs/gpio"
  # The pin controllers' pads, with each pad's configuration registers as Linux reads them.
  for controller in "$debugfs"/pinctrl/*/; do
    [ -r "$controller/pins" ] || continue
    name=$(basename "$controller")
    capture "input/pinctrl-$name.txt" sh -c "cat '$controller/pins'; echo '== pinmux-pins'; cat '$controller/pinmux-pins' 2>/dev/null; echo '== gpio-ranges'; cat '$controller/gpio-ranges' 2>/dev/null"
  done
  capture input/sensors.txt sh -c 'for device in /sys/bus/iio/devices/*; do echo "$(basename $device) $(cat $device/name 2>/dev/null)"; done; ls -l /sys/bus/ishtp/devices 2>/dev/null'
  capture input/dmesg.txt sh -c "dmesg | grep -iE 'i2c|hid|input|touchpad|quicki2c|quickspi|thc|lpss|designware|pinctrl|gpio|i8042|serio|atkbd|ish'"
}

sound() {
  echo "Sound: controllers, SoundWire, codecs and their registers."
  capture sound/lspci.txt lspci -vvv -nnk -d ::0401
  capture sound/lspci-hda.txt lspci -vvv -nnk -d ::0403
  capture sound/cards.txt sh -c 'cat /proc/asound/cards; echo; cat /proc/asound/pcm; echo; cat /proc/asound/devices'
  for codec in /proc/asound/card*/codec#*; do
    [ -r "$codec" ] && cp "$codec" "sound/$(basename "$(dirname "$codec")")-$(basename "$codec" | tr '#' '-').txt"
  done
  capture sound/eld.txt sh -c 'for eld in /proc/asound/card*/eld#*; do echo "== $eld"; cat "$eld"; done'
  have aplay && capture sound/aplay.txt aplay -l
  have arecord && capture sound/arecord.txt arecord -l
  if have amixer; then
    for card in /proc/asound/card[0-9]*; do
      number=${card##*card}
      capture "sound/amixer-card$number.txt" amixer -c "$number" contents
    done
  fi
  have alsactl && capture sound/alsactl-state.txt alsactl store -f -
  capture sound/soundwire.txt sh -c '
    for device in /sys/bus/soundwire/devices/*; do
      echo "== $(basename $device) driver $(basename "$(readlink $device/driver 2>/dev/null)" 2>/dev/null)"
      find "$device" -maxdepth 2 -type f -readable ! -name uevent -exec grep -sH . {} + 2>/dev/null | sed "s|$device/|  |"
    done'
  # The codecs' and amplifiers' registers as Linux configured them: regmap reads only registers
  # the codec's driver declares readable, and a suspended device's uncached ones show as XXXX.
  for map in "$debugfs"/regmap/*; do
    [ -r "$map/registers" ] || continue
    name=$(basename "$map")
    case "$name" in
      *sdw*|*cs4*|*cs3*|*rt[0-9]*|*max9*|*tas2*) capture "sound/regmap-${name//[:\/]/-}.txt" cat "$map/registers" ;;
    esac
  done
  capture sound/sof.txt sh -c "ls -la $debugfs/sof 2>/dev/null; grep -sH . /sys/module/snd_intel_dspcfg/parameters/* /sys/module/snd_sof*/parameters/*"
  capture sound/dmesg.txt sh -c "dmesg | grep -iE 'sof|sdw|soundwire|snd|hda|cs42l43|cs35l56|cirrus|rt7[0-9]+|rt1[0-9]+|dmic|nhlt|tplg|topology|ucm|skl_|avs'"
  if have wpctl; then
    capture sound/wpctl.txt as_user wpctl status
  fi
  have pw-dump && as_user pw-dump 2>/dev/null | gzip > sound/pw-dump.json.gz
}

storage() {
  echo "Storage."
  capture storage/lsblk.txt lsblk -o NAME,MAJ:MIN,SIZE,TYPE,TRAN,MODEL,REV,ROTA,DISC-GRAN,DISC-MAX,FSTYPE,MOUNTPOINTS
  if have nvme; then
    capture storage/nvme-list.txt nvme list
    for disk in /dev/nvme[0-9]; do
      [ -e "$disk" ] || continue
      name=$(basename "$disk")
      capture "storage/$name-id-ctrl.txt" nvme id-ctrl -H "$disk"
      capture "storage/$name-apst.txt" nvme get-feature "$disk" -f 0x0c -H
      capture "storage/$name-power.txt" nvme get-feature "$disk" -f 0x02 -H
    done
  fi
  capture storage/dmesg.txt sh -c "dmesg | grep -iE 'nvme|vmd|ahci|ata[0-9]'"
}

platform() {
  echo "Network interfaces, TPM, IOMMU, panel, battery and lid."
  capture network/links.txt ip -br link
  have iw && capture network/iw-dev.txt iw dev
  capture network/rfkill.txt rfkill list
  capture network/bluetooth.txt sh -c 'for hci in /sys/class/bluetooth/hci*; do echo "$(basename $hci) on $(readlink -f $hci/device | sed "s|/sys/devices/||") driver $(basename "$(readlink $hci/device/driver 2>/dev/null)" 2>/dev/null)"; done'

  capture tpm/tpm.txt sh -c 'for tpm in /sys/class/tpm/tpm*; do grep -sH . $tpm/tpm_version_major $tpm/device/description $tpm/device/firmware_node/hid $tpm/device/firmware_node/path; echo "driver $(basename "$(readlink $tpm/device/driver 2>/dev/null)" 2>/dev/null)"; done; dmesg | grep -i tpm'
  have tpm2_getcap && capture tpm/properties-fixed.txt tpm2_getcap properties-fixed

  capture iommu/units.txt sh -c 'for unit in /sys/class/iommu/*; do echo "== $(basename $unit)"; grep -sH . $unit/intel-iommu/* $unit/amd-iommu/*; echo "  devices: $(ls $unit/devices 2>/dev/null | tr "\n" " ")"; done'
  capture iommu/groups.txt sh -c 'for group in $(ls -v /sys/kernel/iommu_groups); do path=/sys/kernel/iommu_groups/$group; echo "Group $group, $(cat $path/type 2>/dev/null)"; sed "s/^/  reserved /" $path/reserved_regions 2>/dev/null; for device in $path/devices/*; do echo "  $(lspci -nns $(basename $device))"; done; done'
  capture iommu/dmesg.txt sh -c "dmesg | grep -iE 'DMAR|iommu|remapping|x2apic|VT-d|PASID'"

  mkdir -p panel
  for connector in /sys/class/drm/card*-eDP-*; do
    [ -e "$connector/edid" ] || continue
    name=$(basename "$connector")
    cat "$connector/edid" > "panel/edid-$name.bin"
    [ -s "panel/edid-$name.bin" ] || { rm "panel/edid-$name.bin"; continue; }
    have edid-decode && capture "panel/edid-$name.txt" edid-decode "panel/edid-$name.bin"
  done
  capture panel/backlight.txt sh -c 'for backlight in /sys/class/backlight/*; do echo "== $(basename $backlight) on $(readlink -f $backlight/device | sed "s|/sys/devices/||")"; grep -sH . $backlight/type $backlight/scale $backlight/max_brightness $backlight/brightness $backlight/actual_brightness $backlight/bl_power; done'
  capture panel/leds.txt sh -c 'for led in /sys/class/leds/*; do echo "$(basename $led) $(cat $led/brightness)/$(cat $led/max_brightness)"; done'

  capture power/supplies.txt sh -c 'for supply in /sys/class/power_supply/*; do echo "== $(basename $supply)"; cat $supply/uevent; done'
  have upower && capture power/upower.txt upower -d
  capture power/lid.txt sh -c 'for lid in /proc/acpi/button/lid/*/state; do echo "$lid: $(cat $lid)"; done'
}

# What the sleep states are and what Linux reaches in them, from the PMC's counters.
sleep_states() {
  local into="$1" file
  mkdir -p "$into"
  values /sys/power/state /sys/power/mem_sleep /sys/power/disk /sys/power/pm_debug_messages \
    /sys/power/suspend_stats/* > "$into/power.txt"
  cat "$debugfs/suspend_stats" > "$into/suspend-stats.txt" 2>/dev/null
  # Only the PMC files that report; others here change what the PMC latches or ignores.
  for file in slp_s0_residency_usec package_cstate_show substate_residencies substate_requirements \
      substate_status_registers substate_live_status_registers pch_ip_power_gating_status \
      ltr_show s0ix_blocker pll_status mphy_core_lanes_power_gating_status slp_s0_debug_status \
      die_c6_us_show pkgc_ltr_blocker_show pkgc_blocker_residency_show pson_residency_usec \
      lpm_latch_mode; do
    [ -r "$debugfs/pmc_core/$file" ] && cat "$debugfs/pmc_core/$file" > "$into/pmc-$file.txt" 2>&1
  done
}

# The counters an idle period moves, at one moment.
counters() {
  local into="$1"
  mkdir -p "$into"
  date +%s.%N > "$into/time.txt"
  cat /proc/interrupts > "$into/interrupts.txt"
  cat /proc/stat > "$into/stat.txt"
  values /sys/firmware/acpi/interrupts/* > "$into/gpes.txt"
  values /sys/devices/system/cpu/cpu[0-9]*/cpuidle/state*/usage \
    /sys/devices/system/cpu/cpu[0-9]*/cpuidle/state*/time > "$into/cpuidle.txt"
  values /sys/class/powercap/*/energy_uj > "$into/energy.txt"
  values /sys/bus/pci/devices/*/power/runtime_status /sys/bus/pci/devices/*/power/runtime_active_time \
    /sys/bus/pci/devices/*/power/runtime_suspended_time > "$into/runtime-pm.txt"
  cat "$debugfs/wakeup_sources" > "$into/wakeup-sources.txt" 2>/dev/null
  sleep_states "$into/sleep"
}

idle() {
  echo "Measuring the idle machine for 30 seconds: leave the laptop alone."
  counters idle/before
  if have turbostat; then
    turbostat --quiet --interval 30 --num_iterations 1 > idle/turbostat.txt 2>&1
  else
    sleep 30
  fi
  counters idle/after
}

suspend_test() {
  if ! grep -qw s2idle /sys/power/mem_sleep; then
    echo "--suspend: this kernel offers no s2idle ($(cat /sys/power/mem_sleep))." | tee suspend-missing.txt
    return
  fi
  set_knob /sys/power/pm_debug_messages 1
  echo "Suspending to idle for 30 seconds; the real-time clock wakes the laptop."
  counters suspend-s2idle/before
  marker "suspend s2idle"
  sync
  capture suspend-s2idle/rtcwake.txt rtcwake -m freeze -s 30
  sleep 5
  counters suspend-s2idle/after
  dmesg_since "suspend s2idle" > suspend-s2idle/dmesg.txt
  restore
}

keys_test() {
  if ! have libinput; then
    echo "--keys needs libinput." >&2
    return
  fi
  local recorder
  mkdir -p keys
  values /sys/firmware/acpi/interrupts/* > keys/gpes-before.txt
  set_knob /sys/module/i8042/parameters/debug Y
  set_knob /sys/module/i8042/parameters/unmask_kbd_data Y
  marker "keys"
  stdbuf -oL libinput debug-events --show-keycodes > keys/libinput.txt 2>&1 &
  recorder=$!
  background+=("$recorder")
  sleep 1
  echo "Press these one at a time, a second apart, holding Fn where the key needs it: brightness"
  echo "down, brightness up, volume down, volume up, mute, microphone mute, keyboard backlight, and"
  echo "any other key with a symbol on it, except power and sleep. Type nothing else; the keyboard's"
  echo "bytes are being logged. Then press Enter."
  read -r
  kill -INT "$recorder" 2>/dev/null
  wait "$recorder" 2>/dev/null
  forget "$recorder"
  restore
  values /sys/firmware/acpi/interrupts/* > keys/gpes-after.txt
  dmesg_since "keys" > keys/dmesg.txt
}

touchpad_test() {
  if ! have python3; then
    echo "--touchpad needs python3." >&2
    return
  fi
  local node descriptor found=""
  for node in /sys/class/hidraw/hidraw*; do
    descriptor="$node/device/report_descriptor"
    # Usage Page (Digitizers), Usage (Touch Pad).
    if [ -r "$descriptor" ] && od -An -tx1 -v "$descriptor" | tr -d '\n' | grep -q ' 05 0d 09 05'; then
      found=/dev/$(basename "$node")
      break
    fi
  done
  if [ -z "$found" ]; then
    echo "No HID device reports a touch pad collection." | tee touchpad-missing.txt
    return
  fi
  mkdir -p touchpad
  cat "/sys/class/hidraw/$(basename "$found")/device/uevent" > touchpad/device.txt
  echo "For 40 seconds from now, on the touchpad: move one finger, tap, click, two-finger tap, two-finger"
  echo "scroll up, down, left and right, three-finger swipes left, right, up and down, pinch in and out,"
  echo "then rest a palm on it."
  python3 - "$found" touchpad 40 <<'EOF'
import fcntl, os, select, sys, time

node, into, seconds = sys.argv[1], sys.argv[2], float(sys.argv[3])
descriptor = open(f"/sys/class/hidraw/{os.path.basename(node)}/device/report_descriptor", "rb").read()

# The report IDs of the descriptor's feature reports: Report ID is global item 8, Feature main item 11.
report_id, features = 0, set()
at = 0
while at < len(descriptor):
    prefix = descriptor[at]
    if prefix == 0xFE:
        at += 3 + descriptor[at + 1]
        continue
    size = (0, 1, 2, 4)[prefix & 3]
    value = int.from_bytes(descriptor[at + 1:at + 1 + size], "little")
    kind, tag = (prefix >> 2) & 3, prefix >> 4
    if kind == 1 and tag == 8:
        report_id = value
    elif kind == 0 and tag == 11:
        features.add(report_id)
    at += 1 + size

fd = os.open(node, os.O_RDWR)
with open(f"{into}/features.txt", "w") as out:
    for feature in sorted(features):
        buffer = bytearray(1024)
        buffer[0] = feature
        request = (3 << 30) | (len(buffer) << 16) | (ord("H") << 8) | 0x07  # HIDIOCGFEATURE
        try:
            length = fcntl.ioctl(fd, request, buffer, True)
            out.write(f"feature {feature:#04x}: {buffer[:length].hex(' ')}\n")
        except OSError as error:
            out.write(f"feature {feature:#04x}: {error}\n")

start = time.monotonic()
with open(f"{into}/reports.txt", "w") as out:
    while (elapsed := time.monotonic() - start) < seconds:
        ready, _, _ = select.select([fd], [], [], seconds - elapsed)
        if ready:
            out.write(f"{time.monotonic() - start:10.6f} {os.read(fd, 4096).hex(' ')}\n")
print("Recorded.")
EOF
}

# The local APIC's mode and whether firmware locked it, on every processor. APIC_BASE (0x1B) bit
# 11 enables the APIC and bit 10 (EXTD) selects x2APIC; bit 21 of ARCH_CAPABILITIES (0x10A) says
# XAPIC_DISABLE_STATUS (0xBD) exists, whose bit 0 says firmware disabled xAPIC mode, so the APIC
# stays in x2APIC. A register the processor lacks reads as -.
apic_msrs() {
  local cpu base capabilities status line
  for cpu in $(ls /dev/cpu | grep -E '^[0-9]+$' | sort -n); do
    base=$(read_msr "$cpu" 0x1b)
    capabilities=$(read_msr "$cpu" 0x10a)
    status=$(read_msr "$cpu" 0xbd)
    echo "cpu$cpu APIC_BASE $base ARCH_CAPABILITIES $capabilities XAPIC_DISABLE_STATUS $status"
    line="# cpu$cpu:"
    if [ "$base" != - ]; then
      case $(( (16#$base >> 10) & 3 )) in
        0) line="$line APIC disabled" ;;
        1) line="$line EXTD without EN (invalid)" ;;
        2) line="$line xAPIC" ;;
        3) line="$line x2APIC" ;;
      esac
      line="$line (EN $(( (16#$base >> 11) & 1 )), EXTD $(( (16#$base >> 10) & 1 ))),"
      line="$line BSP $(( (16#$base >> 8) & 1 )), base $(printf '%#x' $(( 16#$base & ~0xfff )));"
    fi
    if [ "$capabilities" != - ]; then
      if (( (16#$capabilities >> 21) & 1 )); then
        line="$line ARCH_CAPABILITIES bit 21 set: XAPIC_DISABLE_STATUS exists;"
      else
        line="$line ARCH_CAPABILITIES bit 21 clear: no XAPIC_DISABLE_STATUS;"
      fi
    fi
    if [ "$status" != - ]; then
      if (( 16#$status & 1 )); then
        line="$line LEGACY_XAPIC_DISABLED set: x2APIC is locked on"
      else
        line="$line LEGACY_XAPIC_DISABLED clear: xAPIC mode is allowed"
      fi
    fi
    echo "$line"
  done
}

# Whether PIT channel 2 counts, tried as the kernel's timer calibration (calibrateTimer in
# kernel/arch/x86_64/init.cpp) uses it when it measures the TSC and APIC timer against the PIT:
# the gate on and the speaker off through port 0x61, channel 2 in mode 0 with 38182 ticks (32 ms),
# then port 0x61 bit 5 polled until the count runs out. Where firmware gates the 8254's clock, as
# recent Intel platforms allow, the count never runs out and the kernel cannot calibrate its
# timers that way. This gives up after 200 ms, and leaves port 0x61 as it found it.
pit_channel2() {
  python3 -I - <<'EOF'
import os, time

port = os.open("/dev/port", os.O_RDWR)

def inb(address):
    return os.pread(port, 1, address)[0]

def outb(address, value):
    os.pwrite(port, bytes([value]), address)

found = inb(0x61)
print(f"port 0x61 was {found:#04x}")
try:
    for attempt in range(1, 4):
        outb(0x61, (inb(0x61) & ~2) | 1)
        outb(0x43, 0xB0)
        outb(0x42, 0x26)
        outb(0x42, 0x95)
        start = time.monotonic_ns()
        elapsed = None
        while (now := time.monotonic_ns()) - start < 200_000_000:
            if inb(0x61) & 0x20:
                elapsed = now - start
                break
        if elapsed is None:
            print(f"attempt {attempt}: PIT channel 2 never expired within 200 ms")
        else:
            print(f"attempt {attempt}: PIT channel 2 expired after {elapsed / 1e6:.1f} ms")
finally:
    outb(0x61, found)
    print(f"port 0x61 restored to {found:#04x}; it now reads {inb(0x61):#04x}")
EOF
}

platform_test() {
  echo "The local APIC, PIT channel 2 and the timers Linux chose."
  capture platform/apic.txt apic_msrs
  if have python3 && [ -e /dev/port ]; then
    capture platform/pit.txt pit_channel2
  else
    echo "--platform needs python3 and /dev/port to try PIT channel 2." | tee platform/pit.txt
  fi
  capture platform/cpu-flags.txt grep -m1 '^flags' /proc/cpuinfo
  capture platform/dmesg.txt sh -c "dmesg | grep -iE 'x2apic|tsc:|hpet|8254|pit'"
}

# Thirty seconds of idle between two sets of counters, with turbostat's summary of it.
idle_sample() {
  local into="$1"
  counters "$into/before"
  if have turbostat; then
    turbostat --quiet --interval 30 --num_iterations 1 > "$into/turbostat.txt" 2>&1
  else
    sleep 30
  fi
  counters "$into/after"
}

# Idle four ways: as it is, with the screen off, without the deepest idle state, and with only
# polling and C1 left.
idle_test() {
  local cpu deepest state
  echo "Measuring idle four times for 30 seconds, about 3 minutes: leave the laptop alone. The"
  echo "screen goes off for the second."
  inhibit idle "measuring idle"
  capture idle-screen-on/cpuidle-states.txt cpuidle_states
  idle_sample idle-screen-on

  if pgrep -x Hyprland > /dev/null && [ -n "${SUDO_USER:-}" ]; then
    mkdir -p idle-screen-off
    hyprland_dpms off > idle-screen-off/hyprctl.txt 2>&1
    panel_off=1
    sleep 2
    hyprland monitors all > idle-screen-off/monitors.txt 2>&1
    if ! grep -q 'dpmsStatus: 0' idle-screen-off/monitors.txt || grep -q 'dpmsStatus: 1' idle-screen-off/monitors.txt; then
      echo "Hyprland does not show every display off (idle-screen-off/monitors.txt); measuring anyway." \
        | tee idle-screen-off/screen-check.txt
    fi
    idle_sample idle-screen-off
    hyprland_dpms on >> idle-screen-off/hyprctl.txt 2>&1
    panel_off=0
    sleep 3
  else
    echo "--idle: Hyprland is out of reach (run with sudo from the desktop session), so the screen stays on." \
      | tee idle-screen-off-missing.txt
  fi

  mkdir -p idle-without-deepest
  for cpu in /sys/devices/system/cpu/cpu[0-9]*/cpuidle; do
    deepest=$(ls -d "$cpu"/state[0-9]* 2>/dev/null | sed 's/.*state//' | sort -n | tail -1)
    [ -n "$deepest" ] || continue
    if set_knob "$cpu/state$deepest/disable" 1; then
      echo "$cpu/state$deepest $(cat "$cpu/state$deepest/name") disabled"
    else
      echo "$cpu/state$deepest could not be disabled"
    fi
  done > idle-without-deepest/states.txt
  idle_sample idle-without-deepest
  restore_knobs

  mkdir -p idle-c1-only
  for state in /sys/devices/system/cpu/cpu[0-9]*/cpuidle/state[0-9]*; do
    [ "${state##*state}" -ge 2 ] || continue
    [ "$(cat "$state/name" 2>/dev/null)" = POLL ] && continue
    if set_knob "$state/disable" 1; then
      echo "$state $(cat "$state/name") disabled"
    else
      echo "$state could not be disabled"
    fi
  done > idle-c1-only/states.txt
  idle_sample idle-c1-only
  restore
}

# The touchpad's I2C controller, a Synopsys DesignWare core with Intel's LPSS registers from
# 0x200, read 32 bits at a time through its PCI resource file: only the registers listed, never
# 0x10 (IC_DATA_CMD, where a read pops the receive FIFO) or 0x40-0x68 (the IC_CLR_* registers,
# where a read clears interrupts).
lpss_i2c_registers() {
  python3 -I - "$1" <<'EOF'
import mmap, os, sys

registers = [
    (0x00, "IC_CON"), (0x04, "IC_TAR"), (0x08, "IC_SAR"), (0x0C, "IC_HS_MADDR"),
    (0x14, "IC_SS_SCL_HCNT"), (0x18, "IC_SS_SCL_LCNT"), (0x1C, "IC_FS_SCL_HCNT"),
    (0x20, "IC_FS_SCL_LCNT"), (0x24, "IC_HS_SCL_HCNT"), (0x28, "IC_HS_SCL_LCNT"),
    (0x2C, "IC_INTR_STAT"), (0x30, "IC_INTR_MASK"), (0x34, "IC_RAW_INTR_STAT"),
    (0x38, "IC_RX_TL"), (0x3C, "IC_TX_TL"), (0x6C, "IC_ENABLE"), (0x70, "IC_STATUS"),
    (0x74, "IC_TXFLR"), (0x78, "IC_RXFLR"), (0x7C, "IC_SDA_HOLD"), (0x80, "IC_TX_ABRT_SOURCE"),
    (0x94, "IC_SDA_SETUP"), (0x98, "IC_ACK_GENERAL_CALL"), (0x9C, "IC_ENABLE_STATUS"),
    (0xA0, "IC_FS_SPKLEN"), (0xF4, "IC_COMP_PARAM_1"), (0xF8, "IC_COMP_VERSION"),
    (0xFC, "IC_COMP_TYPE"), (0x200, "CLOCK_PARAMS"), (0x204, "RESETS"), (0x210, "ACTIVE_LTR"),
    (0x214, "IDLE_LTR"), (0x2FC, "CAPABILITIES"),
]
path = sys.argv[1]
try:
    with open(path, "rb") as resource:
        mapping = mmap.mmap(resource.fileno(), 0x1000, flags=mmap.MAP_SHARED, prot=mmap.PROT_READ)
except (OSError, ValueError) as error:
    print(f"{path}: {error}")
    print("A kernel built with CONFIG_IO_STRICT_DEVMEM refuses to map a range a driver holds;"
          " booting with iomem=relaxed allows it.")
    sys.exit(1)
# Indexing a memoryview cast to unsigned 32-bit words makes each read a single 32-bit load.
words = memoryview(mapping).cast("I")
for offset, name in registers:
    print(f"{offset:#05x} {name:<20} {words[offset // 4]:#010x}")
words.release()
mapping.close()
EOF
}

# Each GPIO controller's registers from 0x130 to 0x31c, 32 bits at a time, through /dev/mem at
# the base /proc/iomem gives it. A kernel built with CONFIG_IO_STRICT_DEVMEM refuses the mapping
# while the pin control driver holds the range, unless it was booted with iomem=relaxed.
gpio_registers() {
  python3 -I - <<'EOF'
import mmap, os, sys

ranges = {}
with open("/proc/iomem") as iomem:
    for line in iomem:
        span, _, name = line.strip().partition(" : ")
        owner = name.split()[0] if name.split() else ""
        if owner.startswith("INTC10EC:"):
            start, end = (int(part, 16) for part in span.split("-"))
            ranges.setdefault(owner, set()).add((start, end))
if not ranges:
    print("/proc/iomem names no INTC10EC device.")
    sys.exit(1)
try:
    memory = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
except OSError as error:
    print(f"/dev/mem: {error}")
    sys.exit(1)
for owner in sorted(ranges):
    for start, end in sorted(ranges[owner]):
        print(f"== {owner} at {start:#x}-{end:#x}")
        if end - start + 1 < 0x320:
            print("smaller than the registers read; skipped")
            continue
        base = start & ~0xFFF
        length = (start - base + 0x320 + 0xFFF) & ~0xFFF
        try:
            mapping = mmap.mmap(memory, length, flags=mmap.MAP_SHARED, prot=mmap.PROT_READ,
                                offset=base)
        except OSError as error:
            print(f"refused: {error}")
            continue
        words = memoryview(mapping).cast("I")
        for offset in range(0x130, 0x320, 4):
            print(f"{offset:#05x} {words[(start - base + offset) // 4]:#010x}")
        words.release()
        mapping.close()
EOF
}

# The touchpad's I2C traffic while its HID driver is unbound and bound again (the descriptors'
# reads, the power and reset commands and the multitouch driver's feature writes) and while it is
# touched; then the I2C controller's registers and input clock, and the GPIO controllers'
# registers.
touchpad_i2c_test() {
  local device client="" controller=/sys/bus/pci/devices/0000:00:19.1 child
  echo "The touchpad's I2C traffic and its controllers' registers."
  grep -qw iomem=relaxed /proc/cmdline ||
    echo "Booted without iomem=relaxed, so the registers will likely be refused; the rest still runs."
  mkdir -p touchpad-i2c
  for device in /sys/bus/i2c/devices/*; do
    if [ "$(cat "$device/firmware_node/path" 2>/dev/null)" = '\_SB_.PC00.I2C5.TPD0' ]; then
      client=$(basename "$device")
      break
    fi
  done
  if [ -z "$client" ]; then
    echo "--touchpad-i2c: no I2C device is \\_SB_.PC00.I2C5.TPD0." | tee touchpad-i2c/missing.txt
  else
    echo "$client on $(basename "$(dirname "$(readlink -f "/sys/bus/i2c/devices/$client")")")," \
      "driver $(basename "$(readlink "/sys/bus/i2c/devices/$client/driver" 2>/dev/null)" 2>/dev/null)" \
      > touchpad-i2c/device.txt
    start_trace 32768 i2c/i2c_write i2c/i2c_read i2c/i2c_reply i2c/i2c_result ||
      echo "No I2C trace events, so nothing is traced." | tee touchpad-i2c/trace-missing.txt
    echo "Unbinding and binding the touchpad's driver; the touchpad stops for a few seconds."
    marker "touchpad-i2c"
    unbind /sys/bus/i2c/drivers/i2c_hid_acpi "$client" > touchpad-i2c/bindings.txt
    sleep 2
    marker "binding the touchpad again"
    rebind >> touchpad-i2c/bindings.txt
    sleep 3
    read -r -p "Press Enter, then touch, move and click on the touchpad for 5 seconds. "
    marker "touching the touchpad"
    sleep 5
    marker "touching done"
    echo "Done; leave the touchpad alone."
    stop_trace touchpad-i2c/trace
    dmesg_since "touchpad-i2c" > touchpad-i2c/dmesg.txt
    restore
  fi

  # The controller and the DesignWare device under it are held awake for the reads.
  set_knob "$controller/power/control" on
  for child in "$controller"/i2c_designware.*; do
    [ -e "$child/power/control" ] && set_knob "$child/power/control" on
  done
  sleep 1
  values "$controller/power_state" "$controller/power/runtime_status" \
    "$controller"/i2c_designware.*/power/runtime_status > touchpad-i2c/controller-power.txt
  have python3 && capture touchpad-i2c/controller-registers.txt lpss_i2c_registers "$controller/resource0"
  restore
  capture touchpad-i2c/clk-summary.txt cat "$debugfs/clk/clk_summary"
  have python3 && capture touchpad-i2c/gpio-registers.txt gpio_registers
}

# What the PMC counted across one suspend: SLP_S0 residency, package C10 and the low-power
# blockers whose counts moved.
s2idle_summary() {
  local before="$1/before/sleep" after="$1/after/sleep"
  echo "SLP_S0 residency, microseconds: $(change . "$before/pmc-slp_s0_residency_usec.txt" "$after/pmc-slp_s0_residency_usec.txt")"
  echo "Package C10 counter: $(change '^Package C10 ' "$before/pmc-package_cstate_show.txt" "$after/pmc-package_cstate_show.txt")"
  echo "Low-power blockers whose counts changed:"
  count_changes "$before/pmc-s0ix_blocker.txt" "$after/pmc-s0ix_blocker.txt" | sed 's/^/  /'
  if [ -s "$1/unbound-devices.txt" ]; then
    echo "Devices without their drivers, before suspending:"
    sed 's/^/  /' "$1/unbound-devices.txt"
  fi
}

# Takes every PCI device from each driver named, beside those earlier steps took, then suspends
# to idle for 30 seconds and summarizes what the PMC counted.
s2idle_step() {
  local into="$1" driver device entry
  shift
  mkdir -p "$into"
  for driver in "$@"; do
    for device in /sys/bus/pci/drivers/"$driver"/0000:*; do
      [ -e "$device" ] || { echo "No device is bound to $driver."; continue; }
      unbind "/sys/bus/pci/drivers/$driver" "$(basename "$device")"
    done
  done > "$into/bindings.txt"
  sleep 2
  for entry in "${unbound[@]}"; do
    device=/sys/bus/pci/devices/${entry#*|}
    echo "${entry#*|} power $(cat "$device/power_state" 2>/dev/null) runtime $(cat "$device/power/runtime_status" 2>/dev/null)"
  done > "$into/unbound-devices.txt"
  counters "$into/before"
  marker "$into"
  sync
  capture "$into/rtcwake.txt" rtcwake -m freeze -s 30
  sleep 5
  counters "$into/after"
  dmesg_since "$into" > "$into/dmesg.txt"
  s2idle_summary "$into" > "$into/summary.txt"
  echo "$into: $(head -2 "$into/summary.txt" | tr '\n' ' ')"
}

# Suspend to idle four times, taking Bluetooth, then Wi-Fi, then the ISH and NPU from their
# drivers, with the ACPI low-power calls and Linux's suspend steps logged.
s2idle_isolate_test() {
  if ! grep -qw s2idle /sys/power/mem_sleep; then
    echo "--s2idle-isolate: this kernel offers no s2idle ($(cat /sys/power/mem_sleep))." | tee s2idle-missing.txt
    return
  fi
  dyndbg_on 'file drivers/acpi/x86/s2idle.c' ||
    echo "--s2idle-isolate: no dynamic debug for drivers/acpi/x86/s2idle.c." | tee s2idle-dynamic-debug-missing.txt
  set_knob /sys/power/pm_debug_messages 1
  inhibit idle "suspending to idle repeatedly"
  echo "Suspending to idle for 30 seconds four times, about 4 minutes: leave the laptop alone."
  echo "Bluetooth, then Wi-Fi, then the ISH and NPU are taken from their drivers in turn, so Wi-Fi is"
  echo "off until the end."
  s2idle_step s2idle-as-is
  s2idle_step s2idle-no-bluetooth btintel_pcie
  s2idle_step s2idle-no-wifi iwlwifi
  s2idle_step s2idle-no-ish-npu intel_ish_ipc intel_vpu
  rebind > s2idle-rebind.txt
  cat s2idle-rebind.txt
  restore
  sleep 5
}

# Suspends to idle until the source the user is asked to use wakes the laptop, or the real-time
# clock does after 90 seconds, and records what woke it.
wake_from() {
  local into="$1" action="$2" start end elapsed verdict
  mkdir -p "$into"
  # Keys typed while it slept answer no prompt.
  while read -r -s -t 0.2 -n 1000 _ 2>/dev/null; do :; done
  echo
  read -r -p "Press Enter, and once the screen is dark, $action. "
  values /sys/firmware/acpi/interrupts/* > "$into/gpes-before.txt"
  cat "$debugfs/wakeup_sources" > "$into/wakeup-sources-before.txt" 2>/dev/null
  marker "$into"
  sync
  start=$(date +%s)
  capture "$into/rtcwake.txt" rtcwake -m freeze -s 90
  end=$(date +%s)
  sleep 3
  capture "$into/pm-wakeup-irq.txt" cat /sys/power/pm_wakeup_irq
  values /sys/firmware/acpi/interrupts/* > "$into/gpes-after.txt"
  count_changes "$into/gpes-before.txt" "$into/gpes-after.txt" > "$into/gpes-changed.txt"
  cat "$debugfs/wakeup_sources" > "$into/wakeup-sources-after.txt" 2>/dev/null
  dmesg_since "$into" > "$into/dmesg.txt"
  elapsed=$((end - start))
  if [ "$elapsed" -ge 85 ]; then
    verdict="the real-time clock woke it, not the source"
  elif [ "$elapsed" -lt 5 ]; then
    verdict="too soon for the source: the suspend may have been cut short (rtcwake.txt, dmesg.txt)"
  else
    verdict="woken before the clock, presumably by the source"
  fi
  echo "$into: back after $elapsed seconds, $verdict; wakeup IRQ $(cat /sys/power/pm_wakeup_irq 2>/dev/null || echo unknown)." \
    | tee "$into/result.txt"
}

wake_sources_test() {
  if ! grep -qw s2idle /sys/power/mem_sleep; then
    echo "--wake-sources: this kernel offers no s2idle ($(cat /sys/power/mem_sleep))." | tee wake-missing.txt
    return
  fi
  set_knob /sys/power/pm_debug_messages 1
  inhibit handle-power-key:handle-lid-switch "waking from suspend by each source" ||
    echo "No systemd-inhibit: logind may act on the power button and the lid." | tee wake-inhibit-missing.txt
  echo "Waking from suspend to idle five ways, a few minutes. If what you do does not wake the laptop,"
  echo "the real-time clock does after 90 seconds. If a power menu opens afterward, close it with Escape."
  wake_from wake-key "press Shift on the keyboard"
  wake_from wake-power-button "press the power button briefly, well under a second: holding it forces the laptop off"
  wake_from wake-lid "close the lid, wait 5 seconds and open it"
  wake_from wake-ac "plug in the AC adapter, or unplug it if it is plugged in"
  echo "Put the AC adapter back as it was if what follows should run on battery."
  wake_from wake-usb "plug a USB device, such as a mouse or a flash drive, into a port"
  restore
}

# The codec's and amplifiers' registers through regmap, which reads only those their drivers
# declare readable and skips those whose reading has side effects (precious registers).
audio_registers() {
  local into="$1" map name
  for map in "$debugfs"/regmap/*; do
    [ -r "$map/registers" ] || continue
    name=$(basename "$map")
    case "$name" in
      *cs42l43*|*cs35l56*|*sdw*|*spi*) capture "$into/regmap-${name//[:\/]/-}.txt" cat "$map/registers" ;;
    esac
  done
}

# The SoundWire debugfs files whose mode lets them be read, the controllers' and peripherals'
# registers among them (the rest act only when written), and the DSP firmware's version and
# registers, of the SOF files that are not whole memory windows or streams.
audio_debugfs() {
  local into="$1" file name
  mkdir -p "$into"
  if [ -d "$debugfs/soundwire" ]; then
    find "$debugfs/soundwire" -maxdepth 3 -type f -perm /0444 | while read -r file; do
      name=${file#"$debugfs/soundwire/"}
      capture "$into/soundwire/${name//[:\/]/-}.txt" cat "$file"
    done
  fi
  capture "$into/sof-files.txt" ls -la "$debugfs/sof"
  for name in fw_version fw_regs; do
    [ -r "$debugfs/sof/$name" ] || continue
    cat "$debugfs/sof/$name" > "$into/sof-$name.bin" 2> "$into/sof-$name-error.txt"
    od -Ax -tx1 -v "$into/sof-$name.bin" > "$into/sof-$name.txt"
  done
}

# Booted with legacy HD Audio (snd_intel_dspcfg.dsp_driver=1): the codecs and ELDs, and which
# HDMI device, if any, plays on a monitor on USB-C.
hda_audio_test() {
  local codec card id device answer tried=0
  echo "Sound in legacy HD Audio mode: the codecs, and HDMI on a monitor."
  mkdir -p audio/hda
  capture audio/hda/cards.txt cat /proc/asound/cards
  for codec in /proc/asound/card*/codec#* /proc/asound/card*/eld#*; do
    [ -r "$codec" ] && cp "$codec" "audio/hda/$(basename "$(dirname "$codec")")-$(basename "$codec" | tr '#' '-').txt"
  done
  have aplay && capture audio/hda/aplay.txt aplay -l
  marker "audio-hda"
  read -r -p "Is a monitor with speakers plugged in over USB-C? [y/N] " answer
  case "$answer" in
    [yY]*) ;;
    *) echo "No monitor, so nothing was played." > audio/hda/playback.txt
       dmesg_since "audio-hda" > audio/hda/dmesg.txt
       return ;;
  esac
  if ! have speaker-test; then
    echo "No speaker-test (alsa-utils), so nothing was played." | tee audio/hda/playback.txt
    return
  fi
  for card in /proc/asound/card[0-9]*; do
    ls "$card"/eld#* > /dev/null 2>&1 || continue
    id=$(cat "$card/id")
    for device in 0 1 2; do
      tried=1
      echo "Playing a tone on hdmi:CARD=$id,DEV=$device; listen to the monitor."
      capture "audio/hda/speaker-test-$id-$device.txt" timeout 20 speaker-test -c 2 -t sine -l 1 \
        -D "hdmi:CARD=$id,DEV=$device"
      read -r -p "Did the monitor play it? [y/N] " answer
      case "$answer" in [yY]*) answer="played" ;; *) answer="did not play" ;; esac
      echo "hdmi:CARD=$id,DEV=$device $answer" | tee -a audio/hda/playback.txt
    done
  done
  [ "$tried" -eq 1 ] || echo "No card has an HDMI codec (no eld# file), so nothing was played." \
    | tee audio/hda/playback.txt
  dmesg_since "audio-hda" > audio/hda/dmesg.txt
}

# The codec, amplifiers, SoundWire and DSP firmware while a tone plays through PipeWire, with
# their drivers' debug messages and trace events; then the UCM configuration, the amplifiers'
# calibration and the SoundWire devices' sysfs files.
audio_test() {
  local module player card
  if grep -qE '(^| )snd_intel_dspcfg\.dsp_driver=1( |$)' /proc/cmdline; then
    hda_audio_test
    return
  fi
  echo "Sound: the codec, amplifiers, SoundWire and DSP firmware while a tone plays."
  mkdir -p audio
  for module in snd_sof snd_sof_intel_hda_common snd_sof_intel_hda_generic; do
    [ -d "/sys/module/$module" ] && dyndbg_on "module $module"
  done
  dyndbg_on 'file drivers/soundwire/*'
  printf '%s\n' "${dyndbg_queries[@]}" > audio/dynamic-debug.txt
  start_trace 32768 sof sof_intel soundwire ||
    echo "No sof, sof_intel or soundwire trace events, so nothing is traced." > audio/trace-missing.txt
  marker "audio-sof"
  if [ -z "${SUDO_USER:-}" ] || ! have speaker-test; then
    echo "--audio plays through PipeWire, so it needs speaker-test (alsa-utils) and sudo from the desktop session." \
      | tee audio/playback-missing.txt
  else
    echo "A 440 Hz tone will play through the speakers at the current volume: the left channel, then"
    echo "the right, twice."
    read -r -p "Set a comfortable volume, then press Enter. "
    as_user timeout 60 speaker-test -c 2 -t sine -f 440 -l 2 > audio/speaker-test.txt 2>&1 &
    player=$!
    background+=("$player")
    sleep 2
    audio_registers audio/playing
    audio_debugfs audio/playing
    wait "$player"
    echo "(exit status $?)" >> audio/speaker-test.txt
    forget "$player"
    audio_registers audio/after
  fi
  stop_trace audio/trace
  dmesg_since "audio-sof" > audio/dmesg.txt
  restore

  if have alsaucm; then
    for card in /proc/asound/card[0-9]*; do
      [ -r "$card/id" ] && capture "audio/ucm-$(cat "$card/id").txt" alsaucm -c "hw:${card##*card}" dump text
    done
  fi
  mkdir -p audio/uefi
  for variable in /sys/firmware/efi/efivars/CirrusSmartAmpCalibrationData-*; do
    [ -f "$variable" ] && cp "$variable" "audio/uefi/$(basename "$variable").bin"
  done
  capture audio/uefi/variables-hex.txt sh -c 'for f in audio/uefi/*.bin; do echo "== $f"; od -An -tx1 -v "$f"; done'
  capture audio/soundwire-sysfs.txt sh -c '
    for device in /sys/bus/soundwire/devices/*; do
      [ -e "$device" ] || continue
      echo "== $(basename "$device") driver $(basename "$(readlink "$device/driver" 2>/dev/null)" 2>/dev/null)"
      find "$device/" -maxdepth 4 -type f -readable ! -name uevent -exec grep -sH . {} + 2>/dev/null | sed "s|$device/|  |"
    done'
}

machine
firmware_tables
processor
thermal
pci
usb
buses
sound
storage
platform
sleep_states sleep
[ "$platform" -eq 1 ] && platform_test
[ "$keys" -eq 1 ] && keys_test
[ "$touchpad" -eq 1 ] && touchpad_test
[ "$touchpad_i2c" -eq 1 ] && touchpad_i2c_test
[ "$audio" -eq 1 ] && audio_test
[ "$suspend" -eq 1 ] && suspend_test
[ "$wake_sources" -eq 1 ] && wake_sources_test
[ "$idle_states" -eq 1 ] && idle_test
[ "$s2idle_isolate" -eq 1 ] && s2idle_isolate_test
idle

echo "Done. Copy $PWD to the Mac."
