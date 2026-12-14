#!/bin/sh
set -eu
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
unset LD_PRELOAD || :
[ "$#" = 0 ] || {
  echo IOC_SD_RECOVERY_ARGUMENTS_REFUSED >&2; exit 2
}
if [ ! -f /ifs/lsd.jxe ]; then
  exec /bin/on -f /net/mmx /bin/sh /fs/sda0/SESSION_CARD/recover.sh
fi
vc_root=SESSION_PREVIOUS_ROOT
vc_source=/fs/sda0/SESSION_CARD
vc_boot=/mnt/system/etc/boot/boot.sh
vc_archive=$vc_root-failed-SESSION_PREVIOUS_ID
vc_verify=$vc_source/ioc-verify
"$vc_verify" --check-file "$vc_verify" SESSION_VERIFY_BYTES SESSION_VERIFY_SHA256
"$vc_verify" --check-file "$vc_source/payload/FILES" SESSION_INVENTORY_BYTES SESSION_INVENTORY_SHA256
while read -r vc_hash vc_bytes vc_name; do
  "$vc_verify" --check-file "$vc_source/payload/$vc_name" "$vc_bytes" "$vc_hash"
done <"$vc_source/payload/FILES"
test -f "$vc_root/armed" && test ! -L "$vc_root/armed"
test -f "$vc_root/journal" && test ! -L "$vc_root/journal"
test "$(wc -c <"$vc_root/journal")" -le 512
vc_phase=0
while IFS= read -r vc_line; do
  case $vc_phase in
  0) test "$vc_line" = "IOC_SESSION 1 SESSION_PREVIOUS_IMAGE" ;;
  1) test "$vc_line" = armed ;;
  2) test "$vc_line" = mode-requested ;;
  3) test "$vc_line" = program-claimed ;;
  4) test "$vc_line" = held ;;
  *)
    echo IOC_SD_RECOVERY_JOURNAL_REFUSED >&2; exit 1
    ;;
  esac
  vc_phase=$((vc_phase + 1))
done <"$vc_root/journal"
test "$vc_phase" = 5 || {
  echo IOC_SD_RECOVERY_NOT_TERMINALLY_HELD >&2; exit 1
}
/bin/on -f /net/rcc /bin/sh -c '
    set -eu
    test ! -e /dev/shmem/vc-can441-ioc-update.lock &&
    test ! -L /dev/shmem/vc-can441-ioc-update.lock
    file="$1/ioc-SESSION_PREVIOUS_OPERATION-result.txt"
    test -f "$file" && test ! -L "$file"
    IFS= read -r line < "$file"
    case $line in
        "CAN441_IOC_APPLICATION_RESULT phase=failed exit=1 integrity=0 programmed=0 marker=0 outputBytes="*" physicalBootVerified=0") ;;
        *) echo IOC_SD_RECOVERY_FAILED_RECEIPT_REQUIRED >&2; exit 1 ;;
    esac
' sh SESSION_PREVIOUS_REMOTE
vc_mode=0
/bin/on -f /net/rcc SESSION_PREVIOUS_REMOTE/ioc-boot-status || vc_mode=$?
test "$vc_mode" = 0 || {
  echo IOC_SD_RECOVERY_BOLO_REQUIRED >&2; exit 1
}
"$vc_verify" --check-file "$vc_boot" SESSION_PREVIOUS_BOOT_BYTES SESSION_PREVIOUS_BOOT_SHA256
"$vc_verify" --check-file "$vc_root/boot.original" SESSION_BOOT_BYTES SESSION_BOOT_SHA256
test ! -e "$vc_archive" && test ! -L "$vc_archive"
test ! -e "$vc_boot.ioc-session-recover" && test ! -L "$vc_boot.ioc-session-recover"
mount -uw /mnt/app
mount -uw /mnt/system
cp "$vc_root/boot.original" "$vc_boot.ioc-session-recover"
chmod 755 "$vc_boot.ioc-session-recover"
"$vc_verify" --check-file "$vc_boot.ioc-session-recover" SESSION_BOOT_BYTES SESSION_BOOT_SHA256
sync
mv "$vc_boot.ioc-session-recover" "$vc_boot"
sync
mount -ur /mnt/system
mv "$vc_root/armed" "$vc_root/failed"
mv "$vc_root" "$vc_archive"
sync
mount -ur /mnt/app
echo "IOC_SD_EXPLICIT_RECOVERY previous_preserved=$vc_archive automatic_retry=0"
exec /bin/sh "$vc_source/install.sh"
