#!/bin/sh
set -eu
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
unset LD_PRELOAD || :
[ "$#" = 0 ] || {
  echo IOC_SD_CANCEL_ARGUMENTS_REFUSED >&2; exit 2
}
vc_root=SESSION_MMX
vc_boot=/mnt/system/etc/boot/boot.sh
vc_remote=SESSION_REMOTE
vc_worker=$vc_root/ioc-worker
test -f "$vc_root/journal" && test ! -L "$vc_root/journal"
test "$(wc -c <"$vc_root/journal")" -le 512
vc_last=
while IFS= read -r vc_line; do
  case $vc_line in program-claimed | accepted)
    echo IOC_SD_CANCEL_CLAIMED_WRITE_REFUSED >&2; exit 1
    ;;
  esac
  vc_last=$vc_line
done <"$vc_root/journal"
test "$vc_last" = held || {
  echo IOC_SD_CANCEL_LIVE_SESSION_REFUSED >&2; exit 1
}
/bin/on -f /net/rcc /bin/sh -c '
    test ! -e /dev/shmem/vc-can441-ioc-update.lock &&
    test ! -e "$1/ioc-update-result.txt" && test ! -e "$1/ioc-restore-result.txt"
' sh "$vc_remote"
vc_mode=0
/bin/on -f /net/rcc "$vc_remote/ioc-boot-status" || vc_mode=$?
test "$vc_mode" = 10 || {
  echo IOC_SD_CANCEL_APPLICATION_REQUIRED >&2; exit 1
}
"$vc_worker" --check-file "$vc_root/boot.original" SESSION_BOOT_BYTES SESSION_BOOT_SHA256
"$vc_worker" --check-file "$vc_boot" SESSION_INSTALLED_BYTES SESSION_INSTALLED_SHA256
test ! -e "$vc_boot.ioc-session-cancel" && test ! -L "$vc_boot.ioc-session-cancel"
mount -uw /mnt/system
cp "$vc_root/boot.original" "$vc_boot.ioc-session-cancel"
chmod 755 "$vc_boot.ioc-session-cancel"
"$vc_worker" --check-file "$vc_boot.ioc-session-cancel" SESSION_BOOT_BYTES SESSION_BOOT_SHA256
sync
mv "$vc_boot.ioc-session-cancel" "$vc_boot"
sync
mount -ur /mnt/system
test -f "$vc_root/armed" && test ! -L "$vc_root/armed"
test ! -e "$vc_root/cancelled" && test ! -L "$vc_root/cancelled"
mount -uw /mnt/app
mv "$vc_root/armed" "$vc_root/cancelled"
sync
mount -ur /mnt/app
echo "IOC_SD_CANCELLED no_programming_claim=1 original_boot_restored=1 results_preserved=1"
exec "$vc_root/reboot" -t 10
