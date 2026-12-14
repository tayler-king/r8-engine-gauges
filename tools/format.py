#!/usr/bin/env python3
"""Format this repository's source, or check it without changing files."""

from __future__ import annotations

import argparse
import ast
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
PRETTIER_VERSION = "3.10.3"
DOCKERFMT_VERSION = "1.0.0"
EXCLUDED = {".git", ".venv-format", "dist", "node_modules", "__pycache__"}


def executable(name: str) -> str:
    local = ROOT / ".venv-format/bin" / name
    found = str(local) if local.is_file() else shutil.which(name)

    if found is None:
        raise SystemExit(f"Missing {name}; see the README formatting setup.")

    return found


def run(arguments: list[str], files: list[str]) -> None:
    if not files:
        return

    print(f"{Path(arguments[0]).name}: {len(files)} file(s)", flush=True)

    result = subprocess.run([*arguments, *files], cwd=ROOT)

    if result.returncode:
        raise SystemExit(result.returncode)


def space_python(files: list[str], check: bool) -> None:
    blocks = (
        ast.If,
        ast.For,
        ast.AsyncFor,
        ast.While,
        ast.With,
        ast.AsyncWith,
        ast.Try,
        ast.TryStar,
        ast.Match,
    )
    flow = (*blocks, ast.Return, ast.Raise, ast.Break, ast.Continue)
    assignments = (ast.Assign, ast.AnnAssign)

    for name in files:
        path = ROOT / name
        source = path.read_text()
        lines = source.splitlines(keepends=True)
        gaps: set[int] = set()

        for parent in ast.walk(ast.parse(source)):
            for field in ("body", "orelse", "finalbody"):
                body = getattr(parent, field, None)

                if not isinstance(body, list):
                    continue

                for previous, current in zip(body, body[1:]):
                    if not isinstance(previous, ast.stmt) or not isinstance(
                        current, ast.stmt
                    ):
                        continue

                    if not (
                        isinstance(current, flow)
                        or isinstance(previous, blocks)
                        or isinstance(previous, assignments)
                        != isinstance(current, assignments)
                    ):
                        continue

                    decorators = getattr(current, "decorator_list", [])
                    start = (decorators[0].lineno if decorators else current.lineno) - 1

                    while start > (previous.end_lineno or 0) and lines[
                        start - 1
                    ].lstrip().startswith("#"):
                        start -= 1

                    if start and lines[start - 1].strip():
                        gaps.add(start)

        expanded = "".join(
            ("\n" if index in gaps else "") + line for index, line in enumerate(lines)
        )

        if expanded != source:
            if check:
                raise SystemExit(f"Needs declaration/control-flow spacing: {name}")

            path.write_text(expanded)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)

    parser.add_argument(
        "--check", action="store_true", help="fail if any source needs formatting"
    )

    options = parser.parse_args()
    result = subprocess.run(
        ["git", "ls-files", "--cached", "--others", "--exclude-standard", "-z"],
        cwd=ROOT,
        check=True,
        capture_output=True,
    )
    files = sorted(
        {
            name.decode()
            for name in result.stdout.split(b"\0")
            if name
            and not EXCLUDED.intersection(Path(name.decode()).parts)
            and Path(name.decode()).suffix.lower() != ".patch"
            and not (ROOT / name.decode()).is_symlink()
            and (ROOT / name.decode()).is_file()
        }
    )
    groups: dict[str, list[str]] = {
        name: [] for name in ("c", "python", "shell", "java", "rust", "web", "docker")
    }

    for name in files:
        path = Path(name)
        suffix = path.suffix.lower()

        if suffix in {".c", ".h", ".cc", ".cpp", ".cxx", ".hpp"}:
            groups["c"].append(name)
        elif suffix == ".py":
            groups["python"].append(name)
        elif (
            suffix in {".sh", ".bash", ".ksh", ".env"}
            or path.parent.name == ".githooks"
        ):
            groups["shell"].append(name)
        elif suffix == ".java":
            groups["java"].append(name)
        elif suffix == ".rs":
            groups["rust"].append(name)
        elif suffix in {
            ".js",
            ".mjs",
            ".cjs",
            ".ts",
            ".tsx",
            ".jsx",
            ".json",
            ".yaml",
            ".yml",
            ".md",
        }:
            groups["web"].append(name)
        elif "dockerfile" in path.name.lower():
            groups["docker"].append(name)

    if groups["c"] or groups["java"]:
        run(
            [
                executable("uncrustify"),
                "-c",
                str(ROOT / "uncrustify.cfg"),
                *(["--check"] if options.check else ["--no-backup", "--replace"]),
            ],
            [*groups["c"], *groups["java"]],
        )

    if groups["python"]:
        run(
            [
                executable("ruff"),
                "format",
                "--isolated",
                "--target-version",
                "py312",
                *(["--check"] if options.check else []),
            ],
            groups["python"],
        )
        space_python(groups["python"], options.check)

    if groups["shell"]:
        run([executable("shfmt"), "-d" if options.check else "-w"], groups["shell"])

    if groups["rust"]:
        run(
            [
                executable("rustfmt"),
                "--edition",
                "2024",
                *(["--check"] if options.check else []),
            ],
            groups["rust"],
        )

    if groups["web"]:
        run(
            [
                executable("npm"),
                "exec",
                "--yes",
                "--package",
                f"prettier@{PRETTIER_VERSION}",
                "--",
                "prettier",
                "--no-config",
                "--no-editorconfig",
                "--check" if options.check else "--write",
            ],
            groups["web"],
        )

    if groups["docker"]:
        run(
            [
                executable("npm"),
                "exec",
                "--yes",
                "--package",
                f"@reteps/dockerfmt@{DOCKERFMT_VERSION}",
                "--",
                "dockerfmt",
                "--check" if options.check else "--write",
            ],
            groups["docker"],
        )


if __name__ == "__main__":
    main()
