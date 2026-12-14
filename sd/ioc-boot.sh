#!/bin/sh
set -u
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
unset LD_PRELOAD || :
unset R8_IOC_STATUS_ONLY || :
vc_root=SESSION_MMX
[ -f "$vc_root/armed" ] && [ ! -L "$vc_root/armed" ] || exit 0
mount -uw /mnt/app || {
  echo IOC_SD_APP_REMOUNT_FAILED >&2; exit 1
}
vc_cleanup() {
  vc_code=$?
  trap - 0
  if ! mount -ur /mnt/app; then
    echo IOC_SD_APP_REMOUNT_FAILED >&2
    vc_code=1
  fi
  exit "$vc_code"
}
trap vc_cleanup 0
RUN_MODE=
IFS= read -r RUN_MODE </dev/ooc/startup || [ -n "$RUN_MODE" ] || exit 1
export RUN_MODE
case $RUN_MODE in normal | swdl) ;; *)
  echo IOC_SD_UNKNOWN_STARTUP >&2; exit 1
  ;;
esac
vc_log=$vc_root/controller-$$.log
vc_code=0
"$vc_root/ioc-session" --resume >"$vc_log" 2>&1 || vc_code=$?
echo "IOC_SD_CONTROLLER_RETURNED exit=$vc_code log=$vc_log"
if [ "$vc_code" = 0 ]; then
  vc_last=
  while IFS= read -r vc_line; do vc_last=$vc_line; done <"$vc_root/journal"
  if [ "$vc_last" = accepted ]; then
    /bin/sh "$vc_root/finish.sh" >/tmp/vc-ioc-session-finish.log 2>&1
    exit $?
  fi
fi
@R8_RECOVERY_CHECK@
exit "$vc_code"
