#!/usr/bin/env bash
#
# Collects, for HDMI audio (drivers/amdgpu/README.md, HDMI audio), what Linux shows on the laptop
# while a display on its HDMI port plays sound or sits idle: the display engine's audio registers
# (the audio DTOs, the GPU's HDA controller and codec function, the lit DIG's whole block, and the
# audio endpoint's indexed registers) in the format the AMD GPU driver's audio dump logs, and ALSA's
# view of the HDMI codec, its ELDs and its playback stream.
#
#   sudo tools/capture-hdmi-audio-linux.sh [--dig N] [--endpoint N] <when> [directory]
#
# <when> names the capture, as "idle" or "playing". Run it once with nothing playing and once while
# sound plays through the display, with the display at the mode being compared. The DIG and the
# endpoint default to 1, which the laptop's HDMI port lights through.
#
# The endpoint's registers are read through its index register, which amdgpu also uses; nothing
# else is written. ELDs hold the display's name but no serial number.
set -u

dig=1
endpoint=1
when=""
directory=""
while [ $# -gt 0 ]; do
  case "$1" in
    --dig) dig="$2"; shift ;;
    --endpoint) endpoint="$2"; shift ;;
    -h|--help) sed -n 3,17p "$0"; exit 0 ;;
    *) if [ -z "$when" ]; then when="$1"; else directory="$1"; fi ;;
  esac
  shift
done
if [ -z "$when" ]; then
  sed -n 3,17p "$0" >&2
  exit 1
fi
if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root: debugfs needs it." >&2
  exit 1
fi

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
registers=""
for dri in "$debugfs"/dri/*; do
  if grep -q "dev=$gpu" "$dri/name" 2>/dev/null && [ -e "$dri/amdgpu_regs" ]; then
    registers="$dri/amdgpu_regs"
    break
  fi
done
if [ -z "$registers" ]; then
  echo "No amdgpu_regs in debugfs for $gpu." >&2
  exit 1
fi

directory="${directory:-hdmi-audio-capture}"
mkdir -p "$directory"
cd "$directory" || exit 1
echo "The GPU is $gpu, its registers $registers; writing $when to $PWD"

python3 - "$registers" "$when" "$dig" "$endpoint" > "registers-$when.txt" <<'EOF'
import os, struct, sys
path, when, dig, endpoint = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
fd = os.open(path, os.O_RDWR)
def read(index):
    return struct.unpack("<I", os.pread(fd, 4, index * 4))[0]
def write(index, value):
    os.pwrite(fd, struct.pack("<I", value), index * 4)
def words(kind, places, read_one):
    pairs = ["%05x=%08x" % (place, read_one(place)) for place in places]
    for row in range(0, len(pairs), 8):
        print("audiodump %s %s %s" % (when, kind, " ".join(pairs[row:row + 8])))
# Only registers dcn_1_0_offset.h defines, as dword indices from the BAR's start (the DIG's from
# DIG0's). A dump that also read the gaps between them stalled the laptop for about six seconds,
# long enough for both HDA controllers' codec commands to time out.
absolute = [
    0x011c, 0x011d, 0x016b, 0x016c, 0x016d, 0x016e, 0x016f, 0x3832, 0x3882, 0x3883, 0x3884,
    0x3885, 0x3886, 0x3887, 0x3888, 0x3889, 0x388a, 0x3891, 0x3892, 0x3893, 0x3894, 0x3895,
    0x3896, 0x3899, 0x389a, 0x389b, 0x389c, 0x389d, 0x389e, 0x389f, 0x38a0, 0x38a1, 0x38a2,
    0x38a3, 0x38a4, 0x38a5, 0x38a6, 0x38a7, 0x38a8, 0x38a9, 0x38aa, 0x38ab, 0x38ac, 0x38ae,
    0x38af, 0x38c6, 0x38c7, 0x38c8, 0x38c9, 0x38ca, 0x38cb, 0x38cc, 0x38cd, 0x38ce, 0x38cf,
    0x38d0, 0x38d1, 0x38d2, 0x38d3, 0x38d5, 0x38d6, 0x38d7, 0x38d8, 0x38d9, 0x38da, 0x38db]
dig_offsets = [
    0x2068, 0x2069, 0x206a, 0x206b, 0x206c, 0x206d, 0x206e, 0x2071, 0x2072, 0x2073, 0x2074,
    0x2075, 0x2076, 0x2077, 0x2078, 0x2079, 0x207b, 0x207c, 0x207d, 0x207e, 0x207f, 0x2080,
    0x2081, 0x2082, 0x2083, 0x2084, 0x2085, 0x2086, 0x2087, 0x2088, 0x208a, 0x208b, 0x208c,
    0x208d, 0x208e, 0x208f, 0x2090, 0x2091, 0x2092, 0x2093, 0x2094, 0x2095, 0x2096, 0x2097,
    0x2098, 0x2099, 0x209a, 0x209b, 0x209c, 0x209d, 0x209e, 0x209f, 0x20a0, 0x20a1, 0x20a2,
    0x20a3, 0x20a4, 0x20a5, 0x20a6, 0x20a7, 0x20a8, 0x20a9, 0x20aa, 0x20ab, 0x20ac, 0x20ad,
    0x20af, 0x20b0, 0x20d3, 0x20d4, 0x20d5, 0x20d6, 0x20d7, 0x20d8, 0x20da, 0x20db, 0x20dd,
    0x20de, 0x20e0, 0x20e1, 0x20e6, 0x20e7]
# The endpoint's indices dce_11_0_d.h defines, but for UNSOLICITED_RESPONSE_FORCE.
endpoint_indices = [
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0c, 0x0d, 0x0e, 0x20,
    0x21, 0x22, 0x23, 0x24, 0x25, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f, 0x30,
    0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40,
    0x41, 0x42, 0x54, 0x56, 0x57, 0x58, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a]
# The endpoints' index and data pairs are six registers apart, from endpoint 0's at 0x3846.
endpoint_index = 0x3846 + 6 * endpoint
def endpoint_read(index):
    write(endpoint_index, index)
    return read(endpoint_index + 1)
words("reg", absolute + [0x34c0 + offset + 0x100 * dig for offset in dig_offsets], read)
words("endpoint", endpoint_indices, endpoint_read)
EOF
echo "  registers-$when.txt"

# The GPU's HDA function is the GPU's next PCI function.
hda="${gpu%.*}.1"
for card in /sys/bus/pci/devices/"$hda"/sound/card*; do
  [ -d "$card" ] || continue
  number="${card##*card}"
  for file in /proc/asound/card"$number"/codec#* /proc/asound/card"$number"/eld#*; do
    [ -e "$file" ] || continue
    cp "$file" "$(basename "$file" | tr '#' '-')-$when.txt"
  done
  for stream in /proc/asound/card"$number"/pcm*p/sub0; do
    [ -d "$stream" ] || continue
    name="$(basename "$(dirname "$stream")")"
    { echo "== hw_params"; cat "$stream/hw_params"; echo "== status"; cat "$stream/status"; } \
      > "$name-$when.txt" 2>&1
  done
  # The ATI codec's vendor verbs on each HDMI pin and its converter, where hda-verb is installed.
  if command -v hda-verb > /dev/null; then
    {
      for pin in 0x3 0x5 0x7 0x9; do
        converter=$((pin - 1))
        echo "== pin $pin"
        for verb in 0xf07 0xf09 0xf70 0xf71 0xf72 0xf77 0xf78 0xf79 0xf7a 0xf7c \
            0xf85 0xf86 0xf87 0xf88 0xf89; do
          printf '%s ' "$verb"
          hda-verb "/dev/snd/hwC${number}D0" "$pin" "$verb" 0 2>&1 | grep value
        done
        echo "== converter $converter"
        for verb in 0xa00 0xf06 0xf0d 0xf2d 0xf70; do
          printf '%s ' "$verb"
          hda-verb "/dev/snd/hwC${number}D0" "$converter" "$verb" 0 2>&1 | grep value
        done
      done
    } > "verbs-$when.txt"
  else
    echo "hda-verb is not installed (alsa-tools); skipping the vendor verbs." > "verbs-$when.txt"
  fi
done
ls
