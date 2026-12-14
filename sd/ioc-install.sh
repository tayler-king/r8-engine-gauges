#!/bin/sh
set -eu
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
unset LD_PRELOAD || :
[ "$#" = 0 ] || {
  echo IOC_SD_ARGUMENTS_REFUSED >&2; exit 2
}
vc_source=/fs/sda0/SESSION_CARD
vc_root=SESSION_MMX
vc_remote=SESSION_REMOTE
vc_recovery=SESSION_RECOVERY
vc_boot=/mnt/system/etc/boot/boot.sh
vc_verify=$vc_source/ioc-verify
if [ ! -f /ifs/lsd.jxe ]; then
  exec /bin/on -f /net/mmx /bin/sh "$vc_source/install.sh"
fi
if [ -f "$vc_root/retired" ] && [ ! -L "$vc_root/retired" ]; then
  "$vc_verify" --check-file "$vc_root/image.bin" 1171392 SESSION_IMAGE_SHA256
  "$vc_verify" --check-file "$vc_root/PAYLOADS" SESSION_PAYLOAD_BYTES SESSION_PAYLOAD_SHA256
  if [ ! -s "$vc_root/completion.log" ] || [ -L "$vc_root/completion.log" ]; then
    echo IOC_SD_RETIRED_WITHOUT_COMPLETION_REFUSED >&2
    exit 1
  fi
  cat "$vc_root/completion.log"
  echo "IOC_SD_ALREADY_COMPLETED no_new_update=1"
  exit 0
fi
if [ -f "$vc_root/armed" ] && [ ! -L "$vc_root/armed" ]; then
  echo "IOC_SD_ALREADY_ARMED no_new_update=1"
  exit 0
fi
test ! -e "$vc_root" && test ! -L "$vc_root"
/bin/on -f /net/rcc /bin/sh -c 'test ! -e "$1" && test ! -L "$1" && test ! -e /dev/shmem/vc-can441-ioc-update.lock' sh "$vc_remote"
"$vc_verify" --check-file "$vc_verify" SESSION_VERIFY_BYTES SESSION_VERIFY_SHA256
"$vc_verify" --check-file "$vc_source/payload/FILES" SESSION_INVENTORY_BYTES SESSION_INVENTORY_SHA256
"$vc_verify" --check-file "$vc_boot" SESSION_BOOT_BYTES SESSION_BOOT_SHA256
vc_seen=
vc_count=0
while read -r vc_hash vc_bytes vc_name; do
  case $vc_name in ioc-session | ioc-worker | ioc-boot-status | \
    ioc-check | ioc-transport.so | image.bin | reboot | request.sh | adapter.sh | boot.sh | finish.sh | cancel.sh | PAYLOADS) ;;
  *)
    echo IOC_SD_BAD_INVENTORY; exit 1
    ;;
  esac
  case " $vc_seen " in *" $vc_name "*)
    echo IOC_SD_DUPLICATE_INVENTORY; exit 1
    ;;
  esac
  vc_seen="$vc_seen $vc_name"
  vc_count=$((vc_count + 1))
  "$vc_verify" --check-file "$vc_source/payload/$vc_name" "$vc_bytes" "$vc_hash"
done <"$vc_source/payload/FILES"
test "$vc_count" = 13
"$vc_source/payload/ioc-worker" --check-ioc "$vc_source/payload/image.bin" SESSION_IMAGE_KIND
mount -uw /fs/sda0
mkdir -p "$vc_source/reports"
vc_mode=
IFS= read -r vc_mode </dev/ooc/startup || [ -n "$vc_mode" ]
if [ "$vc_mode" != normal ]; then
  [ "$vc_recovery" = 1 ] && [ "$vc_mode" = swdl ] ||
    {
      echo IOC_SD_NORMAL_STARTUP_REQUIRED >&2; exit 1
    }
fi
vc_app_rw=0
vc_system_rw=0
vc_hook_installed=0
vc_cleanup() {
  vc_code=$?
  trap - 0
  if [ "$vc_code" != 0 ] && [ "$vc_hook_installed" = 1 ] && [ ! -e "$vc_root/armed" ] && [ ! -L "$vc_root/armed" ]; then
    if "$vc_verify" --check-file "$vc_boot" SESSION_INSTALLED_BYTES SESSION_INSTALLED_SHA256 &&
      "$vc_verify" --check-file "$vc_root/boot.original" SESSION_BOOT_BYTES SESSION_BOOT_SHA256 &&
      test ! -e "$vc_boot.ioc-session-rollback" && test ! -L "$vc_boot.ioc-session-rollback" &&
      cp "$vc_root/boot.original" "$vc_boot.ioc-session-rollback" &&
      chmod 755 "$vc_boot.ioc-session-rollback" &&
      "$vc_verify" --check-file "$vc_boot.ioc-session-rollback" SESSION_BOOT_BYTES SESSION_BOOT_SHA256 &&
      mv "$vc_boot.ioc-session-rollback" "$vc_boot"; then
      echo IOC_SD_NOT_ARMED_ORIGINAL_BOOT_RESTORED >&2
    else
      echo IOC_SD_BOOT_ROLLBACK_FAILED_BACKUP_PRESERVED >&2
    fi
    sync
  fi
  if [ "$vc_system_rw" = 1 ] && ! mount -ur /mnt/system; then
    echo IOC_SD_SYSTEM_REMOUNT_FAILED >&2
    vc_code=1
  fi
  if [ "$vc_app_rw" = 1 ] && ! mount -ur /mnt/app; then
    echo IOC_SD_APP_REMOUNT_FAILED >&2
    vc_code=1
  fi
  exit "$vc_code"
}
trap vc_cleanup 0
mount -uw /mnt/app
vc_app_rw=1
mkdir -m 700 "$vc_root"
while read -r vc_hash vc_bytes vc_name; do
  cp "$vc_source/payload/$vc_name" "$vc_root/$vc_name"
  chmod 500 "$vc_root/$vc_name"
  "$vc_verify" --check-file "$vc_root/$vc_name" "$vc_bytes" "$vc_hash"
done <"$vc_source/payload/FILES"
cp "$vc_boot" "$vc_root/boot.original"
"$vc_verify" --check-file "$vc_root/boot.original" SESSION_BOOT_BYTES SESSION_BOOT_SHA256
/bin/on -f /net/rcc /bin/sh -c 'umask 077; mkdir -m 700 "$1"' sh "$vc_remote"
for vc_name in ioc-worker ioc-boot-status ioc-transport.so request.sh; do
  dd if="$vc_source/payload/$vc_name" of="/net/rcc$vc_remote/$vc_name" bs=4096 count=512 2>/dev/null
  /bin/on -f /net/rcc /bin/sh -c 'chmod 500 "$1/$2"' sh "$vc_remote" "$vc_name"
done
mount -uw /mnt/system
vc_system_rw=1
test ! -e "$vc_boot.ioc-session-new" && test ! -L "$vc_boot.ioc-session-new"
awk '
    { print }
    $0 == "sh /etc/boot/startup.sh" {
        print "[ -f SESSION_MMX/armed ] && /bin/on -d -s /bin/sh SESSION_MMX/boot.sh > /tmp/vc-ioc-session-boot.log 2>&1"
        inserted++
    }
    END { if (inserted != 1) exit 1 }
' "$vc_boot" >"$vc_boot.ioc-session-new"
chmod 755 "$vc_boot.ioc-session-new"
/bin/sh -n "$vc_boot.ioc-session-new"
"$vc_verify" --check-file "$vc_boot.ioc-session-new" SESSION_INSTALLED_BYTES SESSION_INSTALLED_SHA256
sync
mv "$vc_boot.ioc-session-new" "$vc_boot"
vc_hook_installed=1
"$vc_root/ioc-session" --arm
sync
mount -ur /mnt/system
vc_system_rw=0
mount -ur /mnt/app
vc_app_rw=0
/bin/on -d -s /bin/sh "$vc_root/boot.sh" </dev/null >/tmp/vc-ioc-session-start.log 2>&1
echo "IOC_SD_SESSION_ARMED target_sha256=SESSION_IMAGE_SHA256 application_only=1 automatic_continuation=1"
