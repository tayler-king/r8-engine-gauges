#!/usr/bin/env python3
"""Build a firmware-specific gauges/IOC SD card without accessing a head unit."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import tempfile

from build_support import (
    ROOT,
    bind,
    check_java_inputs,
    compile_java,
    compile_native,
    digest,
    header,
    load_profile,
    publish,
    require_images,
    run,
    verify,
)
from ioc_package import identity, macros, patch_application, session


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)

    parser.add_argument(
        "--firmware", required=True, help="exact profile name from firmware/"
    )
    parser.add_argument(
        "--app-files",
        required=True,
        type=Path,
        help="stock extracted app partition (eso/)",
    )
    parser.add_argument(
        "--system-image", required=True, type=Path, help="stock efs-system.img"
    )
    parser.add_argument(
        "--ioc-application",
        required=True,
        type=Path,
        help="stock V850 application from the firmware release",
    )
    parser.add_argument(
        "--hmi-classes", required=True, type=Path, help="stock HMI/J9 classpath JAR"
    )
    parser.add_argument("--ecj", required=True, type=Path, help="ECJ 4.6.1 JAR")
    parser.add_argument(
        "--session-base",
        type=int,
        default=1,
        help="first of four fresh session IDs (1..96)",
    )
    parser.add_argument("--output", type=Path, help="new output directory below dist/")

    options = parser.parse_args()
    profile = load_profile(options.firmware)

    if not 1 <= options.session_base <= 96:
        parser.error("--session-base must be between 1 and 96")

    classes = options.hmi_classes.resolve()
    compiler = options.ecj.resolve()

    check_java_inputs(profile, classes, compiler)
    verify(
        options.app_files.resolve() / "eso/hmi/lsd/lsd.sh",
        profile["hmi_launcher"],
        "HMI launcher",
    )
    verify(options.system_image, profile["system_image"], "stock system image")

    modified = patch_application(profile, options.ioc_application.resolve())
    original = options.ioc_application.read_bytes()
    destination = (options.output or ROOT / "dist" / profile["id"]).resolve()

    if destination.exists() or not destination.is_relative_to(
        (ROOT / "dist").resolve()
    ):
        raise ValueError("Choose a new --output directory below dist/")

    require_images(profile)

    with tempfile.TemporaryDirectory(prefix="r8-engine-gauges-") as raw:
        work = Path(raw).resolve()
        card = work / "card"

        card.mkdir()

        boot = work / "boot.stock"

        run(
            "node",
            ROOT / "tools/read_flashfs3.mjs",
            options.system_image.resolve(),
            "/etc/boot/boot.sh",
            boot,
        )

        boot_spec = profile["files"]["/mnt/system/etc/boot/boot.sh"]

        verify(boot, boot_spec, "stock startup script")

        base = macros(profile)

        base.update(
            {
                "R8_IOC_TARGET_SHA256": profile["ioc"]["patched_sha256"],
                "R8_IOC_SESSION_ROOT": "/mnt/app/eso/hmi/lsd/r8-engine-gauges-unused",
                "R8_IOC_REPORTS_ROOT": "/fs/sda0/reports",
                "R8_IOC_RECOVERY": 0,
                "IOC_RESULT_DIRECTORY": "/mnt/efs-persist/r8-engine-gauges-unused",
            }
        )

        native = work / "common"

        header(native / "firmware.h", base)

        verifier = compile_native(
            profile, native, "ioc_update.c", "ioc-verify", defines=("R8_IOC_READ_ONLY",)
        )
        sha = compile_native(profile, native, "sha256.c", "vc_sha256")
        launch = compile_native(
            profile, native, "temperature_launch.c", "temperature-launch"
        )
        tap = compile_native(
            profile,
            native,
            "temperature_reader.c",
            "temperature-reader.so",
            shared=True,
        )
        status = compile_native(profile, native, "ioc_boot_status.c", "ioc-boot-status")
        jar = compile_java(profile, classes, compiler, work, "carplay-gauges")
        specifications = [
            identity(
                f"session-{options.session_base + number:02d}",
                kind,
                profile,
                boot.read_bytes(),
            )
            for number, kind in enumerate(("modified", "stock", "stock", "stock"))
        ]
        modified_spec, stock_spec, recovery_modified_spec, recovery_stock_spec = (
            specifications
        )
        recovery_modified = session(
            profile,
            work,
            card,
            recovery_modified_spec,
            original,
            verifier,
            previous=modified_spec,
        )
        recovery_stock = session(
            profile,
            work,
            card,
            recovery_stock_spec,
            original,
            verifier,
            previous=stock_spec,
        )
        modified_recovery_name = recovery_modified_spec["card"] + "/recover.sh"
        stock_recovery_name = recovery_stock_spec["card"] + "/recover.sh"
        modified_session = session(
            profile,
            work,
            card,
            modified_spec,
            modified,
            verifier,
            recovery_entry=(
                modified_recovery_name,
                recovery_modified["entries"][modified_recovery_name],
            ),
        )
        stock_session = session(
            profile,
            work,
            card,
            stock_spec,
            original,
            verifier,
            recovery_entry=(
                stock_recovery_name,
                recovery_stock["entries"][stock_recovery_name],
            ),
        )
        adapter = modified_session["entries"][
            modified_spec["card"] + "/payload/adapter.sh"
        ]
        ioc = profile["ioc"]
        values = {
            "@R8_PROFILE@": profile["id"],
            "@R8_TRAIN@": profile["train"],
            "@R8_MU@": profile["mu"],
            "@R8_VARIANT@": profile["variant"],
            "@R8_MODIFIED_MMX@": modified_spec["mmx"],
            "@R8_STOCK_MMX@": stock_spec["mmx"],
            "@R8_MODIFIED_CARD@": modified_spec["card"],
            "@R8_STOCK_CARD@": stock_spec["card"],
            "@R8_ADAPTER_BYTES@": len(adapter),
            "@R8_ADAPTER_SHA@": hashlib.sha256(adapter).hexdigest(),
            "@R8_VERIFY_BYTES@": verifier.stat().st_size,
            "@R8_VERIFY_SHA@": digest(verifier),
            "@R8_JXE_BYTES@": profile["hmi_jxe"]["bytes"],
            "@R8_JXE_SHA@": profile["hmi_jxe"]["sha256"],
            "@R8_HMI_BYTES@": profile["hmi_launcher"]["bytes"],
            "@R8_HMI_SHA@": profile["hmi_launcher"]["sha256"],
            "@R8_BOOT_BYTES@": boot_spec["bytes"],
            "@R8_BOOT_SHA@": boot_spec["sha256"],
            "@R8_UPDATER_PATH@": ioc["updater_path"],
            "@R8_UPDATER_BYTES@": ioc["updater_bytes"],
            "@R8_UPDATER_SHA@": ioc["updater_sha256"],
            "@R8_CAR_PATH@": ioc["car_path"],
            "@R8_CAR_BYTES@": ioc["car_bytes"],
            "@R8_CAR_SHA@": ioc["car_sha256"],
            "@R8_CAR_SCRIPT_SHA@": ioc["car_script_sha256"],
            "@R8_RCC_VERSION_SHA@": ioc["rcc_version_sha256"],
            "@R8_RCC_STARTER_SHA@": ioc["rcc_starter_sha256"],
            "@R8_SHA_SHA@": digest(sha),
            "@R8_LAUNCH_SHA@": digest(launch),
            "@R8_TAP_SHA@": digest(tap),
            "@R8_BOOT_STATUS_SHA@": digest(status),
            "@R8_FRESHNESS_MS@": ioc["freshness_ms"],
        }
        status_cases = []

        for role, specification, bundle in (
            ("modified", modified_spec, modified_session),
            ("stock", stock_spec, stock_session),
        ):
            payload = specification["card"] + "/payload/"
            assignments = [f"vc_root={specification['mmx']}"]

            for name, variable in (
                ("adapter.sh", "adapter"),
                ("ioc-worker", "worker"),
                ("ioc-check", "runner"),
            ):
                data = bundle["entries"][payload + name]

                assignments += [
                    f"vc_{variable}_bytes={len(data)}",
                    f"vc_{variable}_sha={hashlib.sha256(data).hexdigest()}",
                ]

            status_cases.append(role + ") " + "; ".join(assignments) + " ;;")

        values["# @R8_STATUS_CASES@"] = "\n".join(status_cases)

        def template(name: str) -> bytes:
            text = (ROOT / "sd" / name).read_text()
            text = text.replace("IOC|Main|32|Bolo|211", ioc["version_bootloader"])
            text = text.replace("IOC|Main|32|App|9262", ioc["version_application"])
            result = bind(text, values)

            run("sh", "-n", input=result, text=True)

            return result.encode()

        package = card / "mod/gauges"
        files: dict[str, bytes] = {
            "bin/vc_sha256": sha.read_bytes(),
            "hmi/vc-carplay-gauges.jar": jar.read_bytes(),
            "reader/temperature-launch": launch.read_bytes(),
            "reader/temperature-reader.so": tap.read_bytes(),
            "reader/ioc-boot-status": status.read_bytes(),
            "reader/vc_sha256": sha.read_bytes(),
            "reader/freshness-ms": f"{ioc['freshness_ms']}\n".encode(),
            "temperature-start.sh": template("temperature-start.sh"),
        }
        reader_hook = (
            "[ -x /mnt/app/eso/hmi/lsd/r8-engine-gauges/temperature-start.sh ] && "
            "/bin/on -d -s /bin/sh /mnt/app/eso/hmi/lsd/r8-engine-gauges/temperature-start.sh "
            "> /tmp/r8-engine-gauges-start.log 2>&1\n"
        )
        anchor = profile["boot_anchor"].encode()
        files["config/boot.sh"] = boot.read_bytes().replace(
            anchor, anchor + reader_hook.encode()
        )
        manifest = [
            f"# R8 engine gauges - {profile['id']}",
            f"gate /ifs/lsd.jxe {profile['hmi_jxe']['sha256']}",
            f"gate /mnt/app/eso/hmi/lsd/lsd.sh {profile['hmi_launcher']['sha256']}",
            "dir /mnt/app/eso/hmi/lsd/jars 755",
            "dir /mnt/app/eso/hmi/lsd/r8-engine-gauges 700",
            "dir /mnt/app/eso/hmi/lsd/r8-engine-gauges/reader 700",
        ]

        for relative, data in files.items():
            path = package / relative

            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)

            expected = hashlib.sha256(data).hexdigest()

            if relative.startswith(("bin/", "config/")):
                continue

            if relative.startswith("hmi/"):
                unit = "/mnt/app/eso/hmi/lsd/jars/" + relative[4:]
                mode = 644
            else:
                unit = "/mnt/app/eso/hmi/lsd/r8-engine-gauges/" + relative
                mode = 600 if relative.endswith("freshness-ms") else 755

            manifest.append(f"add {unit} {expected} {relative} {mode}")

        manifest.append(
            f"replace /mnt/system/etc/boot/boot.sh {boot_spec['sha256']} "
            f"{hashlib.sha256(files['config/boot.sh']).hexdigest()} config/boot.sh 755"
        )

        manifest_bytes = ("\n".join(manifest) + "\n").encode()

        (package / "manifest.txt").write_bytes(manifest_bytes)

        values["@R8_MANIFEST_SHA@"] = hashlib.sha256(manifest_bytes).hexdigest()

        (card / "mod/ioc-verify").write_bytes(verifier.read_bytes())
        (card / "mod/application.sh").write_bytes(template("application.sh"))
        (card / "mod/check.sh").write_bytes(template("check.sh"))

        for name in ("custom.sh", "command.sh"):
            (card / "mod" / name).write_bytes(template("entry.sh"))

        actions = (
            ("status", "Status - no changes"),
            ("check", "Check compatibility - read only"),
            ("install", "Install gauges and reader"),
            ("remove", "Remove gauges and reader"),
            ("cancel", "Cancel a held session BEFORE programming only"),
        )
        menu = "screen R8_Engine_Gauges main\n"

        for action, label in actions:
            relative = f"esd/scripts/r8_gauges_{action}.sh"
            path = card / relative

            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(
                f"#!/bin/sh\nset -eu\nexec /bin/sh /net/mmx/fs/sda0/mod/custom.sh {action}\n"
            )
            menu += f'\nscript\n    value sys 1 0x0100 "/net/mmx/fs/sda0/{relative}"\n    label "{label}"\n'

        for action, screen, label in (
            (
                "ioc-modified",
                "R8_Gauges_Flash",
                "CONFIRM: program temperature IOC application",
            ),
            (
                "ioc-stock",
                "R8_Gauges_Stock",
                "CONFIRM: restore original IOC application",
            ),
        ):
            relative = f"esd/scripts/r8_gauges_{action}.sh"

            (card / relative).write_text(
                f"#!/bin/sh\nset -eu\nexec /bin/sh /net/mmx/fs/sda0/mod/custom.sh {action}\n"
            )
            menu += (
                f"\nscreen {screen} R8_Engine_Gauges\n\nscript\n"
                f'    value sys 1 0x0100 "/net/mmx/fs/sda0/{relative}"\n    label "{label}"\n'
            )

        (card / "esd/Launcher-sda0.esd").write_text(menu)
        shutil.copyfile(ROOT / "sd/README.txt", card / "README.txt")
        shutil.copyfile(ROOT / "LICENSE", card / "LICENSE")
        (card / "FIRMWARE.txt").write_text(
            f"{profile['id']}\n{profile['train']} / MU{profile['mu']}\n"
            f"IOC sessions {options.session_base:02d}..{options.session_base + 3:02d}\n"
        )
        (card / "mod/recovery-request.example").write_bytes(b"restore-stock\n")
        publish(profile, card, destination, "r8-engine-gauges")


if __name__ == "__main__":
    main()
