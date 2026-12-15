#!/usr/bin/env python3
"""Host tests for network PCM ingress; no ESP-IDF required."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp) / "network_pcm_test"
    subprocess.run(
        [os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
         "-Werror", "-I", str(ROOT / "main"), "-I", str(ROOT / "main/audio"),
         str(ROOT / "main/audio/network_pcm.c"),
         str(ROOT / "tests/network_pcm/test.c"), "-o", str(binary)],
        check=True,
    )
    subprocess.run([str(binary)], check=True)
