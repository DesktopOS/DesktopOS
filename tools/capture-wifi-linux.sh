#!/usr/bin/env bash
#
# Collects what the Wi-Fi plan (drivers/wireless.md) needs from Linux on a laptop with an Intel
# card: its PCI description, firmware, radio capabilities, regulatory state and nearby networks,
# and the transport's queues, interrupt counts and registers as its driver reports them. With
# --trace, it records every iwlwifi host command and notification across a disconnect and
# reconnect. With --trace-load, it reloads iwlwifi with its information and firmware messages on
# and records, into load/, from binding the card until it joins the network: host commands and
# notifications, register and periphery accesses, interrupts, the firmware's log and cfg80211's
# calls, with the time the join took.
#
#   sudo tools/capture-wifi-linux.sh [--trace] [--trace-load] [--interface <name>] [directory]
#
# The interface is the first wireless one unless --interface names another. --trace-load takes the
# network away until the card joins again, up to a minute.
# Both traces hold the session's pairwise and group keys; keep them within this work. Nothing here
# reads the network's passphrase.
set -u

interface=""
trace=0
trace_load=0
directory=""
while [ $# -gt 0 ]; do
  case "$1" in
    --trace) trace=1 ;;
    --trace-load) trace_load=1 ;;
    --interface) interface="$2"; shift ;;
    -h|--help) sed -n 3,17p "$0"; exit 0 ;;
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

# Writes a line to the kernel log, and prints the kernel log from the last such line on.
marker() {
  echo "capture: $*" > /dev/kmsg
}
dmesg_since() {
  dmesg | awk -v line="capture: $1" 'index($0, line) { found = NR; buffer = "" } found { buffer = buffer $0 "\n" } END { printf "%s", buffer }'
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

# iwlwifi's debug mask for --trace-load: IWL_DL_INFO (0x00000001) and IWL_DL_FW (0x00010000), as
# drivers/net/wireless/intel/iwlwifi/iwl-debug.h in Linux defines them.
load_debug=0x00010001
tracing=/sys/kernel/tracing

# Leaves PCI probing, iwlwifi's debug mask and the card's driver as they were however the script
# ends, stopping a --trace-load recording that is still running.
load_recorder=""
autoprobe=""
original_debug=""
reloading=0
restore() {
  if [ -n "$load_recorder" ]; then
    touch load/stop
    wait "$load_recorder" 2>/dev/null
    load_recorder=""
  fi
  if [ -n "$autoprobe" ]; then
    echo "$autoprobe" > /sys/bus/pci/drivers_autoprobe
    autoprobe=""
  fi
  if [ "$reloading" -eq 1 ]; then
    [ -e "/sys/bus/pci/devices/$device/driver" ] || { modprobe iwlwifi; sleep 2; }
    [ -e "/sys/bus/pci/devices/$device/driver" ] || echo "$device" > /sys/bus/pci/drivers/iwlwifi/bind
    reloading=0
  fi
  if [ -n "$original_debug" ]; then
    echo "$original_debug" > /sys/module/iwlwifi/parameters/debug 2>/dev/null
    original_debug=""
  fi
}
trap restore EXIT
trap 'exit 130' INT TERM HUP

# Unloads iwlwifi and its op mode and loads iwlwifi again with the debug mask above, without
# letting it bind the card: its trace events exist only while it is loaded. Then it traces from
# binding the card until the interface is connected or a minute passes.
trace_load() {
  local module event system answer start connected="" deadline i events=() names=()
  mkdir -p load
  original_debug=$(cat /sys/module/iwlwifi/parameters/debug 2>/dev/null || echo 0)
  echo "Reloading iwlwifi; the network drops until the card joins again, up to a minute."
  reloading=1
  for module in iwlmld iwlmvm iwlwifi; do
    if lsmod | awk '{print $1}' | grep -qx "$module"; then
      modprobe -r "$module" >> load/modprobe.txt 2>&1
    fi
  done
  autoprobe=$(cat /sys/bus/pci/drivers_autoprobe)
  echo 0 > /sys/bus/pci/drivers_autoprobe
  modprobe cfg80211 >> load/modprobe.txt 2>&1
  if ! modprobe iwlwifi debug="$load_debug" >> load/modprobe.txt 2>&1; then
    echo "--trace-load: modprobe iwlwifi failed (load/modprobe.txt)." >&2
    return
  fi

  # Host commands, notifications and firmware events, not frames: iwlwifi_dev_tx and mac80211
  # come once per frame. The interrupt and ICT events belong to iwlwifi_io, with the register and
  # periphery accesses.
  for event in iwlwifi:iwlwifi_dev_hcmd iwlwifi:iwlwifi_dev_rx iwlwifi:iwlwifi_dev_ucode_event; do
    grep -qx "$event" "$tracing/available_events" && { events+=(-e "$event"); names+=("$event"); }
  done
  for system in iwlwifi_io iwlwifi_ucode iwlwifi_msg cfg80211; do
    grep -q "^$system:" "$tracing/available_events" && { events+=(-e "$system"); names+=("$system"); }
  done
  printf '%s\n' "${names[@]}" > load/events.txt
  # trace-cmd records until the command it runs ends, which is when load/stop appears.
  rm -f load/stop
  trace-cmd record -o load/trace.dat -b 100000 "${events[@]}" \
    sh -c 'while [ ! -e load/stop ]; do sleep 0.2; done' > load/trace-record.txt 2>&1 &
  load_recorder=$!
  # trace-cmd turns the events and tracing on once its buffers are ready.
  for ((i = 0; i < 30; i++)); do
    [ "$(cat "$tracing/tracing_on")" = 1 ] &&
      [ "$(cat "$tracing/events/iwlwifi/iwlwifi_dev_hcmd/enable" 2>/dev/null)" = 1 ] && break
    sleep 1
  done
  sleep 1

  echo "$autoprobe" > /sys/bus/pci/drivers_autoprobe
  autoprobe=""
  marker "trace-load"
  start=$(date +%s.%N)
  echo "$device" > /sys/bus/pci/drivers/iwlwifi/bind 2> load/bind.txt
  [ -e "/sys/bus/pci/devices/$device/driver" ] && reloading=0
  deadline=$((SECONDS + 60))
  while [ "$SECONDS" -lt "$deadline" ]; do
    if iw dev "$interface" link 2>/dev/null | grep -q '^Connected to'; then
      connected=$(date +%s.%N)
      break
    fi
    sleep 0.5
  done
  sleep 2
  touch load/stop
  wait "$load_recorder"
  load_recorder=""
  trace-cmd report -i load/trace.dat > load/trace.txt 2> load/trace-report-errors.txt

  capture load/link.txt iw dev "$interface" link
  dmesg_since "trace-load" > load/dmesg.txt
  if [ -n "$connected" ]; then
    awk -v start="$start" -v end="$connected" \
      'BEGIN { printf "Connected %.1f seconds after binding the card.\n", end - start }' | tee load/associate.txt
  else
    echo "Not connected within 60 seconds of binding the card." | tee load/associate.txt
  fi

  # The mask can be written while the driver runs, which leaves the connection up; reloading is
  # offered only if that fails.
  if { echo "$original_debug" > /sys/module/iwlwifi/parameters/debug; } 2>/dev/null; then
    echo "iwlwifi's debug mask is $original_debug again." | tee -a load/associate.txt
  else
    echo "iwlwifi's debug mask is still $load_debug, and reloading it without one drops the connection."
    read -r -p "Reload it now? [y/N] " answer
    case "$answer" in
      [yY]*)
        for module in iwlmld iwlmvm iwlwifi; do
          lsmod | awk '{print $1}' | grep -qx "$module" && modprobe -r "$module"
        done
        modprobe iwlwifi ;;
    esac
  fi
  original_debug=""
}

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
  # Only the NVM and version files and the reporting files below: other debugfs entries act when
  # read or written.
  for file in "$debugfs"/iwl*/nvm_* "$debugfs"/iwl*/fw_ver; do
    [ -r "$file" ] && cp "$file" "nvm/$(basename "$file")" 2>/dev/null
  done
  # The transport's state and the firmware's command versions, from files that only report when
  # read: fh_reg the flow handler's registers, interrupt the driver's interrupt counts, rx_queue
  # and tx_queue the queues' state, fw_info the versions of the firmware's commands. csr cannot be
  # read; writing it makes the driver log its control and status registers, changing nothing, and
  # the log is kept instead.
  mkdir -p transport
  for file in trans/fh_reg trans/rx_queue trans/tx_queue trans/interrupt iwlmld/fw_info; do
    [ -e "$debugfs/$file" ] && capture "transport/${file//\//-}.txt" cat "$debugfs/$file"
  done
  if [ -e "$debugfs/trans/csr" ]; then
    marker "iwlwifi csr"
    echo 1 2> transport/trans-csr-write.txt > "$debugfs/trans/csr"
    dmesg_since "iwlwifi csr" > transport/trans-csr.txt
  fi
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

if [ "$trace_load" -eq 1 ]; then
  [ -d "$tracing/events" ] || mount -t tracefs nodev "$tracing" 2>/dev/null
  if ! command -v trace-cmd > /dev/null; then
    echo "--trace-load needs trace-cmd." >&2
  elif ! grep -q '^iwlwifi:' "$tracing/available_events" 2>/dev/null; then
    echo "--trace-load needs CONFIG_IWLWIFI_DEVICE_TRACING; no iwlwifi events." >&2
  else
    trace_load
  fi
fi

echo "Done: $PWD"
