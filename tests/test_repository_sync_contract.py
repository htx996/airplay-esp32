import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class RepositorySyncContractTests(unittest.TestCase):
    def test_upstream_v0_3_0_workflow_layout_is_preserved(self) -> None:
        workflows = ROOT / ".github" / "workflows"

        for name in ("build.yml", "ci.yml", "release.yml"):
            with self.subTest(name=name):
                self.assertTrue((workflows / name).is_file())
        self.assertFalse((workflows / "ci-release.yml").exists())

    def test_custom_update_guide_targets_the_current_board_and_branch(self) -> None:
        guide = (ROOT / "CUSTOM_UPDATE_WORKFLOW.md").read_text(encoding="utf-8")

        self.assertIn("custom-portal-gpio-zh", guide)
        self.assertIn("pio run -e esp32s3", guide)
        self.assertIn("pio run -e esp32s3 -t buildfs", guide)
        self.assertNotIn("release-20260525", guide)
        self.assertNotIn("pio run -e squeezeamp -e esparagus-audio-brick", guide)

    def test_expected_custom_runtime_features_remain_wired(self) -> None:
        server = (ROOT / "main/network/web_server.c").read_text(encoding="utf-8")
        settings = (ROOT / "main/settings.h").read_text(encoding="utf-8")
        cmake = (ROOT / "main/CMakeLists.txt").read_text(encoding="utf-8")

        for endpoint in (
            "/api/gpio/config",
            "/api/storage/update",
            "/api/airplay/metadata",
            "/api/led/brightness",
            "/api/wifi/enable-ap",
            "/api/wifi/reset",
        ):
            with self.subTest(endpoint=endpoint):
                self.assertIn(endpoint, server)

        self.assertIn("SETTINGS_POWER_CYCLE_WIFI_RESET_THRESHOLD 5", settings)
        self.assertIn('"audio/audio_eq.c"', cmake)
        self.assertIn('"audio/audio_engine_v2.c"', cmake)
        self.assertFalse((ROOT / "main/audio/software_eq.c").exists())


if __name__ == "__main__":
    unittest.main()
