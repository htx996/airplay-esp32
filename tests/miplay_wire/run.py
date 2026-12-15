#!/usr/bin/env python3
from pathlib import Path
import os
import subprocess
import tempfile
root = Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "miplay_wire"
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
        "-Werror", "-I", str(root / "main/miplay"),
        str(root / "main/miplay/miplay_wire.c"), str(root / "tests/miplay_wire/test.c"),
        "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
