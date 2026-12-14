# R8 engine gauges

_Mainly built with several agents, tested via a local, automated bench setup.
This is a public release of my own, private patches for my car. Don't treat it as
"production ready"._

Shows oil, coolant and gearbox temperatures and factory tyre information beside
CarPlay. An application-only IOC firmware patch forwards the required CAN
messages; a supervised RCC reader supplies fresh records to the Java overlay.
Unavailable or stale values show dashes.

## Target and build

Initial target: **MHI2_ER_AU62x_P5099 / MU1340**, European MSS R8, IOC application
**9262** / bootloader **211**, QNX **6.5**, ARMv7 EABI5 softfp.
No bootloader, EEPROM or unrelated NOR update is included.

Requires Docker, Python **3.12+**, Node.js **20+**, ECJ **4.6.1**,
Java **8** for Java-1.4 bytecode, and QNX ARM GCC **8.5.0** / assembler **2.38**
in `qnx65-armv7-toolchain:8.5`. Toolchain source revision and exact input
fingerprints are recorded in the firmware profile.

Host build checked with Python **3.14.8**, Node.js **26.13.1**, Docker **28.1.1**.

Supply stock firmware and a matching HMI/J9 classpath JAR locally (for example,
prepared with [jxe2jar](https://github.com/luka-dev/jxe2jar)). `APP_FILES` contains
the extracted stock app partition's `eso/`. Keep these inputs and SDKs outside
the repository.

```sh
sh build.sh --firmware mhi2-er-au62x-p5099-mu1340 \
  --app-files "$APP_FILES" --system-image "$SYSTEM_IMAGE" \
  --ioc-application "$STOCK_IOC_APPLICATION" \
  --hmi-classes "$HMI_JAR" --ecj "$ECJ_JAR"
```

This builds the overlay, reader, exact IOC patch, guarded programmer and stock
recovery actions into a checksummed SD folder/ZIP under ignored `dist/`.

## Install / uninstall / recovery

Requires M.I.B. and its SD1 launcher menu. Verify checksums and extract the package
to an empty FAT32 SD card. In `R8_Engine_Gauges`, check compatibility, explicitly
program the temperature IOC application once, wait for accepted completion and
normal startup, then install the gauges/reader and restart. Use stable power;
keep SD inserted and the vehicle stationary throughout.

Remove the gauges/reader and restart **before** using the separate stock-IOC
restore action. Removing the display alone does not revert IOC firmware.
Guarded stock recovery is included for specific terminal failed-write states,
not arbitrary non-booting units. Never retry an active/uncertain write or clear
claims/locks. Follow the [SD recovery instructions](sd/README.txt).

IOC sessions are one-shot. For another cycle use a fresh, unused
`--session-base N` (four consecutive IDs, 1..99); preserve previous records.
Firmware-version rows are not independent flash readback. Installation,
power-interruption recovery and operation on every vehicle are not certified.

The four session folders are separate operations:

| Default session | Purpose                                                |
| --------------- | ------------------------------------------------------ |
| `01`            | Install the temperature-modified IOC application       |
| `02`            | Restore the stock IOC application                      |
| `03`            | Guarded stock recovery following a failed session `01` |
| `04`            | Guarded stock recovery following a failed session `02` |

Keep all four folders on the SD card. Their separate journals prevent replaying
an interrupted write. `--session-base` changes their numbers.

## Other firmware

Select one explicit [firmware profile](firmware/) per build. A new version needs
its own fingerprints, guarded IOC recipe, compatible HMI classes/Java sources
and runtime settings. Native constants are generated from that profile.
Unknown versions fail closed; there is no force-install option. Uninstall before
changing MMI firmware; each target uses its own IOC namespace.

## Formatting

Install Uncrustify 0.84 using your package manager (`brew install uncrustify`
on macOS), then:

```sh
python3 -m venv .venv-format
.venv-format/bin/python -m pip install -r requirements-format.txt
.venv-format/bin/python tools/format.py
.venv-format/bin/python tools/format.py --check
git config --local core.hooksPath .githooks
```

Run the formatter after copying source updates. It includes untracked files.
[uncrustify.cfg](uncrustify.cfg) enforces expanded C/Java blocks, four-space
indentation and blank lines separating declarations and control flow.
Python declaration and control-flow blocks also receive explicit spacing.
shfmt, Ruff, rustfmt (Rust 2024), Prettier and dockerfmt handle other languages.
Patches, distributions and dependency directories are excluded; the custom
Audi ESD format is left untouched.

The pinned Node formatters are cached on first use. Rustfmt is needed only if
standalone Rust files are added. The local commit/push hooks only check
formatting.

GPL-3.0-or-later; see [LICENSE](LICENSE) and [NOTICE](NOTICE).
