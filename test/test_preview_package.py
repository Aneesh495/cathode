"""Detached executable and archive verification for the native preview."""
import hashlib
import json
from pathlib import Path
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
PACKAGER = ROOT / "scripts/package_preview.py"


def run(*args, cwd):
    return subprocess.check_output([str(arg) for arg in args], cwd=cwd, text=True, stderr=subprocess.STDOUT)


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def png(path, width, height):
    data = path.read_bytes()
    require(data[:8] == b"\x89PNG\r\n\x1a\n", "PNG signature")
    pos, pixels, header, ended = 8, [], None, False
    while pos < len(data):
        require(pos + 12 <= len(data), "truncated PNG chunk")
        size = struct.unpack_from(">I", data, pos)[0]
        kind = data[pos+4:pos+8]
        end = pos + 8 + size
        require(end + 4 <= len(data), "truncated PNG payload")
        payload = data[pos+8:end]
        require(zlib.crc32(kind + payload) == struct.unpack_from(">I", data, end)[0],
                "PNG CRC mismatch")
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", payload)
        elif kind == b"IDAT":
            pixels.append(payload)
        elif kind == b"IEND":
            require(size == 0 and end + 4 == len(data), "PNG malformed ending")
            ended = True
        pos = end + 4
    require(header == (width, height, 8, 2, 0, 0, 0) and ended, "PNG dimensions/format")
    raw = zlib.decompress(b"".join(pixels))
    row = 1 + 3 * width
    require(len(raw) == row * height and all(raw[i] == 0 for i in range(0, len(raw), row)),
            "PNG raster scanlines")
    require(any(raw), "PNG raster is empty")


def gif(path, width, height, expected_frames):
    data = path.read_bytes()
    require(data[:6] == b"GIF89a" and struct.unpack_from("<HH", data, 6) == (width, height),
            "GIF dimensions/format")
    packed = data[10]
    pos = 13 + (3 * (2 ** ((packed & 7) + 1)) if packed & 128 else 0)
    frames = 0

    def subblocks(offset):
        while True:
            require(offset < len(data), "truncated GIF block")
            size = data[offset]
            offset += 1
            if size == 0:
                return offset
            offset += size
            require(offset <= len(data), "truncated GIF subblock")

    while pos < len(data):
        marker = data[pos]; pos += 1
        if marker == 0x3B:
            require(pos == len(data) and frames == expected_frames, "GIF frame count/ending")
            return
        if marker == 0x21:
            pos = subblocks(pos + 1)
        elif marker == 0x2C:
            require(pos + 9 <= len(data), "truncated image descriptor")
            x, y, w, h = struct.unpack_from("<HHHH", data, pos)
            require((x, y, w, h) == (0, 0, width, height), "GIF frame geometry")
            flags = data[pos+8]
            pos += 9
            if flags & 128:
                pos += 3 * (2 ** ((flags & 7) + 1))
            require(pos < len(data) and 2 <= data[pos] <= 8, "GIF LZW code size")
            pos = subblocks(pos + 1)
            frames += 1
        else:
            raise AssertionError(f"unrecognized GIF marker {marker}")
    raise AssertionError("missing GIF trailer")


def main(output):
    output = Path(output).resolve()
    commit = run("git", "rev-parse", "HEAD", cwd=ROOT).strip()
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        same = work / "again.tar.gz"
        print(run(sys.executable, PACKAGER, "pack", output, cwd=work), end="")
        run(sys.executable, PACKAGER, "pack", same, cwd=ROOT)
        require(output.read_bytes() == same.read_bytes(), "archive not reproducible from same binaries")
        detached = work / "detached"
        print(run(sys.executable, PACKAGER, "extract", output, detached, "--commit", commit, cwd=work), end="")
        require(not (detached / "build").exists() and not (detached / ".git").exists(), "not detached")
        require({p.relative_to(detached).as_posix() for p in detached.rglob("*") if p.is_file()}
                == {"bin/cathode", "bin/capture", "LICENSE", "README.txt", "MANIFEST.json"},
                "unexpected extracted files")
        for name in ("cathode", "capture"):
            require(stat.S_IMODE((detached / "bin" / name).stat().st_mode) == 0o755, "lost execute mode")
        cathode = detached / "bin/cathode"
        capture = detached / "bin/capture"
        usage = run(cathode, "--help", cwd=work)
        require("Terrain" in usage or "terrain:" in usage, "native help not available")
        print(run(sys.executable, ROOT / "test/test_terrain_terminal.py", cathode, cwd=work), end="")
        still, animation = work / "terrain.png", work / "terrain.gif"
        run(capture, "terrain", "3", still, "80", "60", cwd=work)
        run(capture, "--gif", "terrain", "3", animation, "80", "60", cwd=work)
        png(still, 80, 60)
        gif(animation, 80, 60, 3)

        # Verify the archive against an independent digest and member data.
        with tarfile.open(output, "r:gz") as archive:
            info = json.load(archive.extractfile("MANIFEST.json"))
            require(info["source_commit"] == commit, "incorrect source attribution")
            for name, record in info["files"].items():
                payload = archive.extractfile(name).read()
                require(hashlib.sha256(payload).hexdigest() == record["sha256"], "member digest mismatch")
        mismatch = subprocess.run([sys.executable, str(PACKAGER), "verify", str(output),
                                   "--commit", "0" * 40], cwd=work, capture_output=True)
        require(mismatch.returncode != 0 and b"unexpected manifest source revision" in mismatch.stderr,
                "incorrect revision accepted")
        # Alter a member while retaining original manifest. Construct a new
        # tar in memory with identical metadata; verifier must reject bytes.
        damaged = work / "damaged.tar.gz"
        with tarfile.open(output, "r:gz") as orig, tarfile.open(damaged, "w:gz") as bad:
            import io
            for entry in orig:
                payload = orig.extractfile(entry).read()
                if entry.name == "LICENSE":
                    payload = bytes([payload[0] ^ 1]) + payload[1:]
                bad.addfile(entry, io.BytesIO(payload))
        corrupt = subprocess.run([sys.executable, str(PACKAGER), "verify", str(damaged)],
                                  cwd=work, capture_output=True)
        require(corrupt.returncode != 0 and b"manifest file bytes do not match" in corrupt.stderr,
                "tampered bytes accepted")
    print("Detached arm64 preview: native PTY, PNG scanlines/CRC, three GIF frames, digest controls passed")


if __name__ == "__main__":
    main(sys.argv[1])
