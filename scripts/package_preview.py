"""Create and verify an Apple Silicon Cathode preview archive from built binaries."""
import argparse
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import platform
import struct
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SCHEMA = "cathode-macos-arm64-preview-v1"
FILES = {"bin/cathode": 0o755, "bin/capture": 0o755, "LICENSE": 0o644,
         "README.txt": 0o644, "MANIFEST.json": 0o644}
MAX_BYTES = 64 * 1024 * 1024
USAGE = b"""Cathode native Apple Silicon preview
====================================
This archive contains two native arm64 Mach-O executables and the license.
Run bin/cathode --help for controls, or bin/cathode terrain in a truecolor
terminal. Capture without a terminal:
  bin/capture terrain 10 terrain.png 320 240
  bin/capture --gif terrain 30 terrain.gif 320 240
Use absolute binary paths when running from a different directory.
Built and tested on the recorded Apple Silicon CI environment. No Intel,
Linux, older macOS, signing or notarization compatibility is asserted.
"""


def digest(data):
    return hashlib.sha256(data).hexdigest()


def command(args):
    return subprocess.check_output(args, cwd=ROOT, text=True).strip()


def mach_arm64(data):
    # MH_MAGIC_64, CPU_TYPE_ARM64 and MH_EXECUTE; native little endian.
    return len(data) >= 32 and struct.unpack_from("<III", data, 0)[0:2] == (
        0xFEEDFACF, 0x0100000C
    ) and struct.unpack_from("<I", data, 12)[0] == 2


def dependencies(binary):
    rows = command(["otool", "-L", str(binary)]).splitlines()[1:]
    deps = [row.strip().split(" (", 1)[0] for row in rows]
    if not deps or any(not p.startswith(("/usr/lib/", "/System/Library/")) for p in deps):
        raise ValueError("preview executable has a non-system dynamic dependency")
    return deps


def build_data():
    if sys.platform != "darwin" or platform.machine() != "arm64":
        raise ValueError("native package requires Apple Silicon macOS")
    if command(["git", "status", "--porcelain", "--untracked-files=no"]):
        raise ValueError("tracked checkout changes prevent exact source attribution")
    commit = command(["git", "rev-parse", "HEAD"])
    if len(commit) != 40 or any(c not in "0123456789abcdef" for c in commit):
        raise ValueError("invalid source commit")
    data = {"LICENSE": (ROOT / "LICENSE").read_bytes(), "README.txt": USAGE}
    linked = {}
    for name in ("cathode", "capture"):
        binary = ROOT / "build" / "bin" / name
        if binary.is_symlink() or not binary.is_file() or not os.access(binary, os.X_OK):
            raise ValueError(f"missing or non-executable native binary: {name}")
        value = binary.read_bytes()
        if not mach_arm64(value):
            raise ValueError(f"not an arm64 Mach-O executable: {name}")
        data["bin/" + name] = value
        linked[name] = dependencies(binary)
    manifest = {
        "format": SCHEMA,
        "source_commit": commit,
        "platform": "darwin-arm64",
        "macos_build": platform.mac_ver()[0],
        "clang": command(["clang", "--version"]),
        "rustc": command(["rustc", "--version"]),
        "cargo": command(["cargo", "--version"]),
        "system_dependencies": linked,
        "files": {
            name: {"sha256": digest(value), "size": len(value), "mode": FILES[name]}
            for name, value in sorted(data.items())
        },
    }
    data["MANIFEST.json"] = (json.dumps(manifest, sort_keys=True, indent=2) + "\n").encode()
    if sum(map(len, data.values())) > MAX_BYTES:
        raise ValueError("preview package exceeds size bound")
    return data


def pack(output):
    data = build_data()
    output = output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as stream:
            temporary = Path(stream.name)
            with gzip.GzipFile(filename="", mode="wb", fileobj=stream, mtime=0) as zipped:
                with tarfile.open(fileobj=zipped, mode="w", format=tarfile.USTAR_FORMAT) as archive:
                    for name, value in sorted(data.items()):
                        entry = tarfile.TarInfo(name)
                        entry.size = len(value)
                        entry.mode = FILES[name]
                        entry.uid = entry.gid = entry.mtime = 0
                        archive.addfile(entry, io.BytesIO(value))
        temporary.replace(output)
    finally:
        if temporary and temporary.exists():
            temporary.unlink()
    print(f"Cathode archive SHA256: {digest(output.read_bytes())}")


def verify(archive_path, expected_commit=None):
    data = {}
    total = 0
    with tarfile.open(archive_path, mode="r:gz") as archive:
        for entry in archive:
            if (entry.name not in FILES or entry.name in data or not entry.isfile()
                    or entry.mode != FILES[entry.name]
                    or entry.uid != 0 or entry.gid != 0 or entry.mtime != 0):
                raise ValueError(f"unexpected archive member: {entry.name}")
            total += entry.size
            if total > MAX_BYTES:
                raise ValueError("preview package exceeds size bound")
            stream = archive.extractfile(entry)
            if stream is None:
                raise ValueError("missing archive member data")
            data[entry.name] = stream.read()
    if set(data) != set(FILES):
        raise ValueError("incomplete preview archive")
    info = json.loads(data["MANIFEST.json"])
    if info.get("format") != SCHEMA or info.get("platform") != "darwin-arm64":
        raise ValueError("unsupported preview package scope")
    commit = info.get("source_commit", "")
    if not isinstance(commit, str) or len(commit) != 40 or any(c not in "0123456789abcdef" for c in commit):
        raise ValueError("invalid manifest source revision")
    if expected_commit is not None and commit != expected_commit:
        raise ValueError("unexpected manifest source revision")
    actual = {name: {"sha256": digest(value), "size": len(value), "mode": FILES[name]}
              for name, value in data.items() if name != "MANIFEST.json"}
    if info.get("files") != actual:
        raise ValueError("manifest file bytes do not match")
    for name in ("cathode", "capture"):
        if not mach_arm64(data["bin/" + name]):
            raise ValueError("manifest payload is not arm64 Mach-O")
        deps = info["system_dependencies"][name]
        if not deps or not all(isinstance(p, str) and p.startswith(("/usr/lib/", "/System/Library/"))
                               for p in deps):
            raise ValueError("unexpected dynamic dependency metadata")
    print(f"Verified 2 native binaries and manifest for {commit}")
    return data


def extract(archive_path, destination, expected_commit=None):
    data = verify(archive_path, expected_commit)
    if destination.is_symlink() or (destination.exists() and any(destination.iterdir())):
        raise ValueError("extraction requires an empty directory")
    destination.mkdir(parents=True, exist_ok=True)
    for name, value in data.items():
        path = destination / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(value)
        path.chmod(FILES[name])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    p = sub.add_parser("pack"); p.add_argument("archive", type=Path)
    p = sub.add_parser("verify"); p.add_argument("archive", type=Path)
    p.add_argument("--commit")
    p = sub.add_parser("extract"); p.add_argument("archive", type=Path)
    p.add_argument("destination", type=Path); p.add_argument("--commit")
    args = parser.parse_args()
    try:
        if args.action == "pack":
            pack(args.archive)
        elif args.action == "verify":
            verify(args.archive, args.commit)
        else:
            extract(args.archive, args.destination, args.commit)
    except (OSError, ValueError, KeyError, TypeError, tarfile.TarError, subprocess.CalledProcessError) as exc:
        print(f"Preview package failed: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
