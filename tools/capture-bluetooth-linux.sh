#!/usr/bin/env bash
#
# Collects what the Bluetooth plan (drivers/bluetooth.md) needs from Linux on a laptop with an
# Intel controller, on USB (btusb) or on PCIe (btintel_pcie, Intel's integrated controllers from
# Lunar Lake on): the controller's bus description, firmware and identity, the paired devices and
# their report descriptors, and with --trace, a btmon capture across reloading the controller's
# driver and the mouse reconnecting.
#
#   sudo tools/capture-bluetooth-linux.sh [--trace] [--seconds 60] [directory]
#
# --trace stops Bluetooth while the driver reloads, then records the paired devices again into
# after-trace/. A reload of btusb finds the controller's firmware still running; to record its
# download, boot once with modprobe.blacklist=btusb (or btintel_pcie). To record pairing, remove
# the mouse with `bluetoothctl remove <address>` inside the window and pair it again. The trace
# holds the bonds' keys; keep it within this work.
set -u

trace=0
seconds=60
directory=""
while [ $# -gt 0 ]; do
  case "$1" in
    --trace) trace=1 ;;
    --seconds) seconds="$2"; shift ;;
    -h|--help) sed -n 3,15p "$0"; exit 0 ;;
    *) directory="$1" ;;
  esac
  shift
done

if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root: the bus descriptions, btmgmt and btmon need it." >&2
  exit 1
fi

directory="${directory:-bluetooth-capture-$(date +%Y%m%d-%H%M%S)}"
mkdir -p "$directory"
cd "$directory" || exit 1
echo "Writing to $PWD"

# Runs a command into a file, recording a failure in the file rather than stopping.
capture() {
  local file="$1"; shift
  { echo "\$ $*"; "$@" 2>&1 || echo "(exit status $?)"; } > "$file"
}

# The device: each controller Linux registered and the driver of the device under it, then every
# USB interface of class e0 (wireless controller) with the device it belongs to.
capture uname.txt uname -a
capture lsusb.txt lsusb
capture lsusb-tree.txt lsusb -t
drivers=""
: > controllers.txt
for hci in /sys/class/bluetooth/hci*; do
  [ -e "$hci/device" ] || continue
  parent=$(readlink -f "$hci/device")
  driver=$(basename "$(readlink "$parent/driver")" 2>/dev/null)
  echo "$(basename "$hci") on $parent, driver $driver" >> controllers.txt
  case " $drivers " in *" $driver "*) ;; *) drivers="$drivers $driver" ;; esac
  if [ -e "$parent/vendor" ] && [ -e "$parent/class" ]; then
    capture "lspci-$(basename "$hci").txt" lspci -vvv -nn -s "$(basename "$parent")"
  fi
done
: > usb-devices.txt
for interface in /sys/bus/usb/devices/*:*; do
  [ "$(cat "$interface/bInterfaceClass" 2>/dev/null)" = "e0" ] || continue
  device=$(dirname "$(readlink -f "$interface")")
  id="$(cat "$device/idVendor"):$(cat "$device/idProduct")"
  echo "$(basename "$interface") is $id at $device, driver $(basename "$(readlink -f "$interface/driver")" 2>/dev/null)" \
    >> usb-devices.txt
  grep -qx "$id" usb-ids.txt 2>/dev/null || echo "$id" >> usb-ids.txt
done
if [ -s usb-ids.txt ]; then
  while read -r id; do
    capture "lsusb-v-${id/:/-}.txt" lsusb -v -d "$id"
  done < usb-ids.txt
fi
if [ ! -s controllers.txt ] && [ ! -s usb-ids.txt ]; then
  echo "No Bluetooth controller: check rfkill.txt and the BIOS's wireless settings." | tee -a controllers.txt
fi
capture rfkill.txt rfkill list
capture dmesg-bluetooth.txt sh -c "dmesg | grep -iE 'bluetooth|btusb|btintel|hci[0-9]'"
capture modinfo.txt sh -c 'modinfo btusb; modinfo btintel; modinfo btintel_pcie'
capture module-parameters.txt sh -c \
  'for f in /sys/module/btusb/parameters/* /sys/module/btintel/parameters/* /sys/module/btintel_pcie/parameters/*; do
     echo "$f = $(cat "$f" 2>/dev/null)"; done'

# The firmware Linux loaded, by the names in its log, with the installed files of those names.
{
  echo "Named in the log:"
  dmesg | grep -oE 'intel/ibt-[^ ]*\.(sfi|ddc)' | sort -u
  for name in $(dmesg | grep -oE 'intel/ibt-[^ ]*\.(sfi|ddc)' | sort -u); do
    for file in /usr/lib/firmware/"$name" /usr/lib/firmware/"$name".zst /usr/lib/firmware/"$name".xz; do
      [ -e "$file" ] && sha256sum "$file"
    done
  done
} > firmware.txt 2>&1

# The controller.
capture btmgmt-info.txt btmgmt info
capture bluetoothctl-show.txt bluetoothctl show
if command -v hciconfig > /dev/null; then
  capture hciconfig.txt hciconfig -a
  capture hciconfig-features.txt hciconfig hci0 features
fi

# Paired devices, what each says about itself, and the report descriptors of the Bluetooth HID
# devices connected now (bus 0005 in the HID identifier), into the directory given.
paired_devices() {
  local into="$1"
  mkdir -p "$into/devices" "$into/hid"
  bluetoothctl devices Paired > "$into/paired.txt" 2>&1
  while read -r _ address _; do
    [ -n "$address" ] && capture "$into/devices/${address//:/-}.txt" bluetoothctl info "$address"
  done < <(grep '^Device ' "$into/paired.txt")
  for node in /sys/class/hidraw/hidraw*; do
    [ -e "$node" ] || continue
    if grep -q '^HID_ID=0005:' "$node/device/uevent" 2>/dev/null; then
      name=$(basename "$node")
      cp "$node/device/uevent" "$into/hid/$name.uevent"
      cp "$node/device/report_descriptor" "$into/hid/$name.descriptor"
      od -An -tx1 -v "$into/hid/$name.descriptor" > "$into/hid/$name.descriptor.txt"
    fi
  done
}
paired_devices .

if [ "$trace" -eq 1 ]; then
  if ! command -v btmon > /dev/null; then
    echo "--trace needs btmon, from BlueZ." >&2
  else
    drivers=${drivers:- btusb}
    echo "Tracing for $seconds seconds.$drivers reloads now; once it is back, move the mouse to wake it."
    btmon -w trace.btsnoop > /dev/null 2>&1 &
    monitor=$!
    sleep 2
    for driver in $drivers; do
      modprobe -r "$driver" 2>/dev/null
      modprobe "$driver"
    done
    sleep "$seconds"
    kill -INT "$monitor"
    wait "$monitor" 2>/dev/null
    btmon -r trace.btsnoop > trace.txt 2>&1
    capture dmesg-after.txt sh -c "dmesg | grep -iE 'bluetooth|btusb|btintel' | tail -80"
    paired_devices after-trace
  fi
fi

echo "Done: $PWD"
