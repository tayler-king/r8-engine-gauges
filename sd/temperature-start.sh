#!/bin/sh
set -eu
umask 077
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
unset LD_PRELOAD || :
P=/mnt/app/eso/hmi/lsd/r8-engine-gauges/reader
R=/net/rcc/dev/shmem
fail() {
  echo "engine-gauges: $1" >&2; exit 1
}
check() {
  [ -f "$P/$1" ] && [ ! -L "$P/$1" ] &&
    [ "$("$P/vc_sha256" "$P/$1")" = "$2  $P/$1" ] || fail "unexpected $1"
}
mode=
IFS= read -r mode </dev/ooc/startup || [ -n "$mode" ] || fail "unknown startup mode"
if [ "$mode" = swdl ]; then
  echo "engine-gauges: firmware-update boot; reader not started"; exit 0
fi
[ "$mode" = normal ] || fail "not a normal startup"
check vc_sha256 @R8_SHA_SHA@
check temperature-launch @R8_LAUNCH_SHA@
check temperature-reader.so @R8_TAP_SHA@
check ioc-boot-status @R8_BOOT_STATUS_SHA@
[ "$(cat "$P/freshness-ms")" = @R8_FRESHNESS_MS@ ] || fail "unexpected freshness policy"
[ ! -e /tmp/swdl_start ] && [ ! -e /net/rcc/tmp/swdl_start ] &&
  [ ! -e "$R/vc-can441-ioc-update.lock" ] || fail "firmware update in progress"
release=/net/rcc/etc/version/RCC-version.txt
starter=/net/rcc/etc/srv-starter.cfg
[ "$("$P/vc_sha256" "$release")" = "@R8_RCC_VERSION_SHA@  $release" ] &&
  [ "$("$P/vc_sha256" "$starter")" = "@R8_RCC_STARTER_SHA@  $starter" ] ||
  fail "unexpected RCC firmware"
n=0
while :; do
  on -f /net/rcc "/net/mmx$P/ioc-boot-status" --reader-ready ||
    fail "not an initial application boot"
  ids=$(on -f /net/rcc /bin/pidin ar | awk '
        $2=="/bin/sh" && $3=="/usr/bin/car.sh" && $4=="--mlbCfgFile=/etc/dev-InicServer.cfg" {parent=$1; p++}
        $2=="@R8_CAR_PATH@" && $3=="--mlbCfgFile=/etc/dev-InicServer.cfg" {child=$1; c++}
        END {if(p!=1 || c!=1 || parent!~/^[0-9]+$/ || child!~/^[0-9]+$/ || parent<=1 || child<=1) exit 1;
             print parent, child}') && break
  n=$((n + 1))
  [ "$n" -lt 12 ] || fail "stock car supervisor/reader not ready"
  sleep 0.5
done
read parent child <<EOF
$ids
EOF
on -f /net/rcc /bin/sh -c '
set -eu
umask 077
P=$1
parent=$2
child=$3
cd /dev/shmem
fail() { echo "engine-gauges: $1" >&2; exit 1; }
early() {
    "$P/ioc-boot-status" --reader-ready || fail "outside the initial application boot window"
    [ ! -e /tmp/swdl_start ] && [ ! -e /net/mmx/tmp/swdl_start ] &&
        [ ! -e vc-can441-ioc-update.lock ] || fail "firmware update in progress"
    pidin -p "$child" family | {
        read header
        read pid name sid group ppid rest
        [ "$pid" = "$child" ] && [ "$name" = "bin/car" ] && [ "$ppid" = "$parent" ]
    } || fail "stock child changed"
}
early
for f in car vc-can441-launch libvc_can441_tap.so vc-can441.timeout vc-can441.feed vc-can441.io vc-can640.raw vc-can647.raw; do
    [ ! -e "$f" ] && [ ! -L "$f" ] || fail "existing $f; restart required"
done
[ "$("$P/vc_sha256" /usr/bin/car.sh)" = "@R8_CAR_SCRIPT_SHA@  /usr/bin/car.sh" ] &&
    [ "$("$P/vc_sha256" @R8_CAR_PATH@)" = "@R8_CAR_SHA@  @R8_CAR_PATH@" ] ||
    fail "unrecognised stock consumer"
set -C
echo "$child" > vc-temperature-boot.once || fail "already attempted this boot"
"$P/temperature-launch" --prepare-boot @R8_CAR_PATH@ "$P/temperature-reader.so" "$P/freshness-ms" ||
    fail "RAM preparation failed"
restore() {
    trap - 0
    ./vc-can441-launch --disable || fail "cannot release temporary launch path"
    ./vc-can441-launch --same-file @R8_CAR_PATH@ /dev/shmem/car @R8_CAR_BYTES@ ||
        fail "stock path not restored"
}
trap restore 0
early
kill -HUP "$child" || fail "supervised handoff failed"
n=0
while [ ! -s vc-can441.io ] && [ "$n" -lt 150 ]; do sleep 0.1; n=$((n + 1)); done
restore
[ -s vc-can441.feed ] && [ -s vc-can640.raw ] && [ -s vc-can647.raw ] ||
    fail "temperature records unavailable"
read tag revision before rest < vc-can441.io
sleep 3
read tag revision after positive standard legacy errors rest < vc-can441.io
[ "$tag $revision" = "VC441_IO 1" ] && [ "$after" -gt "$before" ] &&
    [ "$standard" -gt 0 ] && [ "$errors" = 0 ] || fail "stock reads not advancing cleanly"
replacement=$(pidin family | while read pid name sid group ppid rest; do
    if [ "$name" = dev/shmem/car ] && [ "$ppid" = "$parent" ]; then echo "$pid"; fi
done)
case "$replacement" in ""|*[!0-9]*|0|1|"$child") fail "no unique supervised replacement" ;; esac
case "$(pidin -p "$replacement" threads)" in
    *libmc_RM_Thread*) ;;
    *) fail "factory memory reporting thread missing" ;;
esac
echo "engine-gauges: stock reader advancing"
' temperatures "/net/mmx$P" "$parent" "$child"
