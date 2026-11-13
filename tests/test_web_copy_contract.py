import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class WebCopyContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.page = (ROOT / "data/www/index.html").read_text(encoding="utf-8")
        cls.eq_page = (ROOT / "data/www/eq.html").read_text(encoding="utf-8")
        cls.web_server = (ROOT / "main/network/web_server.c").read_text(
            encoding="utf-8"
        )

    def css_block(self, selector: str) -> str:
        start = self.page.index(selector + "{")
        depth = 0
        for index in range(start, len(self.page)):
            if self.page[index] == "{":
                depth += 1
            elif self.page[index] == "}":
                depth -= 1
                if depth == 0:
                    return self.page[start:index + 1]
        self.fail(f"CSS block not closed: {selector}")

    def test_redundant_card_descriptions_stay_removed(self) -> None:
        removed_copy = (
            "扫描附近网络或手动输入 SSID，然后写入 NVS 并重启。",
            "设置 AirPlay 广播名称，用于网络发现与蓝牙配对。",
            "运行时 GPIO 覆盖值会存入 NVS，并在重启后生效。",
            "实时网络、固件和内存诊断信息，便于快速上电检查。",
            "15 段实时均衡调节，普通 I2S 输出使用软件 EQ，TAS58XX 板型继续使用硬件 EQ。",
        )
        for copy in removed_copy:
            with self.subTest(copy=copy):
                self.assertNotIn(copy, self.page)

    def test_current_labels_and_diagnostics_copy_are_preserved(self) -> None:
        self.assertIn('<label for="wifi-ssid">Wi-Fi名称</label>', self.page)
        self.assertNotIn("网络名称 / SSID", self.page)
        self.assertIn("<h2>系统诊断</h2>", self.page)
        self.assertIn("<strong>日志记录</strong>", self.page)
        self.assertIn("打开日志查看器", self.page)
        self.assertNotIn(
            "通过 WebSocket 查看 ESP 日志输出，检查启动、Wi‑Fi 与音频事件。",
            self.page,
        )

    def test_device_save_and_led_auto_save_keep_the_compact_layout(self) -> None:
        self.assertIn('class="device-name-row"', self.page)
        self.assertEqual(self.page.count('onclick="saveName()">保存</button>'), 1)
        self.assertNotIn('onclick="saveBrightness()"', self.page)
        self.assertNotIn("function saveBrightness()", self.page)
        self.assertIn(
            "grid-template-columns:minmax(160px,1fr) 52px",
            self.page,
        )
        self.assertNotIn("52px 76px", self.page)
        self.assertNotIn(".brightness-row .btn{", self.page)

    def test_wifi_speedtest_backend_and_page_stay_removed(self) -> None:
        self.assertNotIn("/speedtest", self.web_server)
        self.assertNotIn("speedtest_", self.web_server)
        self.assertFalse((ROOT / "data/www/speedtest.html").exists())

    def test_portal_uses_lightweight_rounded_section_frames(self) -> None:
        expected_tokens = (
            "--bg:#090f1a",
            "background:var(--bg)",
            "background:transparent",
            "--section-radius:14px",
            "border:1px solid var(--line)",
            "border-radius:var(--section-radius)",
            ".layout{\n  display:block",
        )
        for token in expected_tokens:
            with self.subTest(token=token):
                self.assertIn(token, self.page)

        forbidden_tokens = (
            "backdrop-filter:",
            "filter:blur(",
            "radial-gradient(",
            "--glass-",
            "--panel-depth-",
            "clip-path:",
            "body::before",
            "body::after",
        )
        for token in forbidden_tokens:
            with self.subTest(token=token):
                self.assertNotIn(token, self.page)
                self.assertNotIn(token, self.eq_page)

        self.assertIn(
            ".card{background:transparent;border-radius:14px",
            self.eq_page,
        )
        self.assertIn("border:1px solid #30415d", self.eq_page)
        self.assertIn("body{font-family:-apple-system,system-ui,sans-serif;background:#101827", self.eq_page)
        self.assertIn(".eq-scroll{display:flex;max-width:100%;overflow-x:auto", self.eq_page)
        self.assertEqual(self.eq_page.count("class='eq-scroll'"), 3)
        self.assertLess(len(self.page.encode("utf-8")), 82000)

    def test_large_surfaces_have_no_glow_or_motion_effects(self) -> None:
        for selector in (".hero", ".card"):
            with self.subTest(selector=selector):
                block = self.css_block(selector)
                self.assertNotIn("box-shadow", block)
                self.assertNotIn("filter:", block)
                self.assertNotIn("transition:", block)

        self.assertNotIn(".hero:hover", self.page)
        self.assertNotIn(".card:hover", self.page)
        self.assertNotIn("z-index:10", self.page)
        self.assertIn("@media (prefers-reduced-motion:reduce)", self.page)
        self.assertIn(":focus-visible", self.page)
        self.assertIn(":not(:disabled):active", self.page)

    def test_portal_has_no_decorative_horizontal_divider_lines(self) -> None:
        self.assertNotIn("border-top:1px solid var(--line)", self.page)
        self.assertNotIn("border-bottom:1px solid var(--line)", self.page)

    def test_led_brightness_range_keeps_lightweight_native_feedback(self) -> None:
        self.assertIn("input[type=range]:focus-visible", self.page)
        self.assertNotIn(".brightness-slider:not(:disabled):hover", self.page)
        self.assertNotIn("--range-hover-scale", self.page)
        self.assertNotIn("--range-thumb-hover-scale", self.page)
        self.assertNotIn("--range-thumb-active-scale", self.page)

        for selector in (
            ".brightness-slider::-webkit-slider-thumb",
            ".brightness-slider::-moz-range-thumb",
        ):
            with self.subTest(selector=selector):
                block = self.css_block(selector)
                self.assertIn("background:var(--brightness-accent)", block)
                self.assertNotIn("box-shadow", block)
                self.assertNotIn("filter:", block)

    def test_led_brightness_range_uses_custom_safari_track(self) -> None:
        slider = self.css_block(".brightness-slider")
        expected_slider_tokens = (
            "-webkit-appearance:none",
            "appearance:none",
            "height:24px",
            "background:transparent",
            "cursor:pointer",
        )
        for token in expected_slider_tokens:
            with self.subTest(token=token):
                self.assertIn(token, slider)

        expected_track_tokens = (
            "height:6px",
            "border-radius:999px",
            "var(--brightness-track-end) var(--brightness-progress)",
            "transparent var(--brightness-progress)",
        )
        for selector in (
            ".brightness-slider::-webkit-slider-runnable-track",
            ".brightness-slider::-moz-range-track",
        ):
            with self.subTest(selector=selector):
                block = self.css_block(selector)
                for token in expected_track_tokens:
                    self.assertIn(token, block)

        self.assertNotIn(
            ".brightness-slider::-webkit-slider-runnable-track,\n.brightness-slider::-moz-range-track",
            self.page,
        )

    def test_range_focus_uses_a_simple_accessible_outline(self) -> None:
        range_focus_plain = self.css_block("input[type=range]:focus")
        self.assertIn("outline:none", range_focus_plain)
        self.assertIn("box-shadow:none", range_focus_plain)
        self.assertIn("border-color:transparent", range_focus_plain)

        range_focus = self.css_block("input[type=range]:focus-visible")
        self.assertIn("outline:2px solid var(--system-blue)", range_focus)
        self.assertIn("outline-offset:2px", range_focus)
        self.assertNotIn("box-shadow", range_focus)

    def test_eq_range_uses_lightweight_native_vertical_controls(self) -> None:
        expected_tokens = (
            "writing-mode:vertical-lr",
            "direction:rtl",
            "-webkit-appearance:none",
            "appearance:none",
            "background:linear-gradient(to top,var(--accent),var(--accent-2))",
            "width:18px",
            "height:18px",
            "border:2px solid rgba(255,255,255,0.82)",
            ".eq-band input[type=range]::-webkit-slider-runnable-track",
            ".eq-band input[type=range]::-moz-range-track",
            ".eq-band input[type=range]::-webkit-slider-thumb",
            ".eq-band input[type=range]::-moz-range-thumb",
            "slider.addEventListener('input'",
            "value.textContent = formatEQGain(eqGains[i])",
            "return (value > 0 ? '+' : '') + value",
        )
        for token in expected_tokens:
            with self.subTest(token=token):
                self.assertIn(token, self.page)

        for selector in (
            ".eq-band input[type=range]::-webkit-slider-thumb",
            ".eq-band input[type=range]::-moz-range-thumb",
        ):
            with self.subTest(selector=selector):
                block = self.css_block(selector)
                self.assertNotIn("box-shadow", block)
                self.assertNotIn("filter:", block)

        self.assertNotIn("transform:rotate(-90deg)", self.page)
        self.assertNotIn(".eq-band:has(", self.page)
        self.assertNotIn("--eq-range-hover-scale", self.page)
        self.assertNotIn("--eq-thumb-hover-scale", self.page)

    def test_portal_stays_offline_and_layout_contract_stays_intact(self) -> None:
        self.assertNotIn("<link ", self.page)
        self.assertNotIn("url(http", self.page)
        self.assertIn(
            "grid-template-columns:minmax(0,1.22fr) minmax(320px,.9fr)",
            self.page,
        )
        self.assertIn("grid-template-columns:repeat(2,minmax(0,1fr))", self.page)
        self.assertIn(".eq-panel{overflow:hidden}", self.page)
        self.assertIn(".eq-editor{padding:12px;overflow-x:auto}", self.page)


if __name__ == "__main__":
    unittest.main()
