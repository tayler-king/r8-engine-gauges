R8 engine gauges - firmware-specific M.I.B. SD package

Requires exactly the firmware in FIRMWARE.txt and existing M.I.B. with its
SD1 Launcher-sda0.esd menu link. Not a signed manufacturer update.
Verify SHA256SUMS, then extract to an empty FAT32 SD card. Insertion does
nothing. Open R8_Engine_Gauges in the Green Engineering Menu.

INSTALL: with the vehicle stationary, stable power, no phone connected and
no update active, run Check compatibility. Select the separate explicit
temperature-IOC programming confirmation once. Keep power and SD connected.
Wait for accepted completion and automatic normal startup. Then select
Install gauges and reader and restart normally. Missing sensor data shows
dashes; plausible readings alone do not prove a successful firmware write.

REMOVE: select Remove gauges and reader, then restart. To restore the stock
IOC application too, use its separate confirmation AFTER removal/restart.
Do not treat removing the display as an IOC firmware rollback.

RECOVERY: never retry a running/uncertain write, clear a claim/lock, or
interrupt power. The bundled guarded stock recovery supports only a terminal
failed write with no live writer and positively confirmed bootloader mode.
After such a failure, rename mod/recovery-request.example to
mod/recover-ioc-stock on a computer. Reinsert the matching card and perform
a controlled restart only after the writer is confirmed stopped. The saved
startup continuation verifies the request and recovery script, archives the
failed session, and attempts one separate stock restoration. Remove the
request file afterwards. If a guard refuses or recovery fails, stop.
This does not guarantee recovery from power loss, unusable storage or an MMI
that cannot execute its saved startup/SD continuation.

Each IOC session is one-shot. Stock restoration or recovery supersedes the
modified application. For another installation cycle build a fresh unused
--session-base range; never delete existing claims/results to reuse IDs.
Keep this card, its reports and all original-file backups.
Uninstall before changing the MMI firmware; do not reuse this card on a different target.
