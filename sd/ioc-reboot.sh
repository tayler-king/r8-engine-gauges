#!/bin/sh
set -eu
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
unset LD_PRELOAD || :
[ "$#" = 2 ] && [ "$1" = -t ] && [ "$2" = 10 ] || {
  echo IOC_SD_BAD_RESTART_ARGUMENTS >&2; exit 2
}
/bin/on -f /net/rcc /bin/sh -c '
    set -eu
    for flag in vc-can441-ioc-update.lock flash.mib backup.mib rccd.mib svm.mib vim.mib ambient.mib; do
        test ! -e "/dev/shmem/$flag" && test ! -L "/dev/shmem/$flag" ||
            { echo IOC_SD_ACTIVE_MAINTENANCE_RESTART_REFUSED >&2; exit 1; }
    done
    (umask 077; set -C; echo IOC_SD_VERIFIED_RESTART > /dev/shmem/reboot.mib)
'
sync
sleep 10
/bin/on -f /net/rcc /bin/sh -c 'test ! -e /dev/shmem/vc-can441-ioc-update.lock && test ! -e /dev/shmem/flash.mib'
echo IOC_SD_MIB_NORMAL_RESTART
exec /bin/on -f /net/rcc /usr/apps/mib2_ioc_flash reboot
