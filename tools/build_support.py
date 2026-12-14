"""Local build and deterministic SD packaging helpers."""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import zipfile


ROOT = Path(__file__).resolve().parents[1]


def run(*arguments: str | Path, **options: object) -> subprocess.CompletedProcess:
    return subprocess.run(
        [str(argument) for argument in arguments], check=True, **options
    )


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify(path: Path, expected: dict, label: str) -> None:
    if not path.is_file():
        raise ValueError(f"Missing {label}: {path}")

    if path.stat().st_size != expected["bytes"] or digest(path) != expected["sha256"]:
        raise ValueError(f"{label} does not match the selected firmware/tool version")


def source_path(relative: str) -> Path:
    path = (ROOT / relative).resolve()

    if not path.is_relative_to(ROOT) or not path.is_file():
        raise ValueError(f"Invalid project source: {relative}")

    return path


def load_profile(name: str) -> dict:
    if not re.fullmatch(r"[a-z0-9][a-z0-9-]{0,95}", name):
        raise ValueError("Invalid firmware profile name")

    path = ROOT / "firmware" / f"{name}.json"

    if not path.is_file():
        supported = ", ".join(
            sorted(
                p.stem
                for p in (ROOT / "firmware").glob("*.json")
                if not p.stem.endswith(".ioc")
            )
        )

        raise ValueError(
            f"Unsupported firmware profile {name!r}. Available: {supported}"
        )

    profile = json.loads(path.read_text())

    if profile["id"] != name or profile["format"] != 1:
        raise ValueError("Invalid firmware profile identity/format")

    for field in ("train", "mu", "variant"):
        if not re.fullmatch(r"[A-Za-z0-9_.-]+", profile[field]):
            raise ValueError(f"Invalid firmware identity field: {field}")

    return profile


def require_images(profile: dict, *, rust: bool = False) -> None:
    tools = profile["toolchains"]
    keys = ["c_image", "java_image"] + (
        ["rust_image", "java_audit_image"] if rust else []
    )

    for key in keys:
        run("docker", "image", "inspect", tools[key], stdout=subprocess.DEVNULL)

    version = run(
        "docker",
        "run",
        "--rm",
        "--platform=linux/amd64",
        "--network=none",
        tools["c_image"],
        "arm-unknown-nto-qnx6.5.0eabi-gcc",
        "-dumpversion",
        capture_output=True,
        text=True,
    ).stdout.strip()

    if version != tools["gcc"]:
        raise ValueError(f"QNX compiler is {version}, expected {tools['gcc']}")

    assembler = run(
        "docker",
        "run",
        "--rm",
        "--platform=linux/amd64",
        "--network=none",
        tools["c_image"],
        "arm-unknown-nto-qnx6.5.0eabi-as",
        "--version",
        capture_output=True,
        text=True,
    ).stdout.splitlines()[0]

    if not re.search(r"\b" + re.escape(tools["assembler"]) + r"\b", assembler):
        raise ValueError("QNX assembler version does not match the firmware profile")

    if rust:
        actual = run(
            "docker",
            "run",
            "--rm",
            "--platform=linux/amd64",
            "--network=none",
            tools["rust_image"],
            "rustc",
            "--version",
            capture_output=True,
            text=True,
        ).stdout.strip()

        if actual != "rustc " + tools["rust"]:
            raise ValueError(
                "Rust compiler version does not match the firmware profile"
            )


def check_java_inputs(profile: dict, classes: Path, compiler: Path) -> None:
    verify(compiler, profile["toolchains"]["ecj"], "ECJ compiler")

    with zipfile.ZipFile(classes) as jar:
        for name, expected in profile["hmi_classes"].items():
            if hashlib.sha256(jar.read(name)).hexdigest() != expected:
                raise ValueError(f"HMI class library is incompatible: {name}")


def compile_java(
    profile: dict, classes: Path, compiler: Path, work: Path, name: str
) -> Path:
    output = work / name
    sources = output / "source"
    compiled = output / "classes"

    compiled.mkdir(parents=True)
    sources.mkdir()

    for relative in profile["java_sources"]:
        directory = (ROOT / relative).resolve()

        if not directory.is_relative_to(ROOT) or not directory.is_dir():
            raise ValueError("Invalid Java source directory in firmware profile")

        for source in sorted(directory.rglob("*.java")):
            target = sources / source.relative_to(directory)

            if target.exists():
                raise ValueError(f"Overlapping Java sources: {source.name}")

            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)

    run(
        "docker",
        "run",
        "--rm",
        "--network=none",
        "-v",
        f"{sources}:/source:ro",
        "-v",
        f"{compiled}:/classes",
        "-v",
        f"{compiler}:/tools/ecj.jar:ro",
        "-v",
        f"{classes}:/tools/hmi.jar:ro",
        profile["toolchains"]["java_image"],
        "java",
        "-jar",
        "/tools/ecj.jar",
        "-source",
        profile["toolchains"]["java_target"],
        "-target",
        profile["toolchains"]["java_target"],
        "-encoding",
        "UTF-8",
        "-warn:none",
        "-classpath",
        "/tools/hmi.jar",
        "-d",
        "/classes",
        "/source",
    )

    entries = {
        path.relative_to(compiled).as_posix(): path.read_bytes()
        for path in sorted(compiled.rglob("*.class"))
    }

    if not entries:
        raise ValueError("Java compiler produced no classes")

    entries["META-INF/MANIFEST.MF"] = (
        f"Manifest-Version: 1.0\r\nCreated-By: R8 SD build ({profile['id']})\r\n\r\n".encode()
    )
    jar = output / f"{name}.jar"

    write_zip(jar, entries)
    run(
        "docker",
        "run",
        "--rm",
        "--network=none",
        "-v",
        f"{output}:/out:ro",
        "-v",
        f"{ROOT / 'tools/VerifyArchive.java'}:/tools/VerifyArchive.java:ro",
        "-v",
        f"{classes}:/tools/hmi.jar:ro",
        profile["toolchains"]["java_image"],
        "sh",
        "-ec",
        "mkdir /tmp/verify; javac -d /tmp/verify /tools/VerifyArchive.java; "
        f"java -Xverify:all -cp /tmp/verify:/out/{name}.jar:/tools/hmi.jar VerifyArchive /out/{name}.jar",
    )

    return jar


def compile_native(
    profile: dict,
    output: Path,
    source: str,
    name: str,
    *,
    shared: bool = False,
    defines: tuple[str, ...] = (),
) -> Path:
    output.mkdir(parents=True, exist_ok=True)

    arguments = [
        "-std=gnu11",
        "-O2",
        "-s",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-mno-unaligned-access",
        "-I/out",
    ]

    if shared:
        arguments += ["-fPIC", "-shared"]

    arguments += [f"-D{value}" for value in defines]
    run(
        "docker",
        "run",
        "--rm",
        "--platform=linux/amd64",
        "--network=none",
        "-v",
        f"{ROOT / 'native'}:/source:ro",
        "-v",
        f"{output}:/out",
        profile["toolchains"]["c_image"],
        "arm-unknown-nto-qnx6.5.0eabi-gcc",
        *arguments,
        "-o",
        f"/out/{name}",
        f"/source/{source}",
    )

    path = output / name
    header = path.read_bytes()[:20]

    if (
        header[:6] != b"\x7fELF\x01\x01"
        or int.from_bytes(header[18:20], "little") != 40
    ):
        raise ValueError(f"Native compiler did not produce QNX ARM ELF32: {name}")

    return path


def header(path: Path, values: dict[str, str | int]) -> None:
    lines = []

    for name, value in values.items():
        if not re.fullmatch(r"[A-Z][A-Z0-9_]*", name):
            raise ValueError("Invalid generated C macro")

        literal = (
            json.dumps(value, ensure_ascii=True)
            if isinstance(value, str)
            else str(value)
        )

        lines.append(f"#define {name} {literal}\n")

    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("".join(lines))


def bind(text: str, values: dict[str, str | int]) -> str:
    for name in sorted(values, key=len, reverse=True):
        text = text.replace(name, str(values[name]))

    pending = re.findall(
        r"@R8_[A-Z0-9_]+@|\bSESSION_(?:MMX|CARD|REMOTE|OPERATION|IMAGE_KIND|IMAGE_SHA256|"
        r"RECOVERY|(?:PAYLOAD|INVENTORY|VERIFY|REBOOT|BOOT|INSTALLED)_(?:BYTES|SHA256)|"
        r"PREVIOUS_[A-Z0-9_]+)\b",
        text,
    )

    if pending:
        raise ValueError(f"Unbound SD source placeholders: {sorted(set(pending))}")

    return text


def sums(entries: dict[str, bytes]) -> bytes:
    return "".join(
        f"{hashlib.sha256(data).hexdigest()}  {name}\n"
        for name, data in sorted(entries.items())
    ).encode()


def write_zip(path: Path, entries: dict[str, bytes]) -> None:
    with zipfile.ZipFile(
        path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9
    ) as archive:
        for name, data in sorted(entries.items()):
            info = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))
            executable = name.endswith(".sh") or data.startswith(b"\x7fELF")
            info.external_attr = (0o755 if executable else 0o644) << 16
            info.compress_type = zipfile.ZIP_DEFLATED

            archive.writestr(
                info, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=9
            )

    with zipfile.ZipFile(path) as archive:
        if archive.testzip() is not None or any(
            archive.read(name) != data for name, data in entries.items()
        ):
            raise ValueError("Archive verification failed")


def publish(profile: dict, card: Path, destination: Path, label: str) -> Path:
    destination = destination.resolve()

    if destination.exists():
        raise ValueError("Output already exists; choose a new --output directory")

    if not destination.is_relative_to((ROOT / "dist").resolve()):
        raise ValueError("Build output must be a new directory below dist/")

    entries = {
        path.relative_to(card).as_posix(): path.read_bytes()
        for path in sorted(card.rglob("*"))
        if path.is_file()
    }

    if any(
        name.startswith("/") or ".." in Path(name).parts or "\\" in name
        for name in entries
    ):
        raise ValueError("Unsafe SD package path")

    if len({name.casefold() for name in entries}) != len(entries):
        raise ValueError("Case-insensitive SD filename collision")

    entries.pop("SHA256SUMS", None)

    entries["SHA256SUMS"] = sums(entries)

    destination.parent.mkdir(parents=True, exist_ok=True)

    archive_name = f"{label}-{profile['id']}-sd.zip"

    with tempfile.TemporaryDirectory(
        prefix=".r8-output-", dir=destination.parent
    ) as raw:
        staged = Path(raw) / "complete"
        folder = staged / "sd"

        folder.mkdir(parents=True)

        for name, data in entries.items():
            path = folder / name

            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
            path.chmod(
                0o755 if name.endswith(".sh") or data.startswith(b"\x7fELF") else 0o644
            )

        write_zip(staged / archive_name, entries)

        if destination.exists():
            raise ValueError("Output directory was created by another process")

        staged.rename(destination)

    archive = destination / archive_name

    print(f"Built {archive.name}: {len(entries)} files, SHA-256 {digest(archive)}")

    return archive
