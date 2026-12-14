#!/bin/sh
set -eu
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
unset LD_PRELOAD || :
[ "$#" -le 1 ] || {
  echo "Expected one explicit action"; exit 2
}
if [ ! -f /ifs/lsd.jxe ]; then
  exec /bin/on -f /net/mmx /bin/sh /fs/sda0/mod/custom.sh "$@"
fi
case ${1:-status} in
status)
  echo "R8 engine gauges: @R8_PROFILE@"
  echo "No programming requested. Receipts/startup snapshots are not flash readback."
  vc_verify=/fs/sda0/mod/ioc-verify
  "$vc_verify" --check-file "$vc_verify" @R8_VERIFY_BYTES@ @R8_VERIFY_SHA@
  if [ -e /net/rcc/dev/shmem/vc-can441-ioc-update.lock ]; then
    echo "WRITER LOCK PRESENT: keep power on; do not retry or remove the card."
  else
    echo "Writer lock absent. This alone is not permission to retry."
  fi
  for vc_role in modified stock; do
    case $vc_role in
    # @R8_STATUS_CASES@
    esac
    echo "IOC $vc_role session:"
    if [ ! -d "$vc_root" ] || [ -L "$vc_root" ]; then
      echo "Not staged."; continue
    fi
    if [ -f "$vc_root/completion.log" ]; then cat "$vc_root/completion.log"; fi
    if [ -f "$vc_root/journal" ]; then cat "$vc_root/journal"; fi
    if [ -f "$vc_root/retired" ] && [ ! -L "$vc_root/retired" ]; then
      echo "Retired session record; not a new verification or write."
      continue
    fi
    if ! "$vc_verify" --check-file "$vc_root/adapter.sh" "$vc_adapter_bytes" "$vc_adapter_sha" ||
      ! "$vc_verify" --check-file "$vc_root/ioc-worker" "$vc_worker_bytes" "$vc_worker_sha" ||
      ! "$vc_verify" --check-file "$vc_root/ioc-check" "$vc_runner_bytes" "$vc_runner_sha" ||
      ! /bin/sh "$vc_root/adapter.sh" preflight; then
      echo "Status inputs unavailable or changed. Preserve state; no retry."
      continue
    fi
    vc_mode=0
    /bin/sh "$vc_root/adapter.sh" probe || vc_mode=$?
    case $vc_mode in 0 | 10 | 11) ;; *) echo "Mode query incomplete; no recovery permission." ;; esac
    if ! R8_IOC_STATUS_ONLY=1 /bin/sh "$vc_root/adapter.sh" verify; then
      echo "No accepted application result. Inspect the receipt above; preserve state."
    fi
  done
  ;;
check)
  exec /bin/sh /fs/sda0/mod/check.sh
  ;;
install | remove)
  exec /bin/sh /fs/sda0/mod/application.sh "$1"
  ;;
ioc-modified)
  if [ -e @R8_STOCK_MMX@/journal ]; then
    echo "This session range was used for stock restoration. Rebuild with a fresh --session-base."
    exit 1
  fi
  /bin/sh /fs/sda0/mod/check.sh
  exec /bin/sh /fs/sda0/@R8_MODIFIED_CARD@/install.sh
  ;;
ioc-stock)
  /bin/sh /fs/sda0/mod/check.sh
  exec /bin/sh /fs/sda0/@R8_STOCK_CARD@/install.sh
  ;;
cancel)
  for root in @R8_MODIFIED_MMX@ @R8_STOCK_MMX@; do
    if [ -f "$root/armed" ]; then exec /bin/sh "$root/cancel.sh"; fi
  done
  echo "No armed session. Nothing changed."
  ;;
recover)
  for root in @R8_MODIFIED_MMX@ @R8_STOCK_MMX@; do
    if [ -f "$root/armed" ]; then
      echo "Recovery must be explicitly requested on the matching SD card as described in README.txt."
      exit 1
    fi
  done
  echo "No held session was found. Nothing changed."
  ;;
*)
  echo "Unknown action. Nothing changed."; exit 2
  ;;
esac
