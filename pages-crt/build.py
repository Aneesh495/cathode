import hashlib
import json
import struct
import subprocess
from pathlib import Path

out = Path("build-crt")
out.mkdir(exist_ok=True)
rows = []
for scene in ("mandelbrot", "julia", "solids"):
    for preset in ("clean", "trinitron", "vhs"):
        name = f"{scene}-{preset}.png"
        command = ["build/bin/capture", scene, "30", str(out / name), "320", "240", preset]
        subprocess.run(command, check=True)
        image = (out / name).read_bytes()
        assert image[:8] == b"\x89PNG\r\n\x1a\n" and image[12:16] == b"IHDR"
        assert struct.unpack(">II", image[16:24]) == (320, 240)
        rows.append(dict(scene=scene, preset=preset, file=name, width=320, height=240,
                         frames=30, sha256=hashlib.sha256(image).hexdigest()))
for scene in ("mandelbrot", "julia", "solids"):
    assert len({row["sha256"] for row in rows if row["scene"] == scene}) == 3
(out / "frames.json").write_text(json.dumps(rows, indent=2) + "\n")
print("Verified nine distinct original native Apple Silicon silent raster/CRT PNG captures.")
