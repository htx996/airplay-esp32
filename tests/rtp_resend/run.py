#!/usr/bin/env python3
"""Build and run the realtime RTP resend tracker tests on the host."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

with tempfile.TemporaryDirectory(prefix="rtp-resend-tests-") as temporary:
    output = Path(temporary) / "test"
    command = shlex.split(os.environ.get("CC", "cc")) + [
        "-std=gnu11",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-g",
        "-O1",
        "-fsanitize=address,undefined",
        "-fno-omit-frame-pointer",
        "-I",
        str(ROOT / "main/audio"),
        str(HERE / "test.c"),
        str(ROOT / "main/audio/rtp_resend.c"),
        "-o",
        str(output),
    ]
    subprocess.run(command, check=True)
    subprocess.run([str(output)], check=True)
