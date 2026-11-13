import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class OTACopyContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.page = (ROOT / "data/www/index.html").read_text(encoding="utf-8")

    def test_split_ui_keeps_both_ota_images_and_combined_flow(self) -> None:
        for element_id in (
            "fw-file",
            "ota-btn",
            "storage-file",
            "storage-btn",
            "both-btn",
            "ota-bar",
            "storage-bar",
        ):
            with self.subTest(element_id=element_id):
                self.assertEqual(self.page.count(f"id='{element_id}'"), 1)

        self.assertIn("function uploadBinary(file,url,barId,msgId,restarts)", self.page)
        self.assertIn("function startStorageUpdate()", self.page)
        self.assertIn("async function startBothUpdates()", self.page)
        self.assertIn("'/api/storage/update?reboot=0'", self.page)
        self.assertIn("'/api/ota/update'", self.page)

    def test_ota_help_distinguishes_application_and_web_images(self) -> None:
        self.assertIn("firmware.bin", self.page)
        self.assertIn("spiffs.bin", self.page)
        self.assertIn("最后只重启一次", self.page)
        self.assertNotIn("上传 `firmware.bin`", self.page)


if __name__ == "__main__":
    unittest.main()
