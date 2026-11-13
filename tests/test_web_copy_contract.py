import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class WebCopyContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.page = (ROOT / "data/www/index.html").read_text(encoding="utf-8")
        cls.network = (ROOT / "data/www/network.html").read_text(encoding="utf-8")
        cls.css = (ROOT / "data/www/app.css").read_text(encoding="utf-8")
        cls.shell = (ROOT / "data/www/shell.js").read_text(encoding="utf-8")

    def test_portal_uses_lightweight_split_pages(self) -> None:
        self.assertIn("<link rel='stylesheet' href='/app.css'>", self.page)
        self.assertIn("<script src='/shell.js'></script>", self.page)
        self.assertTrue((ROOT / "data/www/bq.html").is_file())
        self.assertFalse((ROOT / "data/www/eq.html").exists())
        self.assertLess(len(self.page.encode("utf-8")), 40000)
        self.assertLess(len(self.css.encode("utf-8")), 10000)

    def test_cards_are_solid_rounded_and_have_no_glass_filters(self) -> None:
        self.assertIn("background:#0b1220", self.css)
        self.assertIn(".card{background:#111a2b;border-radius:18px", self.css)
        self.assertIn("border:1px solid #263550", self.css)
        for text in (self.page, self.network, self.css, self.shell):
            self.assertNotIn("backdrop-filter", text)
            self.assertNotIn("filter:blur(", text)
            self.assertNotIn("--glass-", text)

    def test_custom_controls_are_visible_in_the_new_layout(self) -> None:
        for token in (
            "音频元数据",
            "固件与网页资源",
            "安装两项并重启一次",
            "GPIO 配置",
            "LED 亮度已自动保存",
        ):
            with self.subTest(token=token):
                self.assertIn(token, self.page)
        self.assertIn("记录：读取中", self.shell)

    def test_removed_decorative_dividers_do_not_return(self) -> None:
        self.assertNotIn(".ota-storage{padding-top:16px;margin-top:16px;border-top", self.css)
        self.assertNotIn(".control-row{display:flex;align-items:center;justify-content:space-between;gap:18px;padding-top:16px;margin-top:16px;border-top", self.css)

    def test_pages_remain_offline_and_mobile_responsive(self) -> None:
        for text in (self.page, self.network):
            self.assertNotIn("url(http", text)
            self.assertNotIn("https://", text)
        self.assertIn("@media (max-width:759px)", self.css)
        self.assertIn("grid-template-columns:1fr", self.css)


if __name__ == "__main__":
    unittest.main()
