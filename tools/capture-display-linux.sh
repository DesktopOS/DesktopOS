#!/usr/bin/env bash
#
# Collects, for lighting displays besides the panel (drivers/amdgpu/README.md, The HDMI port and
# DisplayPort displays), what Linux shows on the laptop with a monitor on its HDMI or USB-C port:
# each connector's state and EDID, the dual-mode adaptor's identification, a DisplayPort sink's
# DPCD, the USB-C ports' Type-C state (the partner, its alternate modes and the DisplayPort pin
# assignment) and the UCSI and Type-C drivers' messages, amdgpu's report of its pipes, clocks and
# links, and register traces of amdgpu lighting the monitor and of the monitor being unplugged and
# plugged in again.
#
#   sudo tools/capture-display-linux.sh [--no-hotplug] [directory]
#
# Run it twice, with the monitor plugged in before Linux starts each time:
#
# 1. Booted with modprobe.blacklist=amdgpu log_buf_len=16M added to the kernel command line, from
#    a text console with nothing graphical running. The script loads amdgpu without letting it
#    bind, binds the GPU with tracing on, and so traces the probe in which the console lights
#    every connected display; then it traces an unplug and a replug.
# 2. Booted normally, from a terminal in the desktop session, for the pipes as a compositor sets
#    them up, and an unplug and replug the compositor handles.
#
# EDIDs hold the monitor's serial number; keep the capture within this work.
set -u

hotplug=1
directory=""
while [ $# -gt 0 ]; do
  case "$1" in
    --no-hotplug) hotplug=0 ;;
    -h|--help) sed -n 3,19p "$0"; exit 0 ;;
    *) directory="$1" ;;
  esac
  shift
done

if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root: loading amdgpu, tracing and debugfs need it." >&2
  exit 1
fi

tracing=/sys/kernel/tracing
[ -d "$tracing/events" ] || mount -t tracefs nodev "$tracing"
debugfs=/sys/kernel/debug
[ -d "$debugfs/dri" ] || mount -t debugfs nodev "$debugfs"

gpu=""
for device in /sys/bus/pci/devices/*; do
  if [ "$(cat "$device/vendor")" = 0x1002 ] && [ "$(cut -c1-4 < "$device/class")" = 0x03 ]; then
    gpu=$(basename "$device")
    break
  fi
done
if [ -z "$gpu" ]; then
  echo "No AMD display controller found." >&2
  exit 1
fi

directory="${directory:-display-capture-$(date +%Y%m%d-%H%M%S)}"
mkdir -p "$directory"
cd "$directory" || exit 1
echo "The GPU is $gpu; writing to $PWD"

# Runs a command into a file, recording a failure in the file rather than stopping.
capture() {
  local file="$1"; shift
  { echo "\$ $*"; "$@" 2>&1 || echo "(exit status $?)"; } > "$file"
}

# The Type-C and UCSI drivers' debug messages into dmesg, where this kernel has dynamic debug.
dynamic_debug="$debugfs/dynamic_debug/control"
if [ -w "$dynamic_debug" ]; then
  for module in typec typec_ucsi ucsi_acpi typec_displayport; do
    echo "module $module +p" > "$dynamic_debug" 2>/dev/null
  done
fi

# Leaves tracing, PCI binding and DRM's logging as they were, however the script ends.
drm_debug=/sys/module/drm/parameters/debug
original_debug=$(cat "$drm_debug" 2>/dev/null || echo 0)
original_buffer=$(awk '{print $1}' "$tracing/buffer_size_kb")
enabled=()
restore() {
  echo 0 > "$tracing/tracing_on"
  for event in "${enabled[@]}"; do
    echo 0 > "$tracing/events/$event/enable"
  done
  echo "$original_buffer" > "$tracing/buffer_size_kb"
  echo 1 > /sys/bus/pci/drivers_autoprobe
  [ -w "$drm_debug" ] && echo "$original_debug" > "$drm_debug"
}
trap restore EXIT

marker() {
  echo "$*" > "$tracing/trace_marker"
}

# amdgpu's register accesses and interrupts, and the display manager's pipe and clock reports
# where this kernel has them. A module's events exist only once it is loaded.
start_trace() {
  echo 0 > "$tracing/tracing_on"
  echo > "$tracing/trace"
  echo 32768 > "$tracing/buffer_size_kb"
  enabled=()
  for event in amdgpu/amdgpu_device_rreg amdgpu/amdgpu_device_wreg amdgpu/amdgpu_iv \
      amdgpu_dm/amdgpu_dm_dc_pipe_state amdgpu_dm/amdgpu_dm_dc_clocks_state \
      amdgpu_dm/amdgpu_dm_dce_clocks_state; do
    if [ -w "$tracing/events/$event/enable" ]; then
      echo 1 > "$tracing/events/$event/enable"
      enabled+=("$event")
    fi
  done
  echo 1 > "$tracing/tracing_on"
}

stop_trace() {
  local name="$1"
  echo 0 > "$tracing/tracing_on"
  for event in "${enabled[@]}"; do
    echo 0 > "$tracing/events/$event/enable"
  done
  printf '%s\n' "${enabled[@]}" > "$name-trace-events.txt"
  grep -H overrun "$tracing"/per_cpu/cpu*/stats > "$name-trace-overruns.txt"
  gzip -c "$tracing/trace" > "$name-trace.txt.gz"
  echo "Wrote $name-trace.txt.gz"
}

# What Linux and amdgpu report of the displays at one moment, into a directory of its own.
snapshot() {
  local stage="$1" connector name dri bus file
  mkdir -p "$stage"
  capture "$stage/connectors.txt" sh -c '
    for connector in /sys/class/drm/card*-*; do
      [ -e "$connector/status" ] || continue
      echo "$(basename "$connector"): $(cat "$connector/status"), $(cat "$connector/enabled"),\
 dpms $(cat "$connector/dpms"), ddc $(basename "$(readlink -f "$connector/ddc" 2>/dev/null)")"
      sed "s/^/  /" "$connector/modes"
    done'
  # sysfs reports the EDID's size as zero, so it is read to find out whether there is one.
  for connector in /sys/class/drm/card*-*; do
    [ -e "$connector/edid" ] || continue
    name=$(basename "$connector")
    cat "$connector/edid" > "$stage/edid-$name.bin"
    if [ ! -s "$stage/edid-$name.bin" ]; then
      rm "$stage/edid-$name.bin"
      continue
    fi
    if command -v edid-decode > /dev/null; then
      capture "$stage/edid-$name.txt" edid-decode "$connector/edid"
    fi
  done

  for dri in "$debugfs"/dri/[0-9]*; do
    grep -q amdgpu "$dri/name" 2>/dev/null || continue
    # Only files that report: others here act when read, one of them resetting the GPU.
    for file in state amdgpu_dm_dtn_log amdgpu_pm_info amdgpu_dm_capabilities; do
      [ -r "$dri/$file" ] && capture "$stage/debugfs-$file.txt" cat "$dri/$file"
    done
    for connector in "$dri"/*/; do
      [ -e "$connector/output_bpc" ] || continue
      name=$(basename "$connector")
      for file in link_settings phy_settings output_bpc vrr_range internal_display; do
        [ -r "$connector/$file" ] && capture "$stage/debugfs-$name-$file.txt" cat "$connector/$file"
      done
    done
    break
  done

  # A DP++ output's dual-mode adaptor answers at I2C address 0x40 with "DP-HDMI ADAPTOR" and its
  # type, which says how fast a TMDS clock it passes; nothing answers there otherwise.
  if command -v i2cdump > /dev/null; then
    modprobe i2c-dev
    for connector in /sys/class/drm/card*-*; do
      case "$connector" in *eDP*) continue ;; esac
      [ "$(cat "$connector/status" 2>/dev/null)" = connected ] || continue
      bus=$(basename "$(readlink -f "$connector/ddc" 2>/dev/null)")
      case "$bus" in i2c-*) ;; *) continue ;; esac
      capture "$stage/dual-mode-$(basename "$connector").txt" \
        i2cdump -y -r 0x00-0x1f "${bus#i2c-}" 0x40 b
    done
  fi

  # A DisplayPort sink's DPCD through DRM's AUX character devices: the receiver capabilities, the
  # link as set, the link's status, the power state and DisplayPort 1.3's extended capabilities.
  for aux in /sys/class/drm_dp_aux_dev/drm_dp_aux*; do
    [ -e "$aux" ] || continue
    name=$(basename "$aux")
    capture "$stage/dpcd-$name.txt" sh -c "
      echo \"name: \$(cat $aux/name)\"
      for range in 0x000:256 0x100:16 0x200:16 0x600:1 0x2200:16; do
        echo \"== \${range%%:*}\"
        dd if=/dev/$name bs=1 skip=\$((\${range%%:*})) count=\${range##*:} status=none | od -An -tx1 -v
      done"
  done

  # The USB-C ports as the Type-C class sees them: each port, partner, cable and alternate mode
  # with its attributes (a DisplayPort mode's configuration and pin assignment among them).
  capture "$stage/typec.txt" sh -c '
    for object in /sys/class/typec/* /sys/class/typec/*/*; do
      [ -d "$object" ] || continue
      echo "== $object"
      for file in "$object"/*; do
        [ -f "$file" ] && [ -r "$file" ] && echo "  $(basename "$file"): $(cat "$file" 2>&1 | head -c 200)"
      done
    done
    for mode in /sys/bus/typec/devices/*; do
      echo "== $mode"
      for file in "$mode"/* "$mode"/displayport/*; do
        [ -f "$file" ] && [ -r "$file" ] && echo "  ${file#$mode/}: $(cat "$file" 2>&1 | head -c 200)"
      done
    done'
  capture "$stage/usb.txt" sh -c 'lsusb -t; lsmod | grep -Ei "ucsi|typec|tps6598|roles"; ls /sys/bus/acpi/devices | grep -Ei "USBC|PNP0CA0"'

  capture "$stage/eld.txt" sh -c 'for eld in /proc/asound/card*/eld#*; do echo "== $eld"; cat "$eld"; done'
  if pgrep -x Hyprland > /dev/null && [ -n "${SUDO_USER:-}" ]; then
    capture "$stage/hyprland-monitors.txt" sudo -u "$SUDO_USER" \
      XDG_RUNTIME_DIR="/run/user/$(id -u "$SUDO_USER")" hyprctl -i 0 monitors all
  fi
  capture "$stage/dmesg.txt" dmesg
}

capture uname.txt uname -a
capture cmdline.txt cat /proc/cmdline
capture lspci.txt lspci -nnk -d 1002:

if [ -e "/sys/bus/pci/devices/$gpu/driver" ]; then
  echo "$(basename "$(readlink -f "/sys/bus/pci/devices/$gpu/driver")") already drives $gpu," \
    "so its probe is not traced; this run records the session's displays."
  stage=session
  [ -w "$drm_debug" ] && echo 0x04 > "$drm_debug"
else
  read -r -p "Did the monitor show anything (the HP logo, the boot menu) before Linux started? " seen
  echo "$seen" > firmware-lit-monitor.txt
  if pgrep -x Hyprland > /dev/null; then
    echo "A Hyprland is running; end it first, since amdgpu takes the screen from it." >&2
    exit 1
  fi
  echo "Loading amdgpu without binding it."
  echo 0 > /sys/bus/pci/drivers_autoprobe
  if ! modprobe amdgpu; then
    echo "modprobe amdgpu failed." >&2
    exit 1
  fi
  # KMS, driver and atomic messages for the probe; the console is quiet enough for them.
  echo 0x1e > "$drm_debug"
  start_trace
  marker "binding $gpu"
  echo "Binding $gpu with tracing on, then waiting 15 seconds for the console to light the displays."
  echo "$gpu" > /sys/bus/pci/drivers/amdgpu/bind
  sleep 15
  marker "probe traced"
  stop_trace probe
  echo 1 > /sys/bus/pci/drivers_autoprobe
  echo 0x04 > "$drm_debug"
  stage=probed
fi

snapshot "$stage"

if [ "$hotplug" -eq 1 ]; then
  start_trace
  marker "unplug asked for"
  read -r -p "Unplug the monitor's cable at the laptop, wait until the monitor says it has no signal, then press Enter. "
  marker "unplugged"
  sleep 2
  snapshot unplugged
  marker "replug asked for"
  read -r -p "Plug it back in, wait until the picture is back on the monitor, then press Enter. "
  sleep 3
  marker "replugged"
  stop_trace hotplug
  snapshot replugged
fi

echo "Done. Copy $PWD to the Mac."
