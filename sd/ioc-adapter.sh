#!/bin/sh
set -u
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
unset LD_PRELOAD || :
vc_root=SESSION_MMX
vc_remote=SESSION_REMOTE
vc_ram_image=/dev/shmem/vc-ioc-session-image.bin
vc_operation=SESSION_OPERATION
vc_image_kind=SESSION_IMAGE_KIND
vc_recovery=SESSION_RECOVERY
vc_worker=$vc_root/ioc-worker
vc_runner=$vc_root/ioc-check
vc_action=${1:-}
case $vc_action in preflight | probe | request-mode | program | verify) ;; *)
  echo IOC_SD_BAD_ACTION >&2; exit 12
  ;;
esac
vc_read() { "$vc_runner" 8 8192 "$@"; }
vc_rcc() { /bin/on -f /net/rcc "$@"; }
vc_mode() {
  if [ "$#" = 0 ]; then
    vc_read /bin/on -f /net/rcc "$vc_remote/ioc-boot-status"
  else
    vc_read /bin/on -f /net/rcc "$vc_remote/ioc-boot-status" "$@"
  fi
}
vc_result() {
  vc_result_code=0
  vc_result_output=$(vc_read /bin/on -f /net/rcc "$vc_remote/ioc-worker" --application-status "$vc_operation") ||
    vc_result_code=$?
  if [ "${R8_IOC_STATUS_ONLY:-0}" != 1 ] && [ -f "$vc_root/armed" ]; then
    vc_result_count=0
    vc_result_record=
    while IFS= read -r vc_result_line; do
      case $vc_result_line in
      "CAN441_IOC_APPLICATION_RESULT "*)
        vc_result_count=$((vc_result_count + 1))
        vc_result_record=$vc_result_line
        ;;
      esac
    done <<VC_RESULT_OUTPUT
$vc_result_output
VC_RESULT_OUTPUT
    if [ "$vc_result_count" = 1 ] && [ "${#vc_result_record}" -lt 512 ]; then
      vc_result_stage=$vc_root/ioc-result-$$.new
      if ! (
        umask 077
        set -C
        echo "$vc_result_record" >"$vc_result_stage"
      ) ||
        ! mv "$vc_result_stage" "$vc_root/ioc-result.txt"; then
        echo IOC_SD_RECEIPT_MIRROR_FAILED original_result_preserved=1 >&2
      fi
    fi
  fi
  echo "$vc_result_output"
  return "$vc_result_code"
}
vc_pending() {
  vc_read /bin/on -f /net/rcc /bin/sh -c '
        file="$1/ioc-$2-result.txt"
        [ -f "$file" ] && [ ! -L "$file" ] || exit 20
        IFS= read -r line < "$file" || exit 12
        case $line in
            "CAN441_IOC_APPLICATION_RESULT phase=running "* | "CAN441_IOC_APPLICATION_RESULT phase=overdue "* | \
            "CAN441_IOC_APPLICATION_RESULT phase=finalized "*) exit 20 ;;
            *) exit 12 ;;
        esac
    ' sh "$vc_remote" "$vc_operation"
}
vc_versions() {
  vc_read /bin/sh -c '
        awk '"'"'
            { sub(/\r$/, "") }
            $0 == "IOC|Main|32|Bolo|211" { bolo++ }
            $0 == "IOC|Main|32|App|9262" { app++ }
            END { exit !(bolo == 1 && app == 1) }
        '"'"' /net/rcc/dev/shmem/version.txt
    '
}

case $vc_action in
preflight)
  "$vc_worker" --check-file "$vc_root/PAYLOADS" SESSION_PAYLOAD_BYTES SESSION_PAYLOAD_SHA256 || exit 12
  vc_seen=
  vc_count=0
  while read -r vc_hash vc_bytes vc_name; do
    case $vc_name in ioc-session | ioc-worker | ioc-boot-status | \
      ioc-check | ioc-transport.so | image.bin | reboot | request.sh) ;; *) exit 12 ;; esac
    case " $vc_seen " in *" $vc_name "*) exit 12 ;; esac
    vc_seen="$vc_seen $vc_name"
    vc_count=$((vc_count + 1))
    vc_read "$vc_worker" --check-file "$vc_root/$vc_name" "$vc_bytes" "$vc_hash" || exit 12
    case $vc_name in
    ioc-worker | ioc-boot-status | ioc-transport.so | request.sh)
      vc_read "$vc_worker" --check-file "/net/rcc$vc_remote/$vc_name" "$vc_bytes" "$vc_hash" || exit 11
      ;;
    esac
  done <"$vc_root/PAYLOADS"
  [ "$vc_count" = 8 ] || exit 12
  vc_read "$vc_worker" --check-ioc "$vc_root/image.bin" "$vc_image_kind" || exit 12
  vc_read "$vc_worker" --check-rcc-updater || exit 11
  if [ ! -e "$vc_root/armed" ]; then
    vc_read /bin/on -f /net/rcc /bin/sh -c '
                test ! -e /dev/shmem/vc-can441-ioc-update.lock &&
                test ! -e "$1/ioc-update-result.txt" && test ! -e "$1/ioc-restore-result.txt"
            ' sh "$vc_remote" || exit 12
    vc_code=0
    vc_mode || vc_code=$?
    if [ "$vc_recovery" = 1 ]; then
      [ "$vc_code" = 0 ] || exit 12
    else
      [ "$vc_code" = 10 ] || exit 12
      vc_versions || exit 12
    fi
  fi
  exit 0
  ;;
probe)
  vc_code=0
  vc_mode --program-ready || vc_code=$?
  case $vc_code in 0 | 10 | 11 | 12) exit "$vc_code" ;; 124 | 126) exit 11 ;; *) exit 12 ;; esac
  ;;
request-mode)
  vc_code=0
  vc_mode || vc_code=$?
  [ "$vc_code" = 10 ] || exit 12
  vc_rcc /bin/on -d -s /bin/sh -c '
            exec /bin/sh "$1/request.sh" > "$1/mode-request.log" 2>&1
        ' sh "$vc_remote"
  exit $?
  ;;
program)
  vc_mode --program-ready || exit 12
  vc_rcc /bin/sh -c 'test ! -e "$1" && test ! -L "$1"' sh "$vc_ram_image" || exit 12
  dd if="$vc_root/image.bin" of="/net/rcc$vc_ram_image" bs=4096 count=512 2>/dev/null || exit 12
  vc_rcc /bin/sh -c 'chmod 400 "$1"' sh "$vc_ram_image" || exit 12
  vc_rcc "$vc_remote/ioc-worker" --check-ioc "$vc_ram_image" "$vc_image_kind" || exit 12
  vc_mode --program-ready || exit 12
  case $vc_operation in
  update)
    vc_rcc "$vc_remote/ioc-worker" --update-application "$vc_ram_image" UPDATE_CAN441_APPLICATION
    ;;
  restore)
    vc_rcc "$vc_remote/ioc-worker" --restore-application "$vc_ram_image" RESTORE_ORIGINAL_IOC_APPLICATION
    ;;
  esac
  vc_code=$?
  [ "$vc_code" = 0 ] || exit 12
  vc_attempt=0
  while [ "$vc_attempt" -lt 1800 ]; do
    vc_result && exit 0
    vc_code=0
    vc_pending || vc_code=$?
    case $vc_code in 20 | 11 | 124 | 126) ;; *) exit 12 ;; esac
    if [ "$vc_attempt" = 300 ]; then echo IOC_SD_REPORTING_OVERDUE live_writer_not_stopped=1; fi
    sleep 1
    vc_attempt=$((vc_attempt + 1))
  done
  echo IOC_SD_REPORTING_LIMIT live_writer_not_stopped=1
  exit 11
  ;;
verify)
  if vc_result; then
    vc_code=0
    vc_mode || vc_code=$?
    [ "$vc_code" = 10 ] || exit 11
    vc_versions || exit 11
    vc_read /bin/on -f /net/rcc /bin/sh -c 'test ! -e /dev/shmem/vc-can441-ioc-update.lock' || exit 11
    echo "IOC_SD_APPLICATION_VERIFIED target_sha256=SESSION_IMAGE_SHA256 physical_flash_readback=0"
    exit 0
  fi
  vc_code=0
  vc_pending || vc_code=$?
  if [ "$vc_code" = 20 ]; then
    vc_mode_code=0
    vc_mode || vc_mode_code=$?
    if [ "$vc_mode_code" = 10 ] &&
      vc_read /bin/on -f /net/rcc /bin/sh -c 'test ! -e /dev/shmem/vc-can441-ioc-update.lock'; then
      echo IOC_SD_RESET_WITHOUT_FINALIZATION acceptance_refused=1 no_retry=1 >&2
      exit 12
    fi
  fi
  case $vc_code in 20 | 12) exit "$vc_code" ;; *) exit 11 ;; esac
  ;;
esac
