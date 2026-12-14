#!/bin/sh
set -eu
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
export LD_LIBRARY_PATH=/lib:/mnt/app/root/lib-target:/eso/lib:/mnt/app/usr/lib:/mnt/app/armle/lib:/mnt/app/armle/lib/dll:/mnt/app/armle/usr/lib
unset LD_PRELOAD || :
vc_root=SESSION_MMX
vc_boot=/mnt/system/etc/boot/boot.sh
vc_worker=$vc_root/ioc-worker
vc_card=/fs/sda0/SESSION_CARD
vc_remote=SESSION_REMOTE
vc_operation=SESSION_OPERATION
vc_export_reports() {
  vc_report_dir=$vc_card/reports
  vc_report_code=0
  if [ ! -f "$vc_card/install.sh" ] || [ -L "$vc_card" ]; then
    echo IOC_SD_REPORT_MEDIA_UNAVAILABLE >&2
    return 1
  fi
  if ! mount -uw /fs/sda0; then
    echo IOC_SD_REPORT_MOUNT_FAILED >&2; return 1
  fi
  if ! mkdir -p "$vc_report_dir" || [ -L "$vc_report_dir" ]; then
    echo IOC_SD_REPORT_DIRECTORY_FAILED >&2
    vc_report_code=1
  else
    for vc_report_name in journal actions.log completion.log ioc-result.txt ioc-updater.log; do
      case $vc_report_name in
      ioc-result.txt) vc_report_input=/net/rcc$vc_remote/ioc-$vc_operation-result.txt ;;
      ioc-updater.log) vc_report_input=/net/rcc$vc_remote/ioc-$vc_operation-result.txt.attempt-1.log ;;
      *) vc_report_input=$vc_root/$vc_report_name ;;
      esac
      vc_report_output=$vc_report_dir/$vc_report_name
      vc_report_stage=$vc_report_output.final-new
      if [ ! -f "$vc_report_input" ] || [ -L "$vc_report_input" ] ||
        [ -e "$vc_report_stage" ] || [ -L "$vc_report_stage" ]; then
        echo "IOC_SD_REPORT_INPUT_REFUSED file=$vc_report_name" >&2
        vc_report_code=1
        break
      fi
      if ! vc_report_bytes=$(wc -c <"$vc_report_input"); then
        echo "IOC_SD_REPORT_SIZE_FAILED file=$vc_report_name" >&2
        vc_report_code=1
        break
      fi
      set -- $vc_report_bytes
      if [ "$#" != 1 ]; then
        echo "IOC_SD_REPORT_SIZE_REFUSED file=$vc_report_name" >&2
        vc_report_code=1
        break
      fi
      if ! cp "$vc_report_input" "$vc_report_stage" ||
        ! "$vc_worker" --same-file "$vc_report_input" "$vc_report_stage" "$1" ||
        ! mv "$vc_report_stage" "$vc_report_output"; then
        echo "IOC_SD_REPORT_COPY_FAILED file=$vc_report_name" >&2
        vc_report_code=1
        break
      fi
    done
  fi
  if ! sync; then
    echo IOC_SD_REPORT_SYNC_FAILED >&2
    vc_report_code=1
  fi
  if ! mount -ur /fs/sda0; then
    echo IOC_SD_REPORT_READONLY_FAILED >&2
    vc_report_code=1
  fi
  return "$vc_report_code"
}
if [ -f "$vc_root/retired" ] && [ ! -L "$vc_root/retired" ] && [ ! -e "$vc_root/armed" ]; then
  echo "IOC_SD_ALREADY_FINISHED no_new_restart=1"
  exit 0
fi
test -f "$vc_root/journal" && test ! -L "$vc_root/journal"
test "$(wc -c <"$vc_root/journal")" -le 512
vc_last=
while IFS= read -r vc_line; do vc_last=$vc_line; done <"$vc_root/journal"
test "$vc_last" = accepted || {
  echo IOC_SD_FINISH_NOT_ACCEPTED >&2; exit 1
}
/bin/sh "$vc_root/adapter.sh" verify
"$vc_worker" --check-file "$vc_root/reboot" SESSION_REBOOT_BYTES SESSION_REBOOT_SHA256
"$vc_worker" --check-file "$vc_root/boot.original" SESSION_BOOT_BYTES SESSION_BOOT_SHA256
if "$vc_worker" --check-file "$vc_boot" SESSION_BOOT_BYTES SESSION_BOOT_SHA256; then
  echo IOC_SD_BOOT_ALREADY_ORIGINAL
else
  "$vc_worker" --check-file "$vc_boot" SESSION_INSTALLED_BYTES SESSION_INSTALLED_SHA256
  test ! -e "$vc_boot.ioc-session-restore" && test ! -L "$vc_boot.ioc-session-restore"
  mount -uw /mnt/system
  cp "$vc_root/boot.original" "$vc_boot.ioc-session-restore"
  chmod 755 "$vc_boot.ioc-session-restore"
  "$vc_worker" --check-file "$vc_boot.ioc-session-restore" SESSION_BOOT_BYTES SESSION_BOOT_SHA256
  sync
  mv "$vc_boot.ioc-session-restore" "$vc_boot"
  sync
  mount -ur /mnt/system
fi
if [ -e "$vc_root/armed" ]; then
  test ! -L "$vc_root/armed"
  test ! -e "$vc_root/retired" && test ! -L "$vc_root/retired"
  mv "$vc_root/armed" "$vc_root/retired"
fi
echo "IOC_SD_COMPLETE target_sha256=SESSION_IMAGE_SHA256 application_boot=1 bootloader_written=0 physical_flash_readback=0" >"$vc_root/completion.log"
if vc_export_reports; then
  echo IOC_SD_REPORTS_EXPORTED
else
  echo IOC_SD_REPORT_EXPORT_FAILED internal_completion_preserved=1 >>"$vc_root/completion.log"
  echo IOC_SD_REPORT_EXPORT_FAILED internal_completion_preserved=1 >&2
fi
sync
mount -ur /mnt/app
echo IOC_SD_NORMAL_MIB_RESTART_REQUESTED
exec "$vc_root/reboot" -t 10
