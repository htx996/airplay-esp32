#!/usr/bin/env python3
"""Stage SPIFFS data and add deterministic gzip copies of web pages."""

from __future__ import annotations

import argparse
import gzip
import shutil
from pathlib import Path


COMPRESSED_PAGES = (
    Path("www/index.html"),
    Path("www/eq.html"),
    Path("www/logs.html"),
)


def prepare_web_assets(source: Path, destination: Path) -> None:
    source = source.resolve()
    destination = destination.resolve()
    if source == destination:
        raise ValueError("web asset destination must differ from the source")

    temporary = destination.with_name(f"{destination.name}.tmp")
    shutil.rmtree(temporary, ignore_errors=True)
    temporary.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(source, temporary)

    for relative_path in COMPRESSED_PAGES:
        input_path = temporary / relative_path
        output_path = temporary / f"{relative_path}.gz"
        output_path.write_bytes(
            gzip.compress(input_path.read_bytes(), compresslevel=9, mtime=0)
        )

    shutil.rmtree(destination, ignore_errors=True)
    temporary.replace(destination)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    prepare_web_assets(args.source, args.destination)


if __name__ == "__main__":
    main()
