import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class WifiReconnectContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.source = (ROOT / "main/network/wifi.c").read_text(encoding="utf-8")
        cls.cmake = (ROOT / "main/CMakeLists.txt").read_text(encoding="utf-8")

    def test_policy_is_compiled_and_drives_retry_decisions(self) -> None:
        self.assertIn('"network/wifi_reconnect_policy.c"', self.cmake)
        self.assertIn('#include "wifi_reconnect_policy.h"', self.source)
        self.assertIn("wifi_reconnect_delay_ms", self.source)
        self.assertIn("wifi_reconnect_should_enable_fallback", self.source)
        self.assertIn("wifi_reconnect_should_refresh_bssid", self.source)

    def test_connect_worker_is_single_flight(self) -> None:
        self.assertIn("s_connect_worker_running", self.source)
        self.assertIn("s_wifi_state_lock", self.source)
        self.assertIn("s_wifi_generation", self.source)
        self.assertIn("s_connect_worker_generation", self.source)
        self.assertIn("connect_worker_is_current", self.source)
        self.assertRegex(
            self.source,
            r"if\s*\(s_connect_worker_running\)\s*\{[^}]*schedule_retry",
        )
        self.assertIn("s_connect_worker_running = false", self.source)

    def test_every_synchronous_connect_error_keeps_retrying(self) -> None:
        self.assertNotIn(
            "err != ESP_OK && err != ESP_ERR_WIFI_CONN", self.source
        )
        self.assertRegex(
            self.source,
            r"if\s*\(err\s*!=\s*ESP_OK\)\s*\{[^}]*schedule_retry",
        )
        self.assertIn("WIFI_CONNECT_WATCHDOG_MS", self.source)

    def test_fallback_and_manual_ap_ownership_are_separate(self) -> None:
        self.assertIn("s_fallback_ap_active", self.source)
        self.assertIn("s_manual_ap_active", self.source)
        self.assertRegex(
            self.source,
            r"s_fallback_ap_active\s*&&\s*!s_manual_ap_active",
        )
        self.assertRegex(
            self.source,
            r"wifi_enable_ap_mode\(void\)[\s\S]*?s_manual_ap_active\s*=\s*true",
        )

    def test_background_and_portal_scans_are_serialized(self) -> None:
        self.assertIn("s_scan_mutex", self.source)
        self.assertIn("wifi_connect_serialized", self.source)
        serialized_connect = re.search(
            r"static esp_err_t wifi_connect_serialized\(uint32_t generation\)"
            r"\s*\{([\s\S]*?)\n\}",
            self.source,
        )
        self.assertIsNotNone(serialized_connect)
        self.assertIn("connect_worker_is_current(generation)", serialized_connect.group(1))
        self.assertIn("xSemaphoreTake(s_scan_mutex", serialized_connect.group(1))
        self.assertIn("esp_wifi_connect()", serialized_connect.group(1))
        self.assertIn("xSemaphoreGive(s_scan_mutex)", serialized_connect.group(1))
        self.assertGreaterEqual(
            len(re.findall(r"xSemaphoreTake\(s_scan_mutex", self.source)), 2
        )
        self.assertGreaterEqual(
            len(re.findall(r"xSemaphoreGive\(s_scan_mutex", self.source)), 2
        )

    def test_ap_ownership_changes_are_serialized_with_got_ip(self) -> None:
        self.assertIn("s_ap_state_mutex", self.source)
        ap_helper = re.search(
            r"static esp_err_t wifi_enable_ap_mode_internal\(bool manual\)\s*\{"
            r"([\s\S]*?)\n\}",
            self.source,
        )
        self.assertIsNotNone(ap_helper)
        self.assertIn("xSemaphoreTake(s_ap_state_mutex", ap_helper.group(1))
        self.assertIn("s_manual_ap_active = true", ap_helper.group(1))
        self.assertIn("s_fallback_ap_active = true", ap_helper.group(1))
        self.assertIn("xSemaphoreGive(s_ap_state_mutex)", ap_helper.group(1))
        self.assertIn("wifi_disable_fallback_ap_after_recovery", self.source)


if __name__ == "__main__":
    unittest.main()
