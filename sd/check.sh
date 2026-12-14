#!/bin/sh
set -eu
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
verify=/fs/sda0/mod/ioc-verify
"$verify" --check-file "$verify" @R8_VERIFY_BYTES@ @R8_VERIFY_SHA@
for marker in /tmp/swdl_start /net/rcc/tmp/swdl_start /net/rcc/dev/shmem/vc-can441-ioc-update.lock \
  /net/rcc/dev/shmem/vc-temperature-boot.once \
  /net/rcc/dev/shmem/flash.mib /net/rcc/dev/shmem/backup.mib /net/rcc/dev/shmem/reboot.mib; do
  if [ -e "$marker" ] || [ -L "$marker" ]; then
    echo "Maintenance may be active. Keep power on and preserve all results."
    exit 1
  fi
done
[ ! -f /mnt/app/eso/hmi/lsd/development_activated ] ||
  [ ! -f /mnt/app/eso/hmi/lsd/lsd.jxe ] || {
    echo "Alternate HMI is selected"; exit 1
  }
"$verify" --check-file /ifs/lsd.jxe @R8_JXE_BYTES@ @R8_JXE_SHA@
"$verify" --check-file /mnt/app/eso/hmi/lsd/lsd.sh @R8_HMI_BYTES@ @R8_HMI_SHA@
"$verify" --check-file /mnt/system/etc/boot/boot.sh @R8_BOOT_BYTES@ @R8_BOOT_SHA@ ||
  {
    echo "Stock startup required. Remove the gauges/reader and restart before an IOC operation."; exit 1
  }
"$verify" --check-file /net/rcc@R8_UPDATER_PATH@ @R8_UPDATER_BYTES@ @R8_UPDATER_SHA@
"$verify" --check-file /net/rcc@R8_CAR_PATH@ @R8_CAR_BYTES@ @R8_CAR_SHA@
version=$(dd if=/net/rcc/dev/shmem/version.txt bs=4097 count=1 2>/dev/null && echo .) ||
  {
    echo "Cannot read the firmware version table"; exit 1
  }
[ "${#version}" -le 4097 ] || {
  echo "Oversized firmware version table"; exit 1
}
version=${version%.}
if ! awk '
    {sub(/\r$/, "")}
    $0=="IOC|Main|32|Bolo|211" {b++; next}
    $0=="IOC|Main|32|App|9262" {a++; next}
    $0=="Current train = @R8_TRAIN@" || $0=="Current train = '\''@R8_TRAIN@'\''" {t++; next}
    $0=="MainUnit version = @R8_MU@" || $0=="MainUnit version = '\''@R8_MU@'\''" {m++; next}
    $0=="Variant = @R8_VARIANT@" || $0=="Variant = '\''@R8_VARIANT@'\''" {v++; next}
    /^(Current train = |MainUnit version = |Variant = |IOC\|Main\|)/ {bad=1}
    END {exit !(b==1 && a==1 && t==1 && m==1 && v==1 && !bad)}
' <<VC_VERSION_TABLE
$version
VC_VERSION_TABLE
then
  echo "Unexpected firmware/application/bootloader version"
  exit 1
fi
echo "Firmware compatibility checks passed. This is not a readback of running IOC flash."
