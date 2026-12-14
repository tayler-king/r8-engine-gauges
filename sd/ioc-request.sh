#!/bin/sh
set -eu
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin
unset LD_PRELOAD || :
[ "$#" = 0 ] || {
  echo IOC_SD_MODE_REQUEST_ARGUMENTS_REFUSED >&2; exit 2
}
vc_root=SESSION_REMOTE
vc_missing=/proc/boot/vc-ioc-mode-entry-only-image-must-not-exist.bin
vc_mode=0
"$vc_root/ioc-boot-status" || vc_mode=$?
test "$vc_mode" = 10 || {
  echo IOC_SD_MODE_REQUEST_APPLICATION_REQUIRED >&2; exit 1
}
if [ -e /dev/shmem/vc-can441-ioc-update.lock ] || [ -L /dev/shmem/vc-can441-ioc-update.lock ]; then
  echo IOC_SD_MODE_REQUEST_ACTIVE_WRITER_REFUSED >&2
  exit 1
fi
if [ -e "$vc_missing" ] || [ -L "$vc_missing" ]; then
  echo IOC_SD_MODE_REQUEST_MISSING_IMAGE_GUARD_FAILED >&2
  exit 1
fi
"$vc_root/ioc-worker" --check-file /usr/apps/mib2_ioc_flash 43495 8fed10edeb631e4c3b4d37c18b103709bd6fc4f459a701f6b2168105f52f211a
echo IOC_SD_STOCK_MODE_REQUEST immutable_missing_image=1 programming_image_supplied=0
exec /usr/apps/mib2_ioc_flash updateApp "$vc_missing"
