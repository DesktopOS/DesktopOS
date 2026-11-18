#!/usr/bin/env bash
#
# Collects, for HDMI audio (drivers/amdgpu/README.md, HDMI audio), what Linux shows on the laptop
# while a display on its HDMI port plays sound or sits idle: the display engine's registers for its
# clocks and memory power, pipe 1's timing generator and output, DIG 1 and the audio controller,
# and the audio endpoint's indexed registers, in the format the AMD GPU driver's audio dump logs;
# and ALSA's view of the HDMI codec, its ELDs and its playback stream.
#
#   sudo tools/capture-hdmi-audio-linux.sh [--endpoint N] [--seconds N] <when> [directory]
#
# <when> names the capture, as "idle" or "playing". Run it once with nothing playing and once while
# sound plays through the display, with the display at the mode being compared. The registers are
# those the laptop's HDMI port lights through; the endpoint defaults to 1, the port's.
#
# With <when> "trace", it instead records for --seconds (40 by default) the HDA codec's commands and
# responses, the HDA controller's stream events and amdgpu's writes to the audio registers, while
# the display is unplugged and plugged in again and sound is then played through it.
#
# The endpoint's registers are read through its index register, which amdgpu also uses; nothing
# else is written. ELDs hold the display's name but no serial number.
set -u

endpoint=1
seconds=40
when=""
directory=""
while [ $# -gt 0 ]; do
  case "$1" in
    --endpoint) endpoint="$2"; shift ;;
    --seconds) seconds="$2"; shift ;;
    -h|--help) sed -n 3,22p "$0"; exit 0 ;;
    *) if [ -z "$when" ]; then when="$1"; else directory="$1"; fi ;;
  esac
  shift
done
if [ -z "$when" ]; then
  sed -n 3,22p "$0" >&2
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

if [ "$when" = trace ]; then
  tracing=/sys/kernel/tracing
  [ -d "$tracing/events" ] || mount -t tracefs nodev "$tracing"
  echo 0 > "$tracing/tracing_on"
  echo > "$tracing/trace"
  echo 16384 > "$tracing/buffer_size_kb"
  enabled=()
  for event in hda/hda_send_cmd hda/hda_get_response hda/hda_unsol_event \
      hda_controller/azx_pcm_open hda_controller/azx_pcm_close hda_controller/azx_pcm_hw_params \
      hda_controller/azx_pcm_prepare hda_controller/azx_pcm_trigger amdgpu/amdgpu_device_wreg; do
    [ -e "$tracing/events/$event/enable" ] || continue
    if [ "$event" = amdgpu/amdgpu_device_wreg ]; then
      # The audio DTOs, the audio controller and its endpoints, and DIG 1.
      echo 'reg >= 0x16b && reg <= 0x16f || reg >= 0x3832 && reg <= 0x38ff || reg >= 0x5600 && reg <= 0x56ff' \
        > "$tracing/events/$event/filter"
    fi
    echo 1 > "$tracing/events/$event/enable"
    enabled+=("$event")
  done
  echo "Tracing ${enabled[*]}"
  echo "for $seconds seconds: unplug the display, plug it in again, then play sound through it."
  echo 1 > "$tracing/tracing_on"
  sleep "$seconds"
  echo 0 > "$tracing/tracing_on"
  for event in "${enabled[@]}"; do
    echo 0 > "$tracing/events/$event/enable"
    [ -e "$tracing/events/$event/filter" ] && echo 0 > "$tracing/events/$event/filter"
  done
  cat "$tracing/trace" > trace.txt
  echo "  trace.txt: $(grep -vc '^#' trace.txt) events"
  exit 0
fi

python3 - "$registers" "$when" "$endpoint" > "registers-$when.txt" <<'EOF'
import os, struct, sys
path, when, endpoint = sys.argv[1], sys.argv[2], int(sys.argv[3])
fd = os.open(path, os.O_RDWR)
def read(index):
    return struct.unpack("<I", os.pread(fd, 4, index * 4))[0]
def write(index, value):
    os.pwrite(fd, struct.pack("<I", value), index * 4)
def words(kind, places, read_one):
    pairs = ["%05x=%08x" % (place, read_one(place)) for place in places]
    for row in range(0, len(pairs), 8):
        print("audiodump %s %s %s" % (when, kind, " ".join(pairs[row:row + 8])))
# Only registers dcn_1_0_offset.h defines, as dword indices from the BAR's start, for the display
# engine's clocks and memory power, pipe 1's timing generator and output, DIG 1 and the audio
# controller. A dump that also read the gaps between them stalled the laptop for about six
# seconds, long enough for both HDA controllers' codec commands to time out.
registers = [
    0x00101, 0x00108, 0x00110, 0x00113, 0x00114, 0x00115, 0x00116, 0x00118, 0x0011c, 0x0011d, 0x00120,
    0x00121, 0x00122, 0x00123, 0x00124, 0x00132, 0x00134, 0x00137, 0x0013c, 0x0013f, 0x00144, 0x00145,
    0x00146, 0x00147, 0x00161, 0x00166, 0x0016b, 0x0016c, 0x0016d, 0x0016e, 0x0016f, 0x00170, 0x00171,
    0x00172, 0x00173, 0x00174, 0x00175, 0x00178, 0x00179, 0x0017e, 0x0358b, 0x0358c, 0x03832, 0x03882,
    0x03883, 0x03884, 0x03885, 0x03886, 0x03887, 0x03888, 0x03889, 0x0388a, 0x03891, 0x03892, 0x03893,
    0x03894, 0x03895, 0x03896, 0x03899, 0x0389a, 0x0389b, 0x0389c, 0x0389d, 0x0389e, 0x0389f, 0x038a0,
    0x038a1, 0x038a2, 0x038a3, 0x038a4, 0x038a5, 0x038a6, 0x038a7, 0x038a8, 0x038a9, 0x038aa, 0x038ab,
    0x038ac, 0x038ae, 0x038af, 0x038c6, 0x038c7, 0x038c8, 0x038c9, 0x038ca, 0x038cb, 0x038cc, 0x038cd,
    0x038ce, 0x038cf, 0x038d0, 0x038d1, 0x038d2, 0x038d3, 0x038d5, 0x038d6, 0x038d7, 0x038d8, 0x038d9,
    0x038da, 0x038db, 0x039f0, 0x04d56, 0x04d57, 0x04d58, 0x04d59, 0x04d5a, 0x04d5b, 0x04d5c, 0x04d5d,
    0x04d5e, 0x04d62, 0x04d63, 0x04d64, 0x04f9a, 0x04f9d, 0x04f9f, 0x0506a, 0x0506b, 0x0506c, 0x0506d,
    0x0506e, 0x0506f, 0x05070, 0x05071, 0x05072, 0x05073, 0x05074, 0x05075, 0x05076, 0x05077, 0x05078,
    0x05079, 0x0507a, 0x0507b, 0x0507c, 0x0507d, 0x0507e, 0x0507f, 0x05080, 0x05081, 0x05082, 0x05083,
    0x05084, 0x05085, 0x05086, 0x05089, 0x0508a, 0x0508b, 0x0508c, 0x0508d, 0x0508e, 0x0508f, 0x05090,
    0x05091, 0x05092, 0x05093, 0x05094, 0x05095, 0x05096, 0x05097, 0x05098, 0x05099, 0x0509a, 0x0509b,
    0x0509c, 0x0509d, 0x0509e, 0x0509f, 0x050a3, 0x050a4, 0x050a5, 0x050a6, 0x050a7, 0x050a8, 0x050a9,
    0x050aa, 0x050c4, 0x050c5, 0x050c6, 0x050c7, 0x050c8, 0x050c9, 0x050ca, 0x050cb, 0x050cc, 0x050cd,
    0x050ce, 0x050cf, 0x050d0, 0x050d1, 0x050d2, 0x050d3, 0x050d4, 0x050d5, 0x050d6, 0x050d7, 0x050d8,
    0x050d9, 0x050da, 0x050db, 0x0538a, 0x0538b, 0x0538c, 0x0538d, 0x0538e, 0x0538f, 0x05390, 0x05391,
    0x0539d, 0x0539e, 0x0539f, 0x053a0, 0x053a4, 0x053aa, 0x053ad, 0x053ae, 0x053b0, 0x053b2, 0x053b3,
    0x053bf, 0x053c0, 0x053c1, 0x053c2, 0x053c3, 0x05628, 0x05629, 0x0562a, 0x0562b, 0x0562c, 0x0562d,
    0x0562e, 0x05631, 0x05632, 0x05633, 0x05634, 0x05635, 0x05636, 0x05637, 0x05638, 0x05639, 0x0563b,
    0x0563c, 0x0563d, 0x0563e, 0x0563f, 0x05640, 0x05641, 0x05642, 0x05643, 0x05644, 0x05645, 0x05646,
    0x05647, 0x05648, 0x0564a, 0x0564b, 0x0564c, 0x0564d, 0x0564e, 0x0564f, 0x05650, 0x05651, 0x05652,
    0x05653, 0x05654, 0x05655, 0x05656, 0x05657, 0x05658, 0x05659, 0x0565a, 0x0565b, 0x0565c, 0x0565d,
    0x0565e, 0x0565f, 0x05660, 0x05661, 0x05662, 0x05663, 0x05664, 0x05665, 0x05666, 0x05667, 0x05668,
    0x05669, 0x0566a, 0x0566b, 0x0566c, 0x0566d, 0x0566f, 0x05670, 0x05693, 0x05694, 0x05695, 0x05696,
    0x05697, 0x05698, 0x0569a, 0x0569b, 0x0569d, 0x0569e, 0x056a0, 0x056a1, 0x056a6, 0x056a7, 0x056c8,
    0x056c9, 0x056ca, 0x056cb, 0x056cc, 0x056cd, 0x056ce, 0x056d0, 0x056d1, 0x056d2, 0x056d3, 0x056d4,
    0x056d5, 0x056d6, 0x056d7, 0x056d8, 0x056d9, 0x056da, 0x056db, 0x056dc, 0x056dd, 0x056de, 0x056e4,
    0x056e5, 0x056eb, 0x056ec, 0x056ed, 0x056ee, 0x056ef, 0x056f0, 0x056f1, 0x056f2, 0x056f3, 0x056f4,
    0x056f5, 0x056f6, 0x056f7, 0x056f9, 0x056fa, 0x056fb, 0x056fc, 0x056fd, 0x056fe, 0x056ff, 0x05704,
    0x05705, 0x05707, 0x05708, 0x05709, 0x0570c, 0x0570d, 0x0570e, 0x0570f, 0x05710, 0x05711, 0x05712,
    0x05713, 0x05714, 0x05715, 0x05716, 0x05717, 0x05718, 0x05719, 0x0571a, 0x05d2f, 0x05d30, 0x05d58,
    0x05d5e,
]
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
words("reg", registers, read)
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
