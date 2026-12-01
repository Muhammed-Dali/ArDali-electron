#!/usr/bin/env bash
# Tests only: runs a command with a private, device-free PipeWire stack whose
# only (default) sink discards audio in real time. Everything lives below
# $1 (runtime sockets, configuration); no D-Bus, no device monitors, never the
# user's sound server. The command gets PULSE_SERVER; the stack stops with it.
set -u
root="$1"; shift
run="$root/run"; config="$root/config"
mkdir -p "$run" "$root/home" "$config/pipewire/pipewire.conf.d" "$config/wireplumber/wireplumber.conf.d"
chmod 700 "$run"
cat > "$config/pipewire/pipewire.conf.d/null-sink.conf" <<'CONF'
context.objects = [
  { factory = adapter
    args = { factory.name = support.null-audio-sink node.name = dalinira-null media.class = Audio/Sink
             audio.position = [ FL FR ] audio.rate = 48000 } }
]
CONF
cat > "$config/wireplumber/wireplumber.conf.d/no-devices.conf" <<'CONF'
wireplumber.profiles = {
  main = {
    monitor.alsa = disabled
    monitor.alsa-midi = disabled
    monitor.bluez = disabled
    monitor.bluez.midi = disabled
    monitor.v4l2 = disabled
    monitor.libcamera = disabled
    support.dbus = disabled
    support.reserve-device = disabled
    support.portal-permissionstore = disabled
    support.logind = disabled
  }
}
CONF
stack=(env -i PATH=/usr/bin:/bin HOME="$root/home" XDG_RUNTIME_DIR="$run" XDG_CONFIG_HOME="$config"
       DBUS_SESSION_BUS_ADDRESS=disabled:)
pids=()
stop() { for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null; done; for pid in "${pids[@]}"; do wait "$pid" 2>/dev/null; done; }
trap stop EXIT
waitfor() { for _ in $(seq 100); do [ -S "$1" ] && return 0; sleep 0.05; done; echo "private audio: $1 missing" >&2; exit 125; }
"${stack[@]}" pipewire >"$root/pipewire.log" 2>&1 & pids+=($!)
waitfor "$run/pipewire-0"
"${stack[@]}" pipewire-pulse >"$root/pipewire-pulse.log" 2>&1 & pids+=($!)
"${stack[@]}" wireplumber >"$root/wireplumber.log" 2>&1 & pids+=($!)
waitfor "$run/pulse/native"
for _ in $(seq 100); do
  PULSE_SERVER="unix:$run/pulse/native" "${stack[@]}" PULSE_SERVER="unix:$run/pulse/native" pactl get-default-sink 2>/dev/null |
    grep -qx dalinira-null && break
  sleep 0.05
done
PULSE_SERVER="unix:$run/pulse/native" "$@"
