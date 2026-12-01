#!/usr/bin/env bash
set -eu
runtime=$1
bridge=$2
root=$(mktemp -d)
rt=
db=
mon=
cleanup() {
  [ -n "${mon:-}" ] && kill "$mon" 2>/dev/null || true
  [ -n "${db:-}" ] && kill "$db" 2>/dev/null || true
  [ -n "${rt:-}" ] && kill "$rt" 2>/dev/null || true
  [ -n "${mon:-}" ] && wait "$mon" 2>/dev/null || true
  [ -n "${db:-}" ] && wait "$db" 2>/dev/null || true
  [ -n "${rt:-}" ] && wait "$rt" 2>/dev/null || true
  rm -rf "$root"
}
trap cleanup EXIT

cat >"$root/app.service" <<'SVC'
[Service]
Type=simple
ExecStart=/bin/sleep 30
SVC
cat >"$root/app.socket" <<'SOCK'
[Socket]
ListenStream=127.0.0.1:0
Accept=yes
Service=app
SOCK

"$runtime" --unit-dir="$root" --control="$root/control.sock" --log=none >"$root/runtime.out" 2>&1 &
rt=$!
for _ in $(seq 1 100); do
  [ -S "$root/control.sock" ] && break
  sleep 0.05
done

"$bridge" --control="$root/control.sock" --bus=session >"$root/dbus.out" 2>&1 &
db=$!
ready=0
for _ in $(seq 1 40); do
  if dbus-send --session --print-reply --dest=org.nexora.Manager1 \
      /org/nexora/Manager1 org.nexora.Manager1.Ping 2>/dev/null | grep -q 'OK pong'; then
    ready=1
    break
  fi
  sleep 0.05
done
if [ "$ready" -ne 1 ]; then
  cat "$root/dbus.out"
  echo "nx-dbus did not become reachable" >&2
  exit 1
fi

dbus-send --session --print-reply --dest=org.nexora.Manager1 \
  /org/nexora/Manager1 org.nexora.Manager1.ListUnits >"$root/list.out"
grep -q 'string "app.socket"' "$root/list.out"
grep -q 'string "socket"' "$root/list.out"
grep -q 'object path "/org/nexora/units/u6170702e736f636b6574"' "$root/list.out"

dbus-send --session --print-reply --dest=org.nexora.Manager1 \
  /org/nexora/Manager1 org.nexora.Manager1.GetUnit string:app.socket >"$root/unit.out"
grep -q 'object path "/org/nexora/units/u6170702e736f636b6574"' "$root/unit.out"

dbus-send --session --print-reply --dest=org.nexora.Manager1 \
  /org/nexora/Manager1 org.nexora.Manager1.GetUnitStatus string:app.socket >"$root/status.out"
grep -q 'kind=socket' "$root/status.out"
grep -q 'state=listening' "$root/status.out"

dbus-send --session --print-reply --dest=org.nexora.Manager1 \
  /org/nexora/units/u6170702e736f636b6574 \
  org.freedesktop.DBus.Properties.GetAll string:org.nexora.Unit1 >"$root/props.out"
grep -q 'string "Kind"' "$root/props.out"
grep -q 'variant             string "socket"' "$root/props.out"
grep -q 'variant             boolean true' "$root/props.out"

dbus-monitor --session "type='signal',interface='org.nexora.Manager1'" \
  >"$root/signals.out" 2>&1 &
mon=$!
sleep 0.3
dbus-send --session --print-reply --dest=org.nexora.Manager1 \
  /org/nexora/Manager1 org.nexora.Manager1.StartUnit string:app.service >"$root/start.out"
grep -q 'OK start' "$root/start.out"
sleep 0.5
grep -q 'member=UnitStateChanged' "$root/signals.out"
