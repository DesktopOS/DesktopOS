#!/usr/bin/env bash
#
# Collects what the IOMMU proposal (kernel/iommu-proposal.md) needs from Linux on the laptop: the
# IVRS table, the AMD-Vi units' capabilities and features, the PCI topology with each function's
# ACS capability, Linux's isolation groups and the domain type it gave each, the memory map, and
# any faults logged since boot.
#
#   sudo tools/capture-iommu-linux.sh [directory]
#
# Booting Linux once with amd_iommu_dump=1 on its command line adds Linux's own decoding of every
# IVRS entry to dmesg, which this collects when present. lspci's verbose output can include device
# serial numbers; keep the capture within this work.
set -u

directory=""
while [ $# -gt 0 ]; do
  case "$1" in
    -h|--help) sed -n 3,12p "$0"; exit 0 ;;
    *) directory="$1" ;;
  esac
  shift
done

if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root: the ACPI tables, dmesg, extended configuration space and /proc/iomem need it." >&2
  exit 1
fi

directory="${directory:-iommu-capture-$(date +%Y%m%d-%H%M%S)}"
mkdir -p "$directory"
cd "$directory" || exit 1
echo "Writing to $PWD"

# Runs a command into a file, recording a failure in the file rather than stopping.
capture() {
  local file="$1"; shift
  { echo "\$ $*"; "$@" 2>&1 || echo "(exit status $?)"; } > "$file"
}

# The machine and how Linux was started.
capture uname.txt uname -a
capture cmdline.txt cat /proc/cmdline
capture firmware.txt sh -c \
  'for f in sys_vendor product_name board_name bios_vendor bios_version bios_date; do
     echo "$f: $(cat /sys/class/dmi/id/$f 2>/dev/null)"; done'
if [ -r /proc/config.gz ]; then
  capture kernel-config.txt sh -c "zcat /proc/config.gz | grep -E 'IOMMU|IRQ_REMAP'"
fi

# The tables. IVRS is absent when firmware does not publish it, which some firmware ties to a
# virtualization setting.
capture acpi-tables.txt ls -l /sys/firmware/acpi/tables
for table in IVRS MCFG; do
  if [ -r "/sys/firmware/acpi/tables/$table" ]; then
    cp "/sys/firmware/acpi/tables/$table" "$table.dat"
  fi
done
if [ ! -e IVRS.dat ]; then
  echo "No IVRS: firmware published none with its current settings." | tee ivrs-missing.txt
elif command -v iasl > /dev/null; then
  capture iasl.txt iasl -d IVRS.dat
else
  echo "iasl is not installed (acpica-tools); IVRS.dat is kept undecoded." > iasl.txt
fi

# What Linux made of it.
capture dmesg.txt dmesg
capture dmesg-iommu.txt sh -c \
  "dmesg | grep -iE 'AMD-Vi|iommu|IVRS|IVHD|IVMD|remapping|x2apic|PPR|unity|exclusion'"
capture dmesg-faults.txt sh -c \
  "dmesg | grep -iE 'IO_PAGE_FAULT|INVALID_DEVICE_REQUEST|ILLEGAL_DEV_TABLE_ENTRY|Event logged'"
capture dmesg-memory-map.txt sh -c "dmesg | grep -iE 'e820|BIOS-provided'"
capture units.txt sh -c \
  'for unit in /sys/class/iommu/*; do
     echo "$unit"
     for f in "$unit"/amd-iommu/*; do [ -f "$f" ] && echo "  $(basename "$f") = $(cat "$f")"; done
     echo "  devices: $(ls "$unit/devices" 2>/dev/null | tr "\n" " ")"
   done'
capture groups.txt sh -c \
  'for group in $(ls -v /sys/kernel/iommu_groups); do
     path=/sys/kernel/iommu_groups/$group
     echo "Group $group, $(cat "$path/type" 2>/dev/null)"
     sed "s/^/  reserved /" "$path/reserved_regions" 2>/dev/null
     for device in "$path"/devices/*; do echo "  $(lspci -nns "$(basename "$device")")"; done
   done'

# The topology, with each function's capabilities (ACS among them), and the IOMMU's own function,
# whose capability block holds the unit's base address.
capture lspci-tree.txt lspci -tvnn
capture lspci.txt lspci -vvv -nn
capture lspci-iommu-function.txt lspci -vvv -xxxx -nn -d ::0806
capture iomem.txt cat /proc/iomem
capture interrupts.txt cat /proc/interrupts

echo "Done. Copy $PWD to the Mac."
