#!/usr/bin/env bash
#
# Collects what bringing up an Intel Xe GPU and the laptop's panel needs from Linux: the GPU's PCI
# description and the firmware its driver loaded, the Video BIOS Table and OpRegion, the driver's
# report of its display (pipes, power wells, clocks, self-refresh and the panel's power
# sequencing), the panel's EDID and DPCD (its eDP backlight, self-refresh, panel replay and
# adaptive-sync capabilities among them), each GT's engines, topology, workarounds and default
# contexts, the kernel's answers to the queries Mesa makes (xe-linux-query.c), and what VA-API and
# Vulkan offer for video and whether VA-API decodes each codec as software does. Register traces
# record the driver's probe, brightness changes, the panel blanking and lighting again, and
# variable refresh turned on and off.
#
#   sudo tools/capture-intel-gpu-linux.sh [--no-panel] [--no-video] [--hotplug] [directory]
#
# Run it twice:
#
# 1. Booted with modprobe.blacklist=xe,i915 log_buf_len=64M added to the kernel command line,
#    from a text console with nothing graphical running. Omarchy starts Hyprland on the firmware
#    framebuffer even so: from a console, `systemctl isolate multi-user.target` first. The script
#    loads the driver without letting it bind, binds the GPU with tracing on, and so traces the
#    probe in which the console lights the panel.
# 2. Booted normally, from a terminal in the desktop session, for the display as the compositor
#    sets it up, the panel steps (--no-panel skips them) and video (--no-video). --hotplug adds an
#    unplug and replug of a monitor on a USB-C port, plugged in before the script starts.
#
# EDIDs hold the panel's and monitors' serial numbers; keep the capture within this work.
set -u

panel=1
video=1
hotplug=0
directory=""
while [ $# -gt 0 ]; do
  case "$1" in
    --no-panel) panel=0 ;;
    --no-video) video=0 ;;
    --hotplug) hotplug=1 ;;
    -h|--help) sed -n 3,25p "$0"; exit 0 ;;
    *) directory="$1" ;;
  esac
  shift
done

if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root: loading the driver, tracing and debugfs need it." >&2
  exit 1
fi

here=$(cd "$(dirname "$0")" && pwd)
tracing=/sys/kernel/tracing
[ -d "$tracing/events" ] || mount -t tracefs nodev "$tracing"
debugfs=/sys/kernel/debug
[ -d "$debugfs/dri" ] || mount -t debugfs nodev "$debugfs"

gpu=""
for device in /sys/bus/pci/devices/*; do
  if [ "$(cat "$device/vendor")" = 0x8086 ] && [ "$(cut -c1-4 < "$device/class")" = 0x03 ]; then
    gpu=$(basename "$device")
    break
  fi
done
if [ -z "$gpu" ]; then
  echo "No Intel display controller found." >&2
  exit 1
fi

directory="${directory:-intel-gpu-capture-$(date +%Y%m%d-%H%M%S)}"
mkdir -p "$directory"
cd "$directory" || exit 1
echo "The GPU is $gpu; writing to $PWD"

# Runs a command into a file, recording a failure in the file rather than stopping.
capture() {
  local file="$1"; shift
  mkdir -p "$(dirname "$file")"
  { echo "\$ $*"; "$@" 2>&1 || echo "(exit status $?)"; } > "$file"
}

have() {
  command -v "$1" > /dev/null
}

# The user's session, for commands that talk to the compositor.
as_user() {
  [ -n "${SUDO_USER:-}" ] || return 1
  sudo -u "$SUDO_USER" XDG_RUNTIME_DIR="/run/user/$(id -u "$SUDO_USER")" "$@"
}

hyprland() {
  pgrep -x Hyprland > /dev/null && as_user hyprctl -i 0 "$@"
}

# Hyprland reads its configuration in its own language or in Lua, and hyprctl's dispatch and keyword
# speak the same one: with Lua, dispatch evaluates hl.dispatch(<argument>) and keyword is refused for
# eval. Each of these tries the original form, and the Lua one when Hyprland rejects that.
hyprland_dpms() {
  local answer
  answer=$(hyprland dispatch dpms "$1" 2>&1)
  echo "$answer"
  case "$answer" in
    *"expected near"*|*"hl.dispatch"*)
      hyprland dispatch "hl.dsp.dpms({ action = \"$1\" })" 2>&1 ;;
  esac
}

hyprland_vrr() {
  local answer
  answer=$(hyprland keyword misc:vrr "$1" 2>&1)
  echo "$answer"
  case "$answer" in
    *"non-legacy"*|*"eval"*) hyprland eval "hl.config({ misc = { vrr = $1 } })" 2>&1 ;;
  esac
}

# The VRR setting as getoption reports it, under either name.
hyprland_vrr_option() {
  local answer
  answer=$(hyprland getoption misc:vrr "$@" 2>&1)
  case "$answer" in
    *int*) echo "$answer" ;;
    *) hyprland getoption misc.vrr "$@" 2>&1 ;;
  esac
}

# Leaves tracing, PCI binding, DRM's logging and the panel as they were, however the script ends.
drm_debug=/sys/module/drm/parameters/debug
original_debug=$(cat "$drm_debug" 2>/dev/null || echo 0)
original_buffer=$(awk '{print $1}' "$tracing/buffer_size_kb")
enabled=()
follower=""
backlight=""
original_brightness=""
original_vrr=""
restore() {
  echo 0 > "$tracing/tracing_on"
  for event in "${enabled[@]}"; do
    echo 0 > "$tracing/events/$event/enable"
  done
  echo "$original_buffer" > "$tracing/buffer_size_kb"
  echo 1 > /sys/bus/pci/drivers_autoprobe
  [ -w "$drm_debug" ] && echo "$original_debug" > "$drm_debug"
  [ -n "$follower" ] && kill "$follower" 2>/dev/null
  [ -n "$original_brightness" ] && echo "$original_brightness" > "$backlight/brightness"
  [ -n "$original_vrr" ] && hyprland_vrr "$original_vrr" > /dev/null
  hyprland_dpms on > /dev/null 2>&1
}
trap restore EXIT

marker() {
  echo "$*" > "$tracing/trace_marker"
}

# The kernel log from now until stop_log, which a full ring cannot lose.
start_log() {
  dmesg -W > "$1" 2>&1 &
  follower=$!
}
stop_log() {
  sleep 1
  kill "$follower" 2>/dev/null
  wait "$follower" 2>/dev/null
  follower=""
}

# The drivers' register accesses (xe's own and the display's, under either driver) and the
# display's events: pipe updates, vblanks, planes, PSR, FBC and underruns.
start_trace() {
  local event
  echo 0 > "$tracing/tracing_on"
  echo > "$tracing/trace"
  echo 32768 > "$tracing/buffer_size_kb"
  enabled=()
  for event in $(grep -E '^(xe|i915):(xe_reg_rw|i915_reg_rw|intel_[a-z0-9_]+)$' "$tracing/available_events" | tr : /); do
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
  enabled=()
  echo "Wrote $name-trace.txt.gz"
}

dri_directory() {
  local dri
  for dri in "$debugfs"/dri/*; do
    [ -r "$dri/name" ] && grep -qE '^(xe|i915) ' "$dri/name" && { echo "$dri"; return; }
  done
}

# Debugfs files that only report. Others here act when read: xe's force_reset resets a GT and
# forcewake_all holds every power well awake while it is open.
root_files="name clients state framebuffer info gtt_mm stolen_mm workarounds sriov_info
  i915_display_info i915_display_capabilities i915_capabilities i915_power_domain_info
  i915_dmc_info i915_cdclk_info i915_shared_dplls_info i915_ddb_info i915_lpsp_status i915_sr_status
  i915_frontbuffer_tracking i915_gem_framebuffer i915_edp_psr_status i915_fbc_status
  i915_pri_wm_latency i915_spr_wm_latency i915_cur_wm_latency i915_engine_info i915_runtime_pm_status"
connector_files="i915_psr_status i915_psr_sink_status i915_panel_timings i915_edp_lobf_info
  i915_lpsp_capability i915_dsc_fec_support i915_hdcp_sink_capability vrr_range output_bpc"
crtc_files="i915_current_bpc i915_pipe i915_update_info i915_fbc_status"
gt_files="hw_engines topology steering register-save-restore workarounds tunings pat pat_sw_config
  mocs powergate_info hwconfig default_lrc_rcs default_lrc_ccs default_lrc_bcs default_lrc_vcs
  default_lrc_vecs rcs_default_lrc ccs_default_lrc bcs_default_lrc vcs_default_lrc vecs_default_lrc
  uc/guc_info uc/guc_pc uc/huc_info uc/gsc_info"

# What Linux and the driver report of the GPU and displays at one moment, into a directory.
snapshot() {
  local stage="$1" dri connector name file directory aux gt
  mkdir -p "$stage"
  capture "$stage/connectors.txt" sh -c '
    for connector in /sys/class/drm/card*-*; do
      [ -e "$connector/status" ] || continue
      echo "$(basename "$connector"): $(cat "$connector/status"), $(cat "$connector/enabled"), dpms $(cat "$connector/dpms")"
      sed "s/^/  /" "$connector/modes"
    done'
  for connector in /sys/class/drm/card*-*; do
    [ -e "$connector/edid" ] || continue
    name=$(basename "$connector")
    cat "$connector/edid" > "$stage/edid-$name.bin"
    [ -s "$stage/edid-$name.bin" ] || { rm "$stage/edid-$name.bin"; continue; }
    have edid-decode && capture "$stage/edid-$name.txt" edid-decode "$stage/edid-$name.bin"
  done

  dri=$(dri_directory)
  if [ -n "$dri" ]; then
    for file in $root_files; do
      [ -r "$dri/$file" ] && capture "$stage/debugfs-$file.txt" cat "$dri/$file"
    done
    [ -r "$dri/i915_vbt" ] && cat "$dri/i915_vbt" > "$stage/vbt.bin"
    [ -r "$dri/i915_opregion" ] && cat "$dri/i915_opregion" > "$stage/opregion.bin"
    for directory in "$dri"/*/; do
      directory=${directory%/}
      name=$(basename "$directory")
      case "$name" in
        crtc-*) for file in $crtc_files; do
                  [ -r "$directory/$file" ] && capture "$stage/debugfs-$name-$file.txt" cat "$directory/$file"
                done ;;
        tile*|gt*) ;;
        *) for file in $connector_files; do
             [ -r "$directory/$file" ] && capture "$stage/debugfs-$name-$file.txt" cat "$directory/$file"
           done ;;
      esac
    done
    for gt in $(find "$dri/" -maxdepth 2 -type d -name 'gt[0-9]*'); do
      name=$(basename "$gt")
      for file in $gt_files; do
        [ -r "$gt/$file" ] && capture "$stage/debugfs-$name-${file//\//-}.txt" cat "$gt/$file"
      done
    done
  fi
  if [ -s "$stage/vbt.bin" ] && have intel_vbt_decode; then
    capture "$stage/vbt.txt" intel_vbt_decode --file "$stage/vbt.bin" --devid "$(cat "/sys/bus/pci/devices/$gpu/device")"
  fi

  # Each DisplayPort sink's DPCD through DRM's AUX character devices: receiver capabilities with
  # PSR, panel replay and DSC, the link as set and its status, the source's OUI (which decides
  # whether some panels offer Intel's backlight interface), that interface at 0x340, the sink's
  # and branch's identification, the eDP registers with the backlight's, the event status
  # indicators, the extended capabilities and any LTTPR's.
  for aux in /sys/class/drm_dp_aux_dev/drm_dp_aux*; do
    [ -e "$aux" ] || continue
    name=$(basename "$aux")
    capture "$stage/dpcd-$name.txt" sh -c "
      echo \"name: \$(cat $aux/name)\"
      for range in 0x000:256 0x100:32 0x200:32 0x300:16 0x340:32 0x400:16 0x500:16 0x600:1 \
          0x700:64 0x2000:32 0x2200:32 0xf0000:16; do
        echo \"== \${range%%:*}\"
        dd if=/dev/$name bs=16 iflag=skip_bytes,count_bytes skip=\$((\${range%%:*})) count=\${range##*:} status=none | od -An -tx1 -v
      done"
  done

  capture "$stage/backlight.txt" sh -c 'for backlight in /sys/class/backlight/*; do echo "== $(basename $backlight) on $(readlink -f $backlight/device | sed "s|/sys/devices/||")"; grep -sH . $backlight/type $backlight/scale $backlight/max_brightness $backlight/brightness $backlight/actual_brightness $backlight/bl_power; done'
  capture "$stage/gt-sysfs.txt" sh -c "grep -rsH . /sys/bus/pci/devices/$gpu/tile*/gt*/freq0 /sys/bus/pci/devices/$gpu/tile*/gt*/gtidle /sys/bus/pci/devices/$gpu/power 2>/dev/null"
  capture "$stage/typec.txt" sh -c '
    for object in /sys/class/typec/* /sys/class/typec/*/* /sys/bus/typec/devices/* /sys/bus/typec/devices/*/displayport; do
      [ -d "$object" ] || continue
      echo "== $object"
      for file in "$object"/*; do
        [ -f "$file" ] && [ -r "$file" ] && echo "  $(basename "$file"): $(cat "$file" 2>&1 | head -c 200)"
      done
    done'
  capture "$stage/eld.txt" sh -c 'for eld in /proc/asound/card*/eld#*; do echo "== $eld"; cat "$eld"; done'
  have drm_info && capture "$stage/drm-info.json" drm_info -j
  if pgrep -x Hyprland > /dev/null; then
    capture "$stage/hyprland-monitors.txt" hyprland monitors all
    capture "$stage/hyprland-vrr.txt" hyprland_vrr_option
  fi
  capture "$stage/dmesg.txt" sh -c "dmesg | grep -iE 'xe |xe:|i915|drm|psr|edp|backlight|dmc|guc|huc|gsc|panel'"
}

# What the compositor and DRM say of each display's power, appended to a file under a heading.
panel_state() {
  {
    echo "== $2"
    hyprland monitors all | grep -E '^Monitor|dpmsStatus|vrr'
    for connector in /sys/class/drm/card*-*; do
      [ -e "$connector/dpms" ] && echo "$(basename "$connector"): $(cat "$connector/dpms")"
    done
  } >> "$1" 2>&1
}

driver_module() {
  local alias module
  alias=$(cat "/sys/bus/pci/devices/$gpu/modalias")
  for module in xe i915; do
    modprobe -R "$alias" 2>/dev/null | grep -qx "$module" && { echo "$module"; return; }
  done
}

if [ "$panel" -eq 1 ] && pgrep -x Hyprland > /dev/null && [ -z "${SUDO_USER:-}" ]; then
  echo "Run this with sudo from a terminal in the desktop session, so it can reach Hyprland for the panel steps." >&2
  exit 1
fi

capture uname.txt uname -a
capture cmdline.txt cat /proc/cmdline
capture lspci.txt lspci -vvv -nn -xxxx -s "$gpu"
capture lspci-display.txt lspci -nnk -d ::03
capture modinfo.txt sh -c 'modinfo xe; modinfo i915'

if [ -e "/sys/bus/pci/devices/$gpu/driver" ]; then
  module=$(basename "$(readlink -f "/sys/bus/pci/devices/$gpu/driver")")
  echo "$module already drives $gpu, so its probe is not traced; this run records the session."
  capture module-parameters.txt sh -c "grep -sH . /sys/module/$module/parameters/*"
  capture firmware.txt sh -c "dmesg | grep -iE '(xe|i915).*(firmware|guc|huc|gsc|dmc)'; for name in \$(dmesg | grep -oE '(xe|i915)/[A-Za-z0-9_.-]+\.bin' | sort -u); do sha256sum /usr/lib/firmware/\$name* 2>/dev/null; done"
  snapshot session

  if [ -r "$here/xe-linux-query.c" ] && [ "$module" = xe ] && have cc; then
    if cc -O2 -o xe-linux-query "$here/xe-linux-query.c" 2> xe-linux-query-build.txt; then
      capture xe-query.txt ./xe-linux-query
    fi
  fi

  if [ "$video" -eq 1 ]; then
    echo "Video: VA-API, Vulkan and decoding each codec in hardware and software."
    have vainfo && capture video/vainfo.txt vainfo --display drm --device /dev/dri/renderD128
    if have vulkaninfo; then
      capture video/vulkaninfo-summary.txt vulkaninfo --summary
      capture video/vulkaninfo.txt vulkaninfo
    fi
    have eglinfo && capture video/eglinfo.txt eglinfo -B
    if have ffmpeg; then
      mkdir -p video/clips
      # Two seconds of a moving test pattern in a codec, decoded by VA-API and by software into
      # the same pixel format; matching frame hashes mean the hardware decodes the clip exactly.
      # The VA-API decode downloads hardware frames, so it fails rather than falling back to
      # software. A codec whose encoder this ffmpeg lacks is skipped, with the encoder's error.
      clip() {
        local name="$1" encoder="$2" format="$3" hardware="$4"; shift 4
        local file="video/clips/$name.mkv"
        ffmpeg -loglevel error -f lavfi -i testsrc2=size=1920x1080:rate=30 -t 2 -c:v "$encoder" "$@" \
          -pix_fmt "$format" -y "$file" > "video/clips/$name-encode.txt" 2>&1 || return
        ffmpeg -loglevel error -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 \
          -hwaccel_output_format vaapi -i "$file" -vf "hwdownload,format=$hardware" -pix_fmt "$format" \
          -f framemd5 "video/clips/$name-vaapi.md5" > "video/clips/$name-vaapi.txt" 2>&1
        ffmpeg -loglevel error -i "$file" -pix_fmt "$format" -f framemd5 "video/clips/$name-software.md5" \
          > "video/clips/$name-software.txt" 2>&1
        if [ -s "video/clips/$name-vaapi.md5" ] && cmp -s <(grep -v '^#' "video/clips/$name-vaapi.md5") \
            <(grep -v '^#' "video/clips/$name-software.md5"); then
          echo "$name: VA-API matches software" >> video/decode.txt
        else
          echo "$name: VA-API differs from software or failed (clips/$name-vaapi.txt)" >> video/decode.txt
        fi
        rm -f "$file"
      }
      clip h264 libx264 yuv420p nv12 -preset ultrafast
      clip hevc libx265 yuv420p nv12 -preset ultrafast
      clip hevc10 libx265 yuv420p10le p010 -preset ultrafast
      clip vp9 libvpx-vp9 yuv420p nv12 -deadline realtime -cpu-used 8 -row-mt 1
      clip vp9-10 libvpx-vp9 yuv420p10le p010 -deadline realtime -cpu-used 8 -row-mt 1
      clip av1 libsvtav1 yuv420p nv12 -preset 12
      clip av1-10 libsvtav1 yuv420p10le p010 -preset 12
      clip mpeg2 mpeg2video yuv420p nv12
    fi
  fi

  if [ "$panel" -eq 1 ] && pgrep -x Hyprland > /dev/null; then
    [ -w "$drm_debug" ] && echo 0x116 > "$drm_debug"
    for backlight in /sys/class/backlight/*; do
      [ -w "$backlight/brightness" ] && break
    done
    if [ -w "$backlight/brightness" ]; then
      echo "Changing the brightness of $(basename "$backlight") with tracing on; don't touch anything."
      original_brightness=$(cat "$backlight/brightness")
      maximum=$(cat "$backlight/max_brightness")
      lowest=$((maximum / 100))
      start_log brightness-dmesg.txt
      start_trace
      for level in "$maximum" $((maximum / 10)) $((maximum / 2)) $((lowest > 0 ? lowest : 1)) "$original_brightness"; do
        marker "brightness $level of $maximum"
        echo "$level" > "$backlight/brightness"
        sleep 2
      done
      stop_trace brightness
      stop_log
      original_brightness=""
    fi

    echo "Blanking the panel for 5 seconds and lighting it again, with tracing on."
    snapshot lit
    start_log blank-dmesg.txt
    start_trace
    marker "dpms off"
    hyprland_dpms off >> blank-hyprctl.txt 2>&1
    sleep 2
    panel_state blank-check.txt "after dpms off"
    if grep -q 'dpmsStatus: 1' blank-check.txt; then
      echo "Hyprland still shows the panel on; see blank-hyprctl.txt." | tee -a blank-check.txt
    fi
    sleep 3
    snapshot blanked
    marker "dpms on"
    hyprland_dpms on >> blank-hyprctl.txt 2>&1
    sleep 3
    panel_state blank-check.txt "after dpms on"
    marker "lit again"
    stop_trace blank
    stop_log

    echo "Turning variable refresh on for 10 seconds, with tracing on; don't touch anything."
    original_vrr=$(hyprland_vrr_option -j | sed -n 's/.*"int": *\([0-9-]*\).*/\1/p')
    start_log vrr-dmesg.txt
    start_trace
    marker "vrr on"
    hyprland_vrr 1 >> vrr-hyprctl.txt 2>&1
    sleep 2
    capture vrr-check.txt hyprland_vrr_option
    grep -q 'int: 1' vrr-check.txt || echo "Hyprland did not take misc:vrr 1; see vrr-hyprctl.txt." | tee -a vrr-check.txt
    sleep 8
    snapshot vrr-on
    marker "vrr restored to ${original_vrr:-0}"
    hyprland_vrr "${original_vrr:-0}" >> vrr-hyprctl.txt 2>&1
    sleep 3
    stop_trace vrr
    stop_log
    original_vrr=""

    # Self-refresh's state sampled twice a second, idle and then while the pointer moves.
    dri=$(dri_directory)
    psr_samples() {
      local sample file
      for sample in 1 2 3 4 5 6 7 8 9 10; do
        echo "== sample $sample"
        for file in "$dri"/i915_edp_psr_status "$dri"/eDP-*/i915_psr_status; do
          [ -r "$file" ] && { echo "-- $file"; cat "$file"; }
        done
        sleep 0.5
      done
    }
    echo "Reading self-refresh for 5 seconds; don't touch anything."
    capture psr-idle.txt psr_samples
    read -r -p "Press Enter, then keep moving the pointer for 5 seconds. "
    capture psr-moving.txt psr_samples
    [ -w "$drm_debug" ] && echo "$original_debug" > "$drm_debug"
  fi
else
  module=$(driver_module)
  if [ -z "$module" ]; then
    echo "Neither xe nor i915 claims $gpu." >&2
    exit 1
  fi
  if pgrep -x Hyprland > /dev/null; then
    echo "A Hyprland is running; end it first (systemctl isolate multi-user.target), since $module takes the screen from it." >&2
    exit 1
  fi
  echo "Loading $module without binding it."
  echo 0 > /sys/bus/pci/drivers_autoprobe
  if ! modprobe "$module"; then
    echo "modprobe $module failed." >&2
    exit 1
  fi
  # KMS, driver, atomic and DisplayPort AUX messages for the probe.
  echo 0x11e > "$drm_debug"
  start_log probe-dmesg.txt
  start_trace
  marker "binding $gpu"
  echo "Binding $gpu to $module with tracing on, then waiting 15 seconds for the console to light the panel."
  echo "$gpu" > "/sys/bus/pci/drivers/$module/bind"
  sleep 15
  marker "probe traced"
  stop_trace probe
  stop_log
  echo 1 > /sys/bus/pci/drivers_autoprobe
  echo 0x04 > "$drm_debug"
  capture module-parameters.txt sh -c "grep -sH . /sys/module/$module/parameters/*"
  snapshot probed
fi

if [ "$hotplug" -eq 1 ]; then
  [ -w "$drm_debug" ] && echo 0x116 > "$drm_debug"
  start_log hotplug-dmesg.txt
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
  stop_log
  snapshot replugged
fi

echo "Done. Copy $PWD to the Mac."
