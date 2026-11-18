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
def words(kind, first, count, read_one):
    for row in range(0, count, 8):
        values = [read_one(first + index) for index in range(row, min(count, row + 8))]
        print("audiodump %s %s %05x: %s" % (when, kind, first + row,
                                            " ".join("%08x" % value for value in values)))
# The endpoints' index and data pairs are six registers apart, from endpoint 0's at 0x3846.
endpoint_index = 0x3846 + 6 * endpoint
def endpoint_read(index):
    write(endpoint_index, index)
    return read(endpoint_index + 1)
words("reg", 0x011c, 2, read)
words("reg", 0x016b, 5, read)
words("reg", 0x3832, 1, read)
words("reg", 0x3882, 0x2e, read)
words("reg", 0x38c6, 0x18, read)
words("reg", 0x34c0 + 0x2040 + 0x100 * dig, 0x100, read)
words("endpoint", 0, 0x70, endpoint_read)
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
