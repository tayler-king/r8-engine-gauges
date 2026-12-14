#!/bin/sh
set -eu
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin
waitfor /fs/sda0/SESSION_CARD/recover.sh 45 ||
  {
    echo IOC_SD_RECOVERY_MEDIA_NOT_READY >&2; exit 1
  }
exec /bin/sh /fs/sda0/SESSION_CARD/recover.sh
