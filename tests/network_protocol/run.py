#!/usr/bin/env python3
"""Host regression tests for WAV and SSDP protocol primitives."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp) / "network_protocol_test"
    subprocess.run([
        os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
        "-Werror", "-I", str(ROOT / "main/audio"), "-I", str(ROOT / "main/network"),
        str(ROOT / "main/audio/network_decode.c"),
        str(ROOT / "main/audio/network_wav.c"), str(ROOT / "main/network/dlna_ssdp.c"),
        str(ROOT / "main/network/dlna_event_protocol.c"),
        str(ROOT / "tests/network_protocol/test.c"), "-o", str(binary)
    ], check=True)
    subprocess.run([str(binary)], check=True)
