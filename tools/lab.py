#!/usr/bin/env python3
"""Project inventory, preflight, reproducible target-isolated IDF builds."""
from __future__ import annotations
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
PROJECTS = json.loads((ROOT / "projects.json").read_text())


def check() -> int:
    errors = []
    for name, spec in PROJECTS.items():
        project = ROOT / name
        if not (project / "README.md").is_file():
            errors.append(f"{name}: missing README")
        if not spec["hardware"] or not spec["targets"]:
            errors.append(f"{name}: missing hardware/target contract")
        if spec["kind"] != "idf":
            continue
        firmware = project / "firmware"
        for item in ("CMakeLists.txt", "main/CMakeLists.txt", "sdkconfig.defaults", "partitions.csv"):
            if not (firmware / item).is_file():
                errors.append(f"{name}: missing {item}")
    for error in errors:
        print(error, file=sys.stderr)
    print(f"Inventory: {len(PROJECTS)} projects, {len(errors)} errors")
    return int(bool(errors))


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("projects", nargs="*", help="default: all IDF projects")
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--check", action="store_true", help="validate inventory without a toolchain")
    parser.add_argument("--clean", "-c", action="store_true")
    parser.add_argument("--target", help="must be supported by every selected project")
    parser.add_argument("--profile", default="default", help="default or an existing firmware/profiles/<name>.defaults")
    parser.add_argument("--menuconfig", action="store_true")
    parser.add_argument("--flash", metavar="PORT", help="build and flash an explicit serial port")
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args(argv)
    if args.list:
        for name, spec in PROJECTS.items():
            print(f"{name:28} {','.join(spec['targets']):15} {spec['hardware']}")
        return 0
    if args.check:
        return check()
    selected = args.projects or [name for name, spec in PROJECTS.items() if spec["kind"] == "idf"]
    if len(set(selected)) != len(selected):
        parser.error("duplicate projects")
    for name in selected:
        if name not in PROJECTS:
            parser.error(f"unknown project: {name}")
        if args.target and args.target not in PROJECTS[name]["targets"]:
            parser.error(f"{name} does not support {args.target}")
        if args.profile != "default" and (not args.profile.replace("-", "").isalnum() or not
                (ROOT / name / "firmware" / "profiles" / f"{args.profile}.defaults").is_file()):
            parser.error(f"{name} has no profile {args.profile!r}")
    if args.flash and len(selected) != 1:
        parser.error("--flash requires one project")
    if not args.dry_run and not shutil.which("idf.py"):
        parser.error("ESP-IDF unavailable; source /path/to/esp-idf/export.sh first")
    failures = []
    for name in selected:
        if PROJECTS[name]["kind"] == "micropython":
            command = ["bash", str(ROOT / name / "build.sh")]
            if args.dry_run:
                print(json.dumps(command))
                continue
            if subprocess.run(command, cwd=ROOT).returncode:
                failures.append(name)
            continue
        target = args.target or PROJECTS[name]["targets"][0]
        firmware = ROOT / name / "firmware"
        # Different targets and profiles never share sdkconfig or CMake cache.
        build = firmware / "build" / f"{target}-{args.profile}"
        defaults = [str(firmware / "sdkconfig.defaults")]
        profile = firmware / "profiles" / f"{args.profile}.defaults"
        if profile.is_file():
            defaults.append(str(profile))
        command = ["idf.py", "-B", str(build), "-D", f"IDF_TARGET={target}",
                   "-D", f"SDKCONFIG={build / 'sdkconfig'}", "-D", f"SDKCONFIG_DEFAULTS={';'.join(defaults)}"]
        if args.flash:
            command += ["-p", args.flash]
        command += ["menuconfig"] if args.menuconfig else ["reconfigure", "build"]
        if args.flash:
            command += ["flash"]
        print(f"{name} [{target}/{args.profile}]", flush=True)
        if args.dry_run:
            print(json.dumps(command))
            continue
        if args.clean and build.is_dir():
            shutil.rmtree(build)
        env = os.environ.copy()
        env.pop("IDF_TARGET", None)
        if subprocess.run(command, cwd=firmware, env=env).returncode:
            failures.append(name)
    if failures:
        print("Failed: " + ", ".join(failures), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
