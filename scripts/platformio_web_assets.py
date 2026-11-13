"""PlatformIO pre-build hook for staged and compressed SPIFFS assets."""

from pathlib import Path
import sys

Import("env")

PROJECT_DIR = Path(env.subst("$PROJECT_DIR"))
SCRIPT_DIR = PROJECT_DIR / "scripts"
sys.path.insert(0, str(SCRIPT_DIR))

from prepare_web_assets import prepare_web_assets


prepare_web_assets(
    PROJECT_DIR / "data",
    Path(env.subst("$PROJECT_DATA_DIR")),
)
