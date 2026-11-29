#!/usr/bin/env bash
#
# Collects what the Wi-Fi plan (drivers/wireless.md) needs from Linux on a laptop with an Intel
# card: its PCI description, firmware, radio capabilities, regulatory state and nearby networks, and
# with --trace, every iwlwifi host command and notification across a disconnect and reconnect.
#
#   sudo tools/capture-wifi-linux.sh [--trace] [--interface <name>] [directory]
#
# The interface is the first wireless one unless --interface names another.
# The trace holds the session's pairwise and group keys; keep it within this work. Nothing here
# reads the network's passphrase.
set -u

interface=""
trace=0
directory=""
while [ $# -gt 0 ]; do
  case "$1" in
    --trace) trace=1 ;;
    --interface) interface="$2"; shift ;;
    -h|--help) sed -n 3,12p "$0"; exit 0 ;;
    *) directory="$1" ;;
  esac
  shift
done

if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root: scanning, debugfs and tracing need it." >&2
  exit 1
fi

directory="${directory:-wifi-capture-$(date +%Y%m%d-%H%M%S)}"
mkdir -p "$directory"
cd "$directory" || exit 1

# Runs a command into a file, recording a failure in the file rather than stopping.
capture() {
  local file="$1"; shift
  { echo "\$ $*"; "$@" 2>&1 || echo "(exit status $?)"; } > "$file"
}

if [ -z "$interface" ]; then
  for net in /sys/class/net/*; do
    [ -e "$net/phy80211" ] && { interface=$(basename "$net"); break; }
  done
fi
device=$(basename "$(readlink -f "/sys/class/net/$interface/device")" 2>/dev/null)
if [ -z "$device" ]; then
  echo "No device behind $interface; pass --interface." >&2
  exit 1
fi
echo "Interface $interface is PCI $device; writing to $PWD"

# The device.
capture uname.txt uname -a
capture lspci.txt lspci -vvv -nn -s "$device"
capture lspci-tree.txt lspci -tv
group=$(basename "$(readlink -f "/sys/bus/pci/devices/$device/iommu_group")" 2>/dev/null)
capture iommu-group.txt ls -l "/sys/kernel/iommu_groups/$group/devices"
capture dmesg-iwlwifi.txt sh -c "dmesg | grep -iE 'iwlwifi|iwlmvm|iwlmld|$interface|wlan|cfg80211|rfkill'"
# The op mode, iwlmvm for the 9260's generation and iwlmld for Wi-Fi 7 cards, is whichever loaded.
opmodes=$(lsmod | awk '$1 == "iwlmvm" || $1 == "iwlmld" {print $1}')
parameters="/sys/module/iwlwifi/parameters/*"
for opmode in $opmodes; do
  parameters="$parameters /sys/module/$opmode/parameters/*"
done
capture modinfo.txt sh -c "modinfo iwlwifi; for m in $opmodes; do modinfo \$m; done"
capture module-parameters.txt sh -c "for f in $parameters; do echo \"\$f = \$(cat \"\$f\" 2>/dev/null)\"; done"

# The firmware Linux loaded, by the name in its log, and every version of it installed with its
# PNVM, the per-platform settings file loaded beside it.
firmware=$(dmesg | grep -o 'loaded firmware version [^ ]* [^ ]*\.ucode' | tail -1 | awk '{print $5}')
{
  echo "Loaded: ${firmware:-unknown}"
  dmesg | grep -iE 'pnvm|reduce_power|loaded firmware'
  prefix=${firmware#iwlwifi-}
  prefix=${prefix%-*.ucode}
  if [ -n "$prefix" ]; then
    for file in /usr/lib/firmware/iwlwifi-"$prefix"*; do
      [ -e "$file" ] && sha256sum "$file"
    done
  fi
} > firmware.txt 2>&1

# The radio.
capture iw-list.txt iw list
capture iw-reg.txt iw reg get
capture rfkill.txt rfkill list
debugfs=/sys/kernel/debug/iwlwifi/$device
if [ -d "$debugfs" ]; then
  capture debugfs-listing.txt find "$debugfs" -maxdepth 2
  mkdir -p nvm
  # Only the NVM and version files: other debugfs entries act when read or written.
  for file in "$debugfs"/iwl*/nvm_* "$debugfs"/iwl*/fw_ver; do
    [ -r "$file" ] && cp "$file" "nvm/$(basename "$file")" 2>/dev/null
  done
else
  echo "No $debugfs: mount debugfs or enable CONFIG_IWLWIFI_DEBUGFS." > debugfs-listing.txt
fi

# The network.
capture link.txt iw dev "$interface" link
capture station.txt iw dev "$interface" station dump
capture interface.txt iw dev "$interface" info
capture scan.txt iw dev "$interface" scan
if command -v iwctl > /dev/null; then
  capture iwctl-station.txt iwctl station "$interface" show
  capture iwctl-networks.txt iwctl station "$interface" get-networks
fi
capture ip.txt ip address show "$interface"

# The security each network offers, from the scan's RSN elements.
awk '/^BSS /{bss=$2} /SSID:/{ssid=$0} /Authentication suites:/{print bss, ssid, "|", $0}' \
  scan.txt > security.txt

if [ "$trace" -eq 1 ]; then
  if ! command -v trace-cmd > /dev/null; then
    echo "--trace needs trace-cmd." >&2
  elif ! grep -q '^iwlwifi:' /sys/kernel/tracing/available_events 2>/dev/null; then
    echo "--trace needs CONFIG_IWLWIFI_DEVICE_TRACING; no iwlwifi events." >&2
  else
    echo "Tracing a disconnect and reconnect for 30 seconds."
    trace-cmd record -o trace.dat -e iwlwifi -e iwlwifi_msg -e iwlwifi_ucode \
      -e mac80211 -e cfg80211 sleep 30 > trace-record.txt 2>&1 &
    recorder=$!
    sleep 3
    iw dev "$interface" disconnect
    # iwd and NetworkManager rejoin on their own; give them the rest of the window.
    wait "$recorder"
    trace-cmd report -i trace.dat > trace.txt 2> trace-report-errors.txt
    capture link-after.txt iw dev "$interface" link
    capture dmesg-after.txt sh -c "dmesg | grep -iE 'iwlwifi|$interface' | tail -50"
  fi
fi

echo "Done: $PWD"
