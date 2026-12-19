#!/usr/bin/env python3
"""Exercise the real receiver clock selection/read functions with a simulated DAC.

The ESP-IDF transport and engine are hardware boundaries; the RTP/network
conversion is the production audio_clock_map.c. Run: python3 tests/clock_loss/run.py
"""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SOURCE = (ROOT / "main/audio/audio_receiver.c").read_text()
NAMES = (
    "engine_v2_active",
    "audio_receiver_network_offset_ns",
    "audio_receiver_arm_engine_v2_anchor",
    "audio_receiver_read",
)

def function(name):
    start = re.search(r"(?m)^(?:static\s+)?(?:inline\s+)?\w+\s+" + name + r"\([^;]*?\)\s*\{", SOURCE)
    if not start:
        raise RuntimeError("Missing receiver function: " + name)
    depth = 1
    i = start.end()
    while depth:
        depth += (SOURCE[i] == "{") - (SOURCE[i] == "}")
        i += 1
    return SOURCE[start.start():i]

with tempfile.TemporaryDirectory(prefix="receiver-clock-loss-") as tmp:
    build = Path(tmp)
    (build / "receiver_functions.h").write_text("\n\n".join(map(function, NAMES)))
    subprocess.run(
        shlex.split(os.environ.get("CC", "cc")) + [
            "-std=c11", "-Wall", "-Wextra", "-Werror", "-g",
            "-fsanitize=undefined", "-fno-sanitize-recover=all",
            "-I", str(build), "-I", str(ROOT / "main/audio"),
            str(HERE / "test.c"), str(ROOT / "main/audio/audio_clock_map.c"),
            "-o", str(build / "test"),
        ], check=True,
    )
    subprocess.run([str(build / "test")], check=True)
