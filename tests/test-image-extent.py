#!/usr/bin/env python3
"""Image verification must cover exactly the requested sectors."""
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile

reader = Path(__file__).resolve().parents[1] / "build/tools/image_extent.py"
prefix = b"P" * (3 * 512)
data = bytes(range(256)) * (2049 * 2)
zeros = bytes(len(data))


def run(action, sectors=2049, *, ok=True):
    result = subprocess.run([sys.executable, reader, action, image, "3", str(sectors)],
                            capture_output=True)
    assert (result.returncode == 0) == ok, (action, result.returncode, result.stderr)
    return result.stdout


with tempfile.TemporaryDirectory() as tmp:
    image = Path(tmp) / "test.img"
    image.write_bytes(prefix + data + b"extra")
    assert run("copy") == data
    assert run("sha256").strip() == hashlib.sha256(data).hexdigest().encode()
    image.write_bytes(prefix + zeros + b"extra")
    run("zero")
    image.write_bytes(prefix + zeros[:-1] + b"x")
    run("zero", ok=False)
    image.write_bytes(prefix + zeros[:-1])
    for operation in ("copy", "sha256", "zero"):
        run(operation, ok=False)
        run(operation, 0, ok=False)
        run(operation, -1, ok=False)
print("image extent tests passed")
