import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class OTACopyContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.page = (ROOT / "data/www/index.html").read_text(encoding="utf-8")

    def test_redundant_ota_help_copy_stays_removed(self) -> None:
        removed_copy = (
            "上传 `firmware.bin`，只更新程序本体与后端逻辑，不覆盖网页资源分区。",
            "上传当前板型的 `spiffs.bin`，只更新 AP 门户与静态资源，不覆盖应用固件。",
            "请选择 `.bin` 固件镜像后再开始 OTA 升级。",
            "请选择当前板型的 `spiffs.bin` 存储镜像，文件大小必须与 storage 分区一致。",
            "点击选择 `.bin` 固件",
            "点击选择 `spiffs.bin` 资源包",
        )
        for copy in removed_copy:
            with self.subTest(copy=copy):
                self.assertNotIn(copy, self.page)

        self.assertIn(
            '<span class="picker-box-value" id="fw-picker-value"></span>',
            self.page,
        )
        self.assertIn(
            '<span class="picker-box-value" id="storage-picker-value"></span>',
            self.page,
        )

    def test_dual_ota_controls_and_compact_layout_remain_present(self) -> None:
        for element_id in (
            "fw-file",
            "fw-picker-btn",
            "ota-btn",
            "storage-file",
            "storage-picker-btn",
            "storage-btn",
        ):
            with self.subTest(element_id=element_id):
                self.assertEqual(self.page.count(f'id="{element_id}"'), 1)

        self.assertEqual(self.page.count('class="ota-pane"'), 2)
        self.assertIn("grid-template-columns:repeat(2,minmax(0,1fr))", self.page)
        self.assertIn(".ota-pane > .btn-row{", self.page)
        self.assertIn(".ota-grid{grid-template-columns:1fr}", self.page)


if __name__ == "__main__":
    unittest.main()
