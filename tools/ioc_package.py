"""Firmware patching and application-only SD session assembly."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess

from build_support import (
    ROOT,
    bind,
    compile_native,
    digest,
    header,
    run,
    source_path,
    verify,
)


def crc(data: bytes, initial: int) -> int:
    value = initial

    for byte in data:
        value ^= byte << 24

        for _ in range(8):
            value = (
                (value << 1) ^ (0x04C11DB7 if value & 0x80000000 else 0)
            ) & 0xFFFFFFFF

    return value


def patch_application(profile: dict, original: Path) -> bytes:
    ioc = profile["ioc"]

    verify(
        original,
        {"bytes": ioc["application_bytes"], "sha256": ioc["stock_sha256"]},
        "stock IOC application",
    )

    recipe = json.loads(source_path(ioc["recipe"]).read_text())
    image = original.read_bytes()
    offset = recipe["payload_offset"]

    if (
        not 0x8C <= offset <= 4096
        or offset >= len(image)
        or not 0 <= recipe["crc_initial"] <= 0xFFFFFFFF
    ):
        raise ValueError("Unsupported IOC application envelope geometry")

    if struct.unpack_from("<II", image, 0x80) != (
        recipe["payload_address"],
        len(image) - offset,
    ) or struct.unpack_from("<I", image, 0x88)[0] != crc(
        image[offset:], recipe["crc_initial"]
    ):
        raise ValueError("Invalid IOC application envelope/CRC")

    result = bytearray(image)
    occupied: set[int] = set()

    for region in recipe["regions"]:
        start = region["offset"]
        before = bytes.fromhex(region["original"])
        after = bytes.fromhex(region["replacement"])

        if (
            len(before) != len(after)
            or not before
            or start < offset
            or start + len(before) > len(result)
            or occupied.intersection(range(start, start + len(before)))
            or result[start : start + len(before)] != before
        ):
            raise ValueError(
                "Overlapping, out-of-bounds or incompatible IOC patch region"
            )

        occupied.update(range(start, start + len(before)))

        result[start : start + len(after)] = after

    struct.pack_into("<I", result, 0x88, crc(result[offset:], recipe["crc_initial"]))

    if hashlib.sha256(result).hexdigest() != ioc["patched_sha256"]:
        raise ValueError(
            "IOC patch does not produce the selected firmware's exact application"
        )

    return bytes(result)


def macros(profile: dict) -> dict[str, str | int]:
    ioc = profile["ioc"]
    recipe = json.loads(source_path(ioc["recipe"]).read_text())

    return {
        "R8_IOC_IMAGE_BYTES": ioc["application_bytes"],
        "R8_IOC_STOCK_SHA256": ioc["stock_sha256"],
        "R8_IOC_PATCHED_SHA256": ioc["patched_sha256"],
        "R8_IOC_UPDATER_PATH": ioc["updater_path"],
        "R8_IOC_UPDATER_BYTES": ioc["updater_bytes"],
        "R8_IOC_UPDATER_SHA256": ioc["updater_sha256"],
        "R8_IOC_HEADER_BYTES": recipe["payload_offset"],
        "R8_IOC_PAYLOAD_ADDRESS": recipe["payload_address"],
        "R8_IOC_CRC_INITIAL": recipe["crc_initial"],
        "R8_CAR_BYTES": ioc["car_bytes"],
        "R8_CAR_PATH": ioc["car_path"],
        "R8_READER_START_MAX_NS": ioc["reader_start_max_seconds"] * 1000000000,
        "R8_IOC_PROGRAM_MIN_NS": ioc["program_min_seconds"] * 1000000000,
        "R8_IOC_PROGRAM_MAX_NS": ioc["program_max_seconds"] * 1000000000,
    }


def identity(run_id: str, kind: str, profile: dict, boot: bytes) -> dict:
    if not re.fullmatch(r"session-[0-9]{2}", run_id) or run_id.endswith("-00"):
        raise ValueError("Invalid IOC session ID")

    if kind not in ("modified", "stock"):
        raise ValueError("Unknown IOC application selection")

    namespace = profile["ioc"]["session_namespace"]

    if not re.fullmatch(r"[a-z0-9][a-z0-9-]+", namespace):
        raise ValueError("Invalid firmware-specific IOC namespace")

    directory = namespace + "-" + run_id

    if len((directory + "-failed-" + run_id).encode()) > 48:
        raise ValueError("IOC recovery directory exceeds the QNX4 filename limit")

    root = "/mnt/app/eso/hmi/lsd/" + directory
    hook = (
        f"[ -f {root}/armed ] && /bin/on -d -s /bin/sh {root}/boot.sh "
        "> /tmp/vc-ioc-session-boot.log 2>&1"
    )
    anchor = profile["boot_anchor"].encode()

    if boot.count(anchor) != 1:
        raise ValueError("Stock startup has no unique profile anchor")

    installed = boot.replace(anchor, anchor + hook.encode() + b"\n")

    return {
        "run": run_id,
        "kind": kind,
        "card": directory,
        "mmx": root,
        "remote": "/mnt/efs-persist/" + directory,
        "image_sha": profile["ioc"][
            "patched_sha256" if kind == "modified" else "stock_sha256"
        ],
        "boot_bytes": len(boot),
        "boot_sha": hashlib.sha256(boot).hexdigest(),
        "installed_bytes": len(installed),
        "installed_sha": hashlib.sha256(installed).hexdigest(),
    }


def session(
    profile: dict,
    work: Path,
    card: Path,
    specification: dict,
    image: bytes,
    verifier: Path,
    *,
    previous: dict | None = None,
    recovery_entry: tuple[str, bytes] | None = None,
) -> dict:
    details = specification
    recovery = previous is not None
    native = work / details["run"]
    values = macros(profile)

    values.update(
        {
            "R8_IOC_TARGET_SHA256": details["image_sha"],
            "R8_IOC_SESSION_ROOT": details["mmx"],
            "R8_IOC_REPORTS_ROOT": "/fs/sda0/" + details["card"] + "/reports",
            "R8_IOC_RECOVERY": int(recovery),
            "IOC_RESULT_DIRECTORY": details["remote"],
        }
    )
    header(native / "firmware.h", values)

    transport = compile_native(
        profile, native, "ioc_transport.c", "ioc-transport.so", shared=True
    )

    values.update(
        {
            "IOC_TRANSPORT_SOURCE": details["remote"] + "/ioc-transport.so",
            "IOC_TRANSPORT_BYTES": transport.stat().st_size,
            "IOC_TRANSPORT_SHA256": digest(transport),
        }
    )
    header(native / "firmware.h", values)

    payload: dict[str, bytes] = {}

    for source, name in (
        ("ioc_session.c", "ioc-session"),
        ("ioc_update.c", "ioc-worker"),
        ("ioc_boot_status.c", "ioc-boot-status"),
        ("ioc_check_runner.c", "ioc-check"),
    ):
        payload[name] = compile_native(profile, native, source, name).read_bytes()

    payload["ioc-transport.so"] = transport.read_bytes()
    payload["image.bin"] = image
    payload["reboot"] = (ROOT / "sd/ioc-reboot.sh").read_bytes()
    bindings: dict[str, str | int] = {
        "SESSION_MMX": details["mmx"],
        "SESSION_CARD": details["card"],
        "SESSION_REMOTE": details["remote"],
        "SESSION_OPERATION": "update" if details["kind"] == "modified" else "restore",
        "SESSION_IMAGE_KIND": "candidate"
        if details["kind"] == "modified"
        else "original",
        "SESSION_IMAGE_SHA256": details["image_sha"],
        "SESSION_RECOVERY": int(recovery),
        "SESSION_BOOT_BYTES": details["boot_bytes"],
        "SESSION_BOOT_SHA256": details["boot_sha"],
        "SESSION_INSTALLED_BYTES": details["installed_bytes"],
        "SESSION_INSTALLED_SHA256": details["installed_sha"],
        "SESSION_VERIFY_BYTES": verifier.stat().st_size,
        "SESSION_VERIFY_SHA256": digest(verifier),
        "SESSION_REBOOT_BYTES": len(payload["reboot"]),
        "SESSION_REBOOT_SHA256": hashlib.sha256(payload["reboot"]).hexdigest(),
        "@R8_RECOVERY_CHECK@": "",
    }

    if recovery_entry is not None:
        relative, entry = recovery_entry
        marker = b"restore-stock\n"
        bindings["@R8_RECOVERY_CHECK@"] = f"""
if [ "$vc_code" != 0 ] && [ -f /fs/sda0/mod/recover-ioc-stock ]; then
    "$vc_root/ioc-worker" --check-file /fs/sda0/mod/recover-ioc-stock {len(marker)} {hashlib.sha256(marker).hexdigest()} || exit 1
    "$vc_root/ioc-worker" --check-file /fs/sda0/{relative} {len(entry)} {hashlib.sha256(entry).hexdigest()} || exit 1
    echo IOC_SD_EXPLICIT_STOCK_RECOVERY_REQUEST
    exec /bin/sh /fs/sda0/{relative}
fi
"""

    def script(name: str) -> bytes:
        text = (ROOT / "sd" / name).read_text()
        text = text.replace(
            "IOC|Main|32|Bolo|211", profile["ioc"]["version_bootloader"]
        )
        text = text.replace(
            "IOC|Main|32|App|9262", profile["ioc"]["version_application"]
        )
        text = text.replace("1171392", str(profile["ioc"]["application_bytes"]))
        text = text.replace("43495", str(profile["ioc"]["updater_bytes"]))
        text = text.replace(
            "8fed10edeb631e4c3b4d37c18b103709bd6fc4f459a701f6b2168105f52f211a",
            profile["ioc"]["updater_sha256"],
        )
        text = text.replace("/usr/apps/mib2_ioc_flash", profile["ioc"]["updater_path"])
        text = text.replace(
            '"sh /etc/boot/startup.sh"', json.dumps(profile["boot_anchor"].rstrip("\n"))
        )
        result = bind(text, bindings)

        run("sh", "-n", input=result, text=True)

        return result.encode()

    payload["request.sh"] = script("ioc-request.sh")
    pins = "".join(
        f"{hashlib.sha256(data).hexdigest()} {len(data)} {name}\n"
        for name, data in payload.items()
    ).encode()

    bindings.update(
        {
            "SESSION_PAYLOAD_BYTES": len(pins),
            "SESSION_PAYLOAD_SHA256": hashlib.sha256(pins).hexdigest(),
        }
    )

    payload["PAYLOADS"] = pins

    for name in ("adapter", "boot", "finish", "cancel"):
        payload[name + ".sh"] = script("ioc-" + name + ".sh")

    inventory = "".join(
        f"{hashlib.sha256(data).hexdigest()} {len(data)} {name}\n"
        for name, data in payload.items()
    ).encode()

    if len(payload) != 13:
        raise ValueError("Unexpected IOC runtime payload count")

    bindings.update(
        {
            "SESSION_INVENTORY_BYTES": len(inventory),
            "SESSION_INVENTORY_SHA256": hashlib.sha256(inventory).hexdigest(),
        }
    )

    entries = {
        details["card"] + "/payload/" + name: data for name, data in payload.items()
    }
    entries[details["card"] + "/payload/FILES"] = inventory
    entries[details["card"] + "/ioc-verify"] = verifier.read_bytes()
    entries[details["card"] + "/install.sh"] = script("ioc-install.sh")

    if previous is not None:
        bindings.update(
            {
                "SESSION_PREVIOUS_ROOT": previous["mmx"],
                "SESSION_PREVIOUS_ID": previous["run"],
                "SESSION_PREVIOUS_IMAGE": previous["image_sha"],
                "SESSION_PREVIOUS_OPERATION": "update"
                if previous["kind"] == "modified"
                else "restore",
                "SESSION_PREVIOUS_REMOTE": previous["remote"],
                "SESSION_PREVIOUS_BOOT_BYTES": previous["installed_bytes"],
                "SESSION_PREVIOUS_BOOT_SHA256": previous["installed_sha"],
            }
        )

        entries[details["card"] + "/recover.sh"] = script("ioc-recover.sh")
        entries[details["card"] + "/recovery-start.sh"] = script(
            "ioc-recovery-start.sh"
        )

    receipt = {
        **details,
        "firmware": profile["id"],
        "application_only": True,
        "recovery_from": previous["run"] if previous else None,
        "files": [
            {
                "path": name,
                "bytes": len(data),
                "sha256": hashlib.sha256(data).hexdigest(),
            }
            for name, data in sorted(entries.items())
        ],
    }
    entries[details["card"] + "/manifest.json"] = (
        json.dumps(receipt, indent=2) + "\n"
    ).encode()

    for name, data in entries.items():
        path = card / name

        if path.exists():
            raise ValueError(f"IOC package path collision: {name}")

        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)

    return {"details": details, "entries": entries}
