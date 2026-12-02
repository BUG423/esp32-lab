#!/usr/bin/env python3
"""Package actual IDF flash artifacts using the build's offsets and settings."""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

FLASH_SCRIPT = '''#!/usr/bin/env python3
import argparse, hashlib, json, pathlib, subprocess, sys
root = pathlib.Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description="Verify and flash this package")
parser.add_argument("--port", required=True)
parser.add_argument("--baud", type=int, default=460800)
parser.add_argument("--dry-run", action="store_true")
args = parser.parse_args()
if not 9600 <= args.baud <= 2000000: parser.error("invalid baud")
manifest = json.loads((root / "manifest.json").read_text())
for name, expected in manifest["artifacts"].items():
    if pathlib.Path(name).name != name: sys.exit("invalid artifact name")
    path = root / name
    if not path.is_file() or path.stat().st_size != expected["size"] or hashlib.sha256(path.read_bytes()).hexdigest() != expected["sha256"]:
        sys.exit("missing or corrupt artifact: " + name)
data = json.loads((root / "flasher_args.json").read_text())
command = [sys.executable, "-m", "esptool", "--chip", data["extra_esptool_args"]["chip"], "--port", args.port, "--baud", str(args.baud), "--before", "default_reset", "--after", "hard_reset", "write_flash"]
command += data["write_flash_args"]
for offset, name in sorted(data["flash_files"].items(), key=lambda item: int(item[0], 0)):
    command += [offset, str(root / name)]
if args.dry_run: print(json.dumps(command))
else: sys.exit(subprocess.run(command, cwd=root).returncode)
'''


def digest(path: Path) -> dict:
    return {"size": path.stat().st_size, "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}


def package(build: Path, output: Path) -> dict:
    build, output = build.resolve(), output.resolve()
    if output.exists():
        raise ValueError(f"output already exists: {output}; choose a new release directory")
    data = json.loads((build / "flasher_args.json").read_text())
    files = data.get("flash_files", {})
    if not files or "app" not in data or data["app"].get("file") not in files.values():
        raise ValueError("missing app or flash artifacts in IDF metadata")
    if files.get(data["app"].get("offset")) != data["app"].get("file"):
        raise ValueError("app offset disagrees with flash_files")
    chip = data.get("extra_esptool_args", {}).get("chip")
    if chip not in ("esp32", "esp32s3"):
        raise ValueError("unsupported or missing chip")
    names, validated, ranges = set(), {}, []
    for offset, filename in files.items():
        address = int(offset, 0)
        source = (build / filename).resolve()
        if not source.is_relative_to(build) or not source.is_file() or not source.stat().st_size:
            raise ValueError(f"missing, empty or external flash artifact: {filename}")
        if address < 0 or source.name in names:
            raise ValueError("invalid offset or duplicate artifact filename")
        names.add(source.name)
        validated[offset] = source
        ranges.append((address, address + source.stat().st_size))
    ranges.sort()
    if any(right[0] < left[1] for left, right in zip(ranges, ranges[1:])):
        raise ValueError("overlapping flash artifacts")
    args = data.get("write_flash_args", [])
    if len(args) % 2 or any(args[i] not in ("--flash_mode", "--flash_size", "--flash_freq") for i in range(0, len(args), 2)):
        raise ValueError("unsupported flash settings")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".firmware-", dir=output.parent) as directory:
        staging = Path(directory) / "package"
        staging.mkdir()
        for source in validated.values():
            shutil.copyfile(source, staging / source.name)
        # Keep the package self-contained, including all metadata file entries.
        for value in data.values():
            if isinstance(value, dict) and "file" in value:
                value["file"] = Path(value["file"]).name
        data["flash_files"] = {offset: source.name for offset, source in validated.items()}
        (staging / "flasher_args.json").write_text(json.dumps(data, indent=2) + "\n")
        (staging / "flash.py").write_text(FLASH_SCRIPT)
        description = build / "project_description.json"
        info = json.loads(description.read_text()) if description.exists() else {}
        revision = subprocess.run(["git", "rev-parse", "HEAD"], cwd=Path(__file__).resolve().parents[1],
                                  text=True, capture_output=True).stdout.strip()
        dirty = bool(subprocess.run(["git", "status", "--porcelain", "--untracked-files=no"],
                     cwd=Path(__file__).resolve().parents[1], text=True, capture_output=True).stdout)
        manifest = {"schema": 1, "chip": chip, "source_revision": revision, "source_dirty": dirty,
                    "project": info.get("project_name"), "idf_version": info.get("idf_ver"),
                    "app_offset": data["app"]["offset"], "hardware_verified": False,
                    "artifacts": {path.name: digest(path) for path in sorted(staging.iterdir())}}
        (staging / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        staging.rename(output)
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        result = package(args.build, args.output)
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.exit(1, f"Package failed: {exc}\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
