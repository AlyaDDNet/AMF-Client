#!/usr/bin/env python3
"""Audit every ELF in a Linux distribution for safe RPATH and dependencies."""

import argparse
import re
import subprocess
import sys
from pathlib import Path


def run(args):
    return subprocess.run(args, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", required=True, type=Path, help="Extracted Linux package root")
    parser.add_argument("--report", type=Path, help="Write the audit report to this path")
    args = parser.parse_args()
    root = args.root.resolve()
    if not root.is_dir():
        parser.error(f"package root does not exist: {root}")

    issues = []
    report = []
    elfs = []
    for path in sorted(root.rglob("*")):
        if not path.is_file():
            continue
        try:
            with path.open("rb") as file:
                if file.read(4) != b"\x7fELF":
                    continue
        except OSError as error:
            issues.append(f"Cannot read {path.relative_to(root)}: {error}")
            continue

        relative = path.relative_to(root).as_posix()
        elfs.append(relative)
        dynamic = run(["readelf", "-dW", str(path)])
        if dynamic.returncode != 0:
            issues.append(f"readelf failed for {relative}: {dynamic.stdout.strip()}")
            continue
        for line in dynamic.stdout.splitlines():
            match = re.search(r"\((?:RPATH|RUNPATH)\).*\[([^]]*)\]", line)
            if not match:
                continue
            value = match.group(1)
            report.append(f"{relative}: {line.strip()}")
            entries = value.split(":")
            if any(not entry for entry in entries):
                issues.append(f"{relative}: empty RPATH/RUNPATH component: {value!r}")
            for entry in entries:
                if entry != "$ORIGIN" and not entry.startswith("$ORIGIN/"):
                    issues.append(f"{relative}: non-relocatable RPATH/RUNPATH entry: {entry!r}")

        dependencies = run(["ldd", str(path)])
        report.append(f"\n== ldd {relative} ==")
        report.extend(dependencies.stdout.rstrip().splitlines())
        if "not found" in dependencies.stdout:
            issues.append(f"{relative}: unresolved dynamic dependency:\n{dependencies.stdout.strip()}")
        static_elf = "not a dynamic executable" in dependencies.stdout or "statically linked" in dependencies.stdout
        if dependencies.returncode != 0 and not static_elf:
            issues.append(f"{relative}: ldd failed:\n{dependencies.stdout.strip()}")

        versions = run(["readelf", "--version-info", str(path)])
        if versions.returncode == 0:
            needs_section = versions.stdout.split("Version needs section", 1)
            needed = needs_section[1].split("Version definition section", 1)[0] if len(needs_section) == 2 else ""
            required_versions = set(re.findall(r"Name:\s+((?:GLIBC|GLIBCXX|CXXABI)_[0-9.]+)", needed))
            for namespace in ("GLIBC", "GLIBCXX", "CXXABI"):
                candidates = [value for value in required_versions if value.startswith(namespace + "_")]
                if candidates:
                    report.append(f"{relative}: highest required {namespace}: {max(candidates, key=lambda value: tuple(int(part) for part in value.split('_', 1)[1].split('.')))}")

    if not elfs:
        issues.append("No ELF files found in Linux distribution")
    report.insert(0, f"ELF files audited: {len(elfs)}")
    report.extend(f"ELF: {path}" for path in elfs)
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text("\n".join(report + (["", "FAILURES:"] + issues if issues else ["", "RESULT: PASS"])) + "\n", encoding="utf-8")
    print("\n".join(report))
    if issues:
        print("\nFAILURES:\n" + "\n".join(issues), file=sys.stderr)
        return 1
    print(f"PASS: all {len(elfs)} packaged ELF files have relocatable RPATH and resolved dependencies")
    return 0


if __name__ == "__main__":
    sys.exit(main())
