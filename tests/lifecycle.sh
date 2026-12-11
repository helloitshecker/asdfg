set -eu
root=$(mktemp -d)
export XDG_RUNTIME_DIR=$root XDG_CONFIG_HOME=$root/config XDG_DATA_HOME=$root/data
export XDG_CACHE_HOME=$root/cache XDG_STATE_HOME=$root/state DBUS_SESSION_BUS_ADDRESS=unix:path=$root/no-bus
app=$1
trap '"$app" daemon stop >/dev/null 2>&1 || true; rm -rf "$root"' EXIT
"$app" daemon start
"$app" status --json | grep '"playing":false'
attach() {
python3 - "$root/asdfg/control" <<'PY'
import socket,struct,sys
s=socket.socket(socket.AF_UNIX,socket.SOCK_SEQPACKET)
s.connect(sys.argv[1])
s.send(struct.pack("=IIIi4096s",1,74,1,0,b""))
assert struct.unpack_from("=II",s.recv(8192))==(1,74)
PY
}
attach
for _ in {1..50}; do "$app" daemon status 2>/dev/null || break; sleep .02; done
if "$app" daemon status; then exit 1; fi
mkdir -p "$root/empty"
"$app" library scan "$root/empty" >/dev/null
for _ in {1..100}; do
  "$app" daemon status >/dev/null 2>&1 || break
  sleep .02
done
if "$app" daemon status >/dev/null 2>&1; then
  echo "one-shot scan left a daemon behind" >&2
  exit 1
fi
mkdir -p "$XDG_CONFIG_HOME/asdfg"
echo 'continue_playback_after_close = true' >"$XDG_CONFIG_HOME/asdfg/config.toml"
"$app" daemon start
attach
"$app" daemon status
"$app" daemon stop
