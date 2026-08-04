import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class WebCopyContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.page = (ROOT / "data/www/index.html").read_text(encoding="utf-8")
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

    def test_prismatic_liquid_glass_tokens_are_preserved(self) -> None:
        expected_tokens = (
            "--motion-spring:cubic-bezier(.34,1.56,.64,1)",
            "--surface-pop-duration:.40s",
            "--control-pop-duration:.40s",
            "--lift-card:scale(1.02)",
            "--lift-control:scale(1.012)",
            "--panel-depth-light:rgba(255,255,255,0.72)",
            "--panel-depth-dark:rgba(8,18,42,0.84)",
            "z-index:10",
        )
        for token in expected_tokens:
            with self.subTest(token=token):
                self.assertIn(token, self.page)

        self.assertNotIn("backdrop-filter:", self.page)
        self.assertNotIn("filter:blur(", self.page)
        self.assertNotIn("translateY(-6px)", self.page)
        self.assertNotIn("background-attachment:fixed", self.page)
        self.assertNotIn("animation:pulse", self.page)
        self.assertNotIn(
            "transform var(--surface-pop-duration) var(--motion-spring),\n"
            "    box-shadow",
            self.page,
        )

    def test_large_cards_match_the_reference_spring_feedback(self) -> None:
        expected_tokens = (
            "transform var(--surface-pop-duration) var(--motion-spring)",
            "filter var(--surface-pop-duration) ease",
            "box-shadow var(--surface-pop-duration) ease",
            "filter:brightness(1.1)",
            "0 20px 40px rgba(0,0,0,0.40)",
            "filter:brightness(.98)",
            "0 20px 40px rgba(10,20,40,0.15)",
        )
        for token in expected_tokens:
            with self.subTest(token=token):
                self.assertIn(token, self.page)
        self.assertNotIn("@keyframes card-pop-out", self.page)
        self.assertNotIn("@keyframes card-shadow-pop", self.page)

    def test_glass_backdrop_layers_are_clipped_to_every_corner(self) -> None:
        self.assertIn(".hero{--glass-radius:28px}", self.page)
        self.assertIn(".card{--glass-radius:24px}", self.page)
        self.assertIn(
            "-webkit-clip-path:inset(0 round var(--glass-radius))",
            self.page,
        )
        self.assertIn("clip-path:inset(0 round var(--glass-radius))", self.page)
        self.assertIn("background-clip:padding-box", self.page)
        self.assertNotIn("will-change:transform", self.page)

    def test_liquid_glass_interactions_have_accessible_fallbacks(self) -> None:
        self.assertIn("@media (hover:hover) and (pointer:fine)", self.page)
        self.assertIn("@media (prefers-reduced-motion:reduce)", self.page)
        self.assertIn(":focus-visible", self.page)
        self.assertIn(":not(:disabled):active", self.page)

    def test_led_brightness_range_keeps_spring_motion(self) -> None:
        expected_tokens = (
            "--range-hover-scale:1.10",
            "--range-thumb-hover-scale:1.65",
            "--range-thumb-active-scale:1.85",
            "transform:scale(var(--range-hover-scale))",
            "transform:scale(var(--range-thumb-hover-scale))",
            "transform:scale(var(--range-thumb-active-scale))",
            "input[type=range]:focus-visible",
            ".brightness-slider:not(:disabled):hover::-webkit-slider-thumb{",
            ".brightness-slider:not(:disabled):hover::-moz-range-thumb{",
            ".brightness-slider:not(:disabled):active::-webkit-slider-thumb{",
            ".brightness-slider:not(:disabled):active::-moz-range-thumb{",
            ".brightness-slider:focus-visible::-webkit-slider-thumb{",
            ".brightness-slider:focus-visible::-moz-range-thumb{",
            "0 0 16px 5px rgba(50,197,255,0.46)",
            "0 0 20px 7px rgba(50,197,255,0.54)",
        )
        for token in expected_tokens:
            with self.subTest(token=token):
                self.assertIn(token, self.page)

        self.assertNotIn("slider.style.setProperty('--val'", self.page)
        self.assertNotIn(
            ".brightness-slider:not(:disabled):hover::-webkit-slider-thumb,\n  .brightness-slider:not(:disabled):hover::-moz-range-thumb",
            self.page,
        )
        for selector in (
            ".brightness-slider:not(:disabled):hover::-webkit-slider-thumb",
            ".brightness-slider:not(:disabled):hover::-moz-range-thumb",
            ".brightness-slider:not(:disabled):active::-webkit-slider-thumb",
            ".brightness-slider:not(:disabled):active::-moz-range-thumb",
        ):
            with self.subTest(selector=selector):
                block = self.css_block(selector)
                self.assertIn("rgba(50,197,255", block)
                self.assertNotIn("rgba(255,91,189", block)
                self.assertNotIn("#ff78c1", block)
                self.assertNotIn("#ff9bd2", block)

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

    def test_range_focus_uses_thumb_glow_without_rectangular_outline(self) -> None:
        range_focus_plain = self.css_block("input[type=range]:focus")
        self.assertIn("outline:none", range_focus_plain)
        self.assertIn("box-shadow:none", range_focus_plain)
        self.assertIn("border-color:transparent", range_focus_plain)
        self.assertIn("transform:scale(1)", range_focus_plain)

        range_focus = self.css_block("input[type=range]:focus-visible")
        self.assertIn("outline:none", range_focus)
        self.assertIn("outline-offset:0", range_focus)
        self.assertIn("box-shadow:none", range_focus)
        self.assertNotIn("outline:3px", range_focus)
        self.assertNotIn("outline-offset:4px", range_focus)

        expected_tokens = (
            ".brightness-slider:focus-visible::-webkit-slider-thumb{",
            ".brightness-slider:focus-visible::-moz-range-thumb{",
            ".eq-band input[type=range]:focus-visible::-webkit-slider-thumb{",
            ".eq-band input[type=range]:focus-visible::-moz-range-thumb{",
        )
        for token in expected_tokens:
            with self.subTest(token=token):
                self.assertIn(token, self.page)

    def test_eq_range_uses_native_vertical_neon_contract(self) -> None:
        expected_tokens = (
            "writing-mode:vertical-lr",
            "direction:rtl",
            "-webkit-appearance:none",
            "appearance:none",
            "background:linear-gradient(to top,var(--accent),var(--accent-2))",
            "width:18px",
            "height:18px",
            "border:2px solid rgba(255,255,255,0.82)",
            "box-shadow:0 0 14px rgba(255,91,189,0.52)",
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

        self.assertNotIn("transform:rotate(-90deg)", self.page)

    def test_eq_range_and_thumb_pop_independently(self) -> None:
        expected_tokens = (
            "--eq-range-hover-scale:1.08",
            "--eq-range-active-scale:1.10",
            "--eq-thumb-hover-scale:1.45",
            "--eq-thumb-active-scale:1.58",
            "transform:scale(var(--eq-range-hover-scale))",
            "transform:scale(var(--eq-range-active-scale))",
            "transform:scale(var(--eq-thumb-hover-scale))",
            "transform:scale(var(--eq-thumb-active-scale))",
            "transition:transform .42s var(--motion-spring)",
            "transition:transform .34s var(--motion-spring)",
            ".eq-band:has(input[type=range]:hover)",
            ".eq-band input[type=range]:not(:disabled):hover::-webkit-slider-thumb{",
            ".eq-band input[type=range]:not(:disabled):hover::-moz-range-thumb{",
            "0 0 16px 5px rgba(255,91,189,0.46)",
            "0 0 20px 7px rgba(255,91,189,0.54)",
        )
        for token in expected_tokens:
            with self.subTest(token=token):
                self.assertIn(token, self.page)

        self.assertNotIn("--eq-pop-scale", self.page)
        self.assertNotIn("--eq-drag-scale", self.page)
        self.assertNotRegex(
            self.page,
            r"\.eq-band\{[^}]*transform:",
        )
        self.assertNotRegex(
            self.page,
            r"\.eq-band input\[type=range\]::-(?:webkit-slider-runnable-track|moz-range-track)\{[^}]*box-shadow:",
        )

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
