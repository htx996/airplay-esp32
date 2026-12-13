import shutil
import subprocess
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

    def _extract_function(self, name: str) -> str:
        start = self.page.index(f"function {name}(")
        if self.page[max(0, start - 6) : start] == "async ":
            start -= 6
        brace = self.page.index("{", start)
        depth = 0
        for index in range(brace, len(self.page)):
            if self.page[index] == "{":
                depth += 1
            elif self.page[index] == "}":
                depth -= 1
                if depth == 0:
                    return self.page[start : index + 1]
        self.fail(f"unterminated JavaScript function: {name}")

    def test_portal_preserves_the_custom_single_page_layout(self) -> None:
        self.assertIn("<h1>AirPlay 配置中心</h1>", self.page)
        self.assertIn("<h2>Wi‑Fi 配网</h2>", self.page)
        self.assertIn("<h2>设备设置</h2>", self.page)
        self.assertIn("<h2>均衡器</h2>", self.page)
        self.assertTrue((ROOT / "data/www/bq.html").is_file())
        self.assertFalse((ROOT / "data/www/eq.html").exists())
        self.assertLess(len(self.page.encode("utf-8")), 100000)
        self.assertLess(len(self.css.encode("utf-8")), 10000)

    def test_cards_are_solid_rounded_and_have_no_glass_filters(self) -> None:
        self.assertIn("background:var(--bg)", self.page)
        self.assertIn("border-radius:var(--section-radius)", self.page)
        self.assertIn("border:1px solid var(--line)", self.page)
        for text in (self.page, self.network, self.css, self.shell):
            self.assertNotIn("backdrop-filter", text)
            self.assertNotIn("filter:blur(", text)
            self.assertNotIn("--glass-", text)

    def test_custom_controls_are_visible_in_the_new_layout(self) -> None:
        for token in (
            "音频元数据",
            "OTA 升级",
            "同时升级两个固件",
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
        self.assertIn("@media (max-width:640px)", self.page)
        self.assertIn(".top-grid{grid-template-columns:1fr}", self.page)

    def test_top_settings_layout_scales_without_a_tall_right_column(self) -> None:
        self.assertIn("grid-template-columns:minmax(0,1fr)", self.page)
        self.assertIn(".wifi-form-grid{", self.page)
        self.assertIn(".device-settings-grid{", self.page)
        self.assertIn("grid-template-columns:repeat(2,minmax(0,1fr))", self.page)
        self.assertIn('<div class="device-settings-grid">', self.page)
        self.assertIn(
            ".wifi-form-grid,.wifi-form-grid.show-connect-action,.device-settings-grid{grid-template-columns:1fr}",
            self.page,
        )
        for control_id in (
            "dev-name",
            "airplay-mode",
            "sendspin-enable",
            "audio-channel-mode",
            "led-brightness",
            "airplay-metadata-enabled",
        ):
            with self.subTest(control_id=control_id):
                self.assertIn(f'id="{control_id}"', self.page)

    def test_wifi_connect_action_is_hidden_until_credentials_change(self) -> None:
        self.assertIn('id="wifi-connect-btn" hidden', self.page)
        self.assertIn("function showWiFiConnectAction()", self.page)
        self.assertIn("showWiFiConnectAction();", self.page)
        self.assertIn(".wifi-form-grid.show-connect-action{", self.page)
        self.assertIn("passwordInput.value = '';", self.page)

    def test_persistent_save_actions_appear_only_after_edits(self) -> None:
        self.assertIn('id="device-name-save-btn" hidden', self.page)
        self.assertIn('id="gpio-save-btn" hidden', self.page)
        self.assertIn("[hidden]{display:none!important}", self.page)
        self.assertIn("max-width:640px", self.page)
        self.assertIn("function updateNameSaveAction()", self.page)
        self.assertIn("function updateGPIOSaveAction()", self.page)

    def test_dirty_state_predicates_execute_for_edit_and_revert(self) -> None:
        runtime = shutil.which("bun")
        if runtime is None:
            self.skipTest("bun is required for JavaScript predicate checks")

        source = "\n".join(
            self._extract_function(name)
            for name in (
                "isWiFiConnectActionDirty",
                "isDeviceNameActionDirty",
                "isGPIOValueDirty",
            )
        )
        probe = source + """
const checks = [
  isWiFiConnectActionDirty('Apple', 'Apple', '') === false,
  isWiFiConnectActionDirty('Other', 'Apple', '') === true,
  isWiFiConnectActionDirty('Apple', 'Apple', 'secret') === true,
  isDeviceNameActionDirty('哈曼卡顿', '哈曼卡顿') === false,
  isDeviceNameActionDirty('哈曼卡顿测试', '哈曼卡顿') === true,
  isGPIOValueDirty('GPIO8', 'GPIO8') === false,
  isGPIOValueDirty('GPIO9', 'GPIO8') === true,
];
if (checks.some((value) => !value)) process.exit(1);
"""
        subprocess.run(
            [runtime, "-e", probe],
            check=True,
            capture_output=True,
            text=True,
        )

    def test_wifi_success_establishes_a_clean_post_save_baseline(self) -> None:
        runtime = shutil.which("bun")
        if runtime is None:
            self.skipTest("bun is required for JavaScript save-flow checks")

        source = "\n".join(
            self._extract_function(name)
            for name in (
                "setWiFiConnectActionVisible",
                "isWiFiConnectActionDirty",
                "showWiFiConnectAction",
                "saveWiFi",
            )
        )
        probe = source + """
const elements = {
  'wifi-ssid': {value: 'Other', dataset: {loadedSsid: 'Apple'}},
  'wifi-pass': {value: 'secret'},
  'wifi-connect-btn': {hidden: false},
};
const grid = {classList: {active: true, toggle: function(_name, value) { this.active = value; }}};
globalThis.document = {
  getElementById: (id) => elements[id],
  querySelector: (selector) => selector === '.wifi-form-grid' ? grid : null,
};
globalThis.fetch = async () => ({json: async () => ({success: true})});
globalThis.msg = () => {};
await saveWiFi();
const clean = elements['wifi-ssid'].dataset.loadedSsid === 'Other' &&
  elements['wifi-pass'].value === '' &&
  elements['wifi-connect-btn'].hidden === true &&
  grid.classList.active === false;
if (!clean) process.exit(1);
"""
        subprocess.run(
            [runtime, "-e", probe],
            check=True,
            capture_output=True,
            text=True,
        )


if __name__ == "__main__":
    unittest.main()
