#!/usr/bin/env python3
"""Check real AirPlay /info plists with an independent Unicode decoder.

Requires Python 3 and a C compiler; no ESP-IDF installation or hardware needed.
Run from any directory with: python3 tests/bplist/run.py
"""

import os
from pathlib import Path
import plistlib
import shlex
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

VALID_NAMES = (
    "", "AirPlay ESP32", "A" * 64, "Café", "客厅音箱", "Привет",
    "Room 🎵", "🎵" * 16, "音" * 16,
    "\u007f\u0080\u07ff\u0800\ud7ff\ue000\uffff\U00010000\U0010ffff",
)
INVALID_NAMES = (
    "80", "bf", "c0af", "c1bf", "c2", "c241", "c2ff",
    "e0", "e0a0", "e080af", "e1a041", "eda080", "edbfbf",
    "f0", "f090", "f09080", "f08080af", "f1908041", "f4908080",
    "f5808080", "f888808080", "fe", "ff",
)

with tempfile.TemporaryDirectory(prefix="bplist-tests-") as temporary:
    build = Path(temporary)
    # The unrelated SETUP builder calls this stream-mode classifier. The
    # /info builder itself has no platform dependencies and is compiled intact.
    (build / "audio_stream.h").write_text(
        "#include <stdbool.h>\n"
        "typedef int audio_stream_type_t;\n"
        "static inline bool audio_stream_uses_buffer(audio_stream_type_t type) {\n"
        "  return type == 103;\n"
        "}\n"
    )
    command = shlex.split(os.environ.get("CC", "cc")) + [
        "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-g", "-O1",
        "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        "-I", str(build), "-I", str(ROOT / "main/plist"),
        "-I", str(ROOT / "main/network"),
        str(HERE / "test.c"), str(ROOT / "main/plist/bplist_builder.c"),
        "-o", str(build / "test"),
    ]
    print("Binary plist Unicode and capacity tests", flush=True)
    subprocess.run(command, check=True)
    for name in VALID_NAMES:
        result = subprocess.run(
            [str(build / "test"), name.encode("utf-8").hex()],
            check=True, stdout=subprocess.PIPE,
        )
        decoded = plistlib.loads(result.stdout)
        assert decoded["name"] == name, (name, decoded["name"])
        assert decoded["deviceid"] == "12:34:56:78:9A:BC"
        assert decoded["model"] == "AudioAccessory1,1", decoded["model"]
    for encoded in INVALID_NAMES:
        result = subprocess.run(
            [str(build / "test"), encoded], capture_output=True,
        )
        assert result.returncode == 2 and not result.stdout, (
            encoded, result.returncode, result.stderr.decode(errors="replace")
        )
    for model in (
        "AirPlaySpeaker1,1", "AirPort10,115", "AudioAccessory5,1",
        "AudioAccessory1,1", "AudioAccessory6,1", "AppleTV6,2",
    ):
        result = subprocess.run(
            [str(build / "test"), "416972506c6179", model],
            check=True, stdout=subprocess.PIPE,
        )
        assert plistlib.loads(result.stdout)["model"] == model
    print(
        f"PASS: {len(VALID_NAMES)} Unicode round-trips with every output capacity; "
        f"{len(INVALID_NAMES)} malformed UTF-8 sequences rejected; "
        "6 selectable model identifiers"
    )
    homekit_command = [
        str(HERE / "homekit.c") if arg == str(HERE / "test.c") else
        str(build / "homekit") if arg == str(build / "test") else arg
        for arg in command
    ]
    homekit_command.insert(-2, str(ROOT / "main/plist/bplist_parser.c"))
    subprocess.run(homekit_command, check=True)
    homekit = subprocess.run([str(build / "homekit")], check=True,
                             stdout=subprocess.PIPE)
    config = plistlib.loads(homekit.stdout)
    assert config["Identifier"] == "12345678-1234-5678-9ABC-123456789ABC"
    assert config["Device_Name"] == "客厅🎵音箱"
    assert config["Enable_HK_Access_Control"] is True
    assert config["Access_Control_Level"] == 0
    assert config["PublicKey"] == bytes([1, 2, 3] + [0] * 29)
    nested_remote = plistlib.dumps(
        {"session": {"isRemoteControlOnly": True}}, fmt=plistlib.FMT_BINARY
    )
    subprocess.run([str(build / "homekit"), "remote"], input=nested_remote,
                   check=True, stdout=subprocess.PIPE)
    for start, value in (
        (-24, (2**64 - 1).to_bytes(8, "big")),  # object count overflow
        (-16, (2**64 - 1).to_bytes(8, "big")),  # invalid top object
        (-8, (len(nested_remote) - 1).to_bytes(8, "big")),
    ):
        malformed = bytearray(nested_remote)
        malformed[start:start + 8] = value
        result = subprocess.run([str(build / "homekit"), "remote"],
                                input=malformed, capture_output=True)
        assert result.returncode == 1, result.stderr.decode(errors="replace")
    print("PASS: HomeKit configure plist and boolean parser")
