#!/bin/sh
set -u
if [ ! -f /ifs/lsd.jxe ]; then
  exec /bin/on -f /net/mmx /bin/sh /fs/sda0/mod/custom.sh "$@"
fi
export PATH=/proc/boot:/bin:/sbin:/usr/bin:/usr/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
vc_sd=/fs/sda0
vc_pkg=$vc_sd/mod/gauges
vc_manifest=$vc_pkg/manifest.txt
vc_sha=$vc_pkg/bin/vc_sha256
vc_log=
if mount -uw "$vc_sd" && { echo "R8 engine gauges setup" >>"$vc_sd/mod/gauges-install.log"; }; then
  vc_log=$vc_sd/mod/gauges-install.log
fi
vc_say() {
  echo "$@"
  if [ -n "$vc_log" ]; then
    { echo "$@" >>"$vc_log"; } 2>/dev/null
  fi
}

vc_hash() {
  vc_line=$("$vc_sha" "$1" 2>/dev/null) || return 1
  echo "${vc_line%% *}"
}

vc_put() {
  vc_new=$2.vc-new
  if [ -e "$vc_new" ] || [ -L "$vc_new" ]; then
    vc_say "  occupied staging path $vc_new; left in place"
    return 1
  fi
  if ! cp "$1" "$vc_new" 2>/dev/null || ! chmod "$4" "$vc_new" 2>/dev/null; then
    rm -f "$vc_new"
    vc_say "  cannot write $2"
    return 1
  fi
  if [ "$(vc_hash "$vc_new")" != "$3" ]; then
    rm -f "$vc_new"
    vc_say "  the copy of $2 is not intact"
    return 1
  fi
  if ! mv -f "$vc_new" "$2" 2>/dev/null; then
    rm -f "$vc_new"
    vc_say "  cannot rename $vc_new"
    return 1
  fi
  return 0
}

vc_check() {
  vc_bad=0
  vc_todo=0
  : >"$vc_plan" || return 1
  while read -r vc_kind vc_path vc_a vc_b vc_c vc_d; do
    case $vc_kind in
    '' | '#'*) continue ;;
    esac
    vc_unit=$vc_path
    vc_verdict=ok
    if { [ -L "$vc_unit" ] || [ -L "$vc_unit.vc-stock" ]; }; then
      vc_say "  unexpected link at $vc_path or its backup"
      return 1
    fi
    case $vc_kind in
    dir | state) ;;
    gate)
      if [ "$(vc_hash "$vc_unit")" != "$vc_a" ]; then
        vc_say "  $vc_path is not the file this package was made for"
        vc_verdict=bad
      fi
      ;;
    replace)
      if [ "$(vc_hash "$vc_pkg/$vc_c")" != "$vc_b" ]; then
        vc_say "  the card's $vc_c is damaged - copy the package again"
        vc_verdict=bad
      else
        vc_now=$(vc_hash "$vc_unit")
        if [ "$vc_now" = "$vc_a" ]; then
          vc_verdict=todo
        elif [ "$vc_now" = "$vc_b" ] && [ "$(vc_hash "$vc_unit.vc-stock")" = "$vc_a" ]; then
          vc_verdict=done
        else
          vc_say "  $vc_path is not the stock file this package was made for"
          vc_verdict=bad
        fi
      fi
      ;;
    add)
      if [ "$(vc_hash "$vc_pkg/$vc_b")" != "$vc_a" ]; then
        vc_say "  the card's $vc_b is damaged - copy the package again"
        vc_verdict=bad
      elif [ ! -e "$vc_unit" ]; then
        vc_verdict=todo
      elif [ "$(vc_hash "$vc_unit")" = "$vc_a" ]; then
        vc_verdict=done
      else
        vc_say "  $vc_path exists and is not this package's file"
        vc_verdict=bad
      fi
      ;;
    *)
      vc_say "  unknown manifest line: $vc_kind $vc_path"
      vc_verdict=bad
      ;;
    esac
    [ "$vc_verdict" = bad ] && vc_bad=$((vc_bad + 1))
    [ "$vc_verdict" = todo ] && vc_todo=$((vc_todo + 1))
    echo "$vc_verdict $vc_kind $vc_path $vc_a $vc_b $vc_c $vc_d" >>"$vc_plan" || return 1
  done <"$vc_manifest"
  [ "$vc_bad" = 0 ]
}

vc_drop_dir() {
  if [ -d "$1" ] && [ -z "$(ls -a "$1" 2>/dev/null | grep -v -x -F -e . -e ..)" ]; then
    rmdir "$1" 2>/dev/null || rm -r "$1" 2>/dev/null
  fi
}

vc_rollback() {
  vc_say "Undoing the changes made in this run"
  vc_incomplete=0
  while read -r vc_kind vc_path; do
    vc_unit=$vc_path
    case $vc_kind in
    replace) mv -f "$vc_unit.vc-stock" "$vc_unit" || vc_incomplete=1 ;;
    add) rm -f "$vc_unit" || vc_incomplete=1 ;;
    dir) vc_drop_dir "$vc_unit" || vc_incomplete=1 ;;
    esac
  done <<VC_UNDO
$vc_undo
VC_UNDO
  sync || vc_incomplete=1
  if [ "$vc_incomplete" = 0 ]; then
    vc_say "The installation failed and was undone."
  else
    vc_say "CRITICAL: rollback incomplete. Preserve the backups and inspect the unit before retrying."
  fi
}

vc_apply() {
  vc_undo=
  while read -r vc_verdict vc_kind vc_path vc_a vc_b vc_c vc_d; do
    vc_unit=$vc_path
    vc_step=
    case $vc_kind in
    dir)
      if [ ! -d "$vc_unit" ]; then
        mkdir -p "$vc_unit" 2>/dev/null && chmod "$vc_a" "$vc_unit" 2>/dev/null ||
          {
            vc_say "  cannot create $vc_path"; return 1
          }
        vc_step=dir
      fi
      ;;
    add)
      if [ "$vc_verdict" = todo ]; then
        vc_put "$vc_pkg/$vc_b" "$vc_unit" "$vc_a" "$vc_c" || return 1
        vc_step=add
      fi
      ;;
    replace)
      if [ "$vc_verdict" = todo ]; then
        vc_kept=
        if [ ! -e "$vc_unit.vc-stock" ]; then
          cp -p "$vc_unit" "$vc_unit.vc-stock" 2>/dev/null || {
            vc_say "  cannot keep $vc_path"; return 1
          }
          vc_kept=1
        fi
        if [ "$(vc_hash "$vc_unit.vc-stock")" != "$vc_a" ]; then
          vc_say "  the kept copy of $vc_path is not intact"
          [ -n "$vc_kept" ] && rm -f "$vc_unit.vc-stock"
          return 1
        fi
        if ! vc_put "$vc_pkg/$vc_c" "$vc_unit" "$vc_b" "$vc_d"; then
          [ -n "$vc_kept" ] && rm -f "$vc_unit.vc-stock" # the stock file is still in place
          return 1
        fi
        vc_step=replace
      fi
      ;;
    esac
    if [ -n "$vc_step" ]; then
      vc_say "  $vc_path"
      vc_undo="$vc_step $vc_path
$vc_undo"
    fi
  done <"$vc_plan"
  return 0
}

vc_verify() {
  vc_wrong=0
  while read -r vc_kind vc_path vc_a vc_b vc_c vc_d; do
    vc_unit=$vc_path
    vc_want=
    case $1/$vc_kind in
    installed/replace) vc_want=$vc_b ;;
    installed/add) vc_want=$vc_a ;;
    removed/replace) vc_want=$vc_a ;;
    removed/add)
      if [ -e "$vc_unit" ] && [ "$(vc_hash "$vc_unit")" = "$vc_a" ]; then
        vc_say "  still present: $vc_path"
        vc_wrong=$((vc_wrong + 1))
      fi
      ;;
    esac
    if [ -n "$vc_want" ] && [ "$(vc_hash "$vc_unit")" != "$vc_want" ]; then
      vc_say "  not $1: $vc_path"
      vc_wrong=$((vc_wrong + 1))
    fi
  done <"$vc_manifest"
  [ "$vc_wrong" = 0 ]
}

vc_writable() {
  for vc_mount in /mnt/app /mnt/system; do
    mount -uw "$vc_mount" || {
      vc_say "Cannot make $vc_mount writable"; return 1
    }
  done
}

vc_package_ready() {
  if [ ! -f "$vc_manifest" ] || [ -L "$vc_manifest" ] ||
    [ "$(vc_hash "$vc_manifest")" != "@R8_MANIFEST_SHA@" ]; then
    vc_say "Missing or damaged firmware-specific package manifest"; return 1
  fi
  for vc_marker in /tmp/swdl_start /net/rcc/tmp/swdl_start /net/rcc/dev/shmem/flash.mib \
    /net/rcc/dev/shmem/reboot.mib /net/rcc/dev/shmem/backup.mib; do
    if [ -e "$vc_marker" ] || [ -L "$vc_marker" ]; then
      vc_say "Other maintenance is in progress. Nothing changed."; return 1
    fi
  done
  if [ -e /mnt/app/eso/hmi/lsd/development_activated ] &&
    [ -f /mnt/app/eso/hmi/lsd/lsd.jxe ]; then
    vc_say "An alternate HMI is selected. Nothing changed."; return 1
  fi
  if ! pidin ar | awk '
        $2=="/ifs/jre/bin/j9" {j++; for(i=3;i<=NF;i++) if($i=="-DRUN_MODE=normal") n++}
        $2 ~ /\/dio_manager$/ {phone++}
        END {exit !(j==1 && n==1 && !phone)}'; then
    vc_say "Requires normal MMI mode, no connected phone and no update in progress."; return 1
  fi
}

vc_require_ioc() {
  vc_ioc=@R8_MODIFIED_MMX@
  if [ -e @R8_STOCK_MMX@/journal ]; then
    vc_say "This IOC session was superseded by stock restoration. Build a fresh session range."
    return 1
  fi
  if [ ! -f "$vc_ioc/retired" ] || [ -L "$vc_ioc/retired" ] ||
    [ ! -f "$vc_ioc/completion.log" ] || [ -L "$vc_ioc/completion.log" ]; then
    vc_say "Complete this card's modified-IOC operation before installing the gauges."
    return 1
  fi
  "$vc_sd/mod/ioc-verify" --check-file "$vc_ioc/adapter.sh" @R8_ADAPTER_BYTES@ @R8_ADAPTER_SHA@ || return 1
  /bin/sh "$vc_ioc/adapter.sh" verify
}

vc_install() {
  vc_package_ready && vc_check && vc_require_ioc || return 1
  if [ "$vc_todo" = 0 ]; then
    vc_say "Already installed"; return 0
  fi
  vc_writable || return 1
  if ! vc_apply || ! sync || ! vc_verify installed; then
    vc_rollback; return 1
  fi
  vc_say "Installed. Restart the MMI to start the reader and gauges."
}

vc_remove() {
  vc_say "Removing engine gauges"
  vc_package_ready || return 1
  if ! vc_check || [ "$vc_todo" != 0 ]; then
    vc_say "Removal requires a complete, matching installation and intact backups. Nothing was changed."
    return 1
  fi
  vc_writable || return 1
  vc_failed=0
  # the manifest backwards (no renames in /tmp: on QNX it is /dev/shmem)
  vc_reverse=
  while read -r vc_line; do
    vc_reverse="$vc_line
$vc_reverse"
  done <"$vc_manifest"
  while read -r vc_kind vc_path vc_a vc_b vc_c vc_d; do
    vc_unit=$vc_path
    case $vc_kind in
    replace)
      if [ -e "$vc_unit.vc-stock" ]; then
        if [ "$(vc_hash "$vc_unit.vc-stock")" = "$vc_a" ] && mv -f "$vc_unit.vc-stock" "$vc_unit" 2>/dev/null; then
          vc_say "  restored $vc_path"
        else
          vc_say "  cannot restore $vc_path from $vc_path.vc-stock"
          vc_failed=1
        fi
      elif [ "$(vc_hash "$vc_unit")" != "$vc_a" ]; then
        vc_say "  $vc_path is not the stock file and there is no kept copy"
        vc_failed=1
      fi
      ;;
    add)
      if [ -e "$vc_unit" ]; then
        if [ "$(vc_hash "$vc_unit")" = "$vc_a" ]; then
          rm -f "$vc_unit" && vc_say "  removed $vc_path"
        else
          vc_say "  $vc_path was changed after the installation - left in place"
        fi
      fi
      ;;
    state) rm -rf "$vc_unit" ;;
    dir) vc_drop_dir "$vc_unit" ;;
    esac
  done <<VC_REVERSE
$vc_reverse
VC_REVERSE
  sync || vc_failed=1
  vc_verify removed || vc_failed=1
  if [ "$vc_failed" = 0 ]; then
    vc_say "Removed. Restart the MMI (or the car)."
    return 0
  fi
  vc_say "The removal could not restore everything; see above."
  return 1
}

vc_plan=/tmp/r8-gauges-plan.$$
vc_action=${1:-install}
if [ -f "$vc_sd/mod/vc-gauges-remove" ]; then vc_action=remove; fi
vc_status=1
if [ "$#" -gt 1 ]; then
  vc_say "Invalid setup arguments. Nothing changed."
else
  case $vc_action in install)
    vc_install
    vc_status=$?
    ;;
  remove)
    vc_remove
    vc_status=$?
    ;;
  *) vc_say "Expected install or remove. Nothing changed." ;;
  esac
fi
rm -f "$vc_plan"
vc_say "Finished (status $vc_status)"
exit "$vc_status"
