import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def read(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8")


class RuntimeControlContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.page = read("data/www/index.html")
        cls.shell = read("data/www/shell.js")
        cls.log_source = read("main/network/log_stream.c")
        cls.log_header = read("main/network/log_stream.h")
        cls.server = read("main/network/web_server.c")
        cls.settings = read("main/settings.c")
        cls.settings_header = read("main/settings.h")
        cls.audio_output = read("main/audio/audio_output.c")
        cls.audio_eq = read("main/audio/audio_eq.c")
        cls.led = read("main/led.c")
        cls.kconfig = read("main/Kconfig.projbuild")
        cls.s3_defaults = read("config/sdkconfig.defaults.esp32s3")
        cls.platformio = read("platformio.ini")

    def test_log_controls_and_api_are_present(self) -> None:
        for token in (
            "var captureBtn=el('button',null,'记录：读取中')",
            "function showCapture(enabled)",
            "function loadCapture()",
            "post('/api/logs',{enabled:!captureEnabled})",
            "loadCapture();",
        ):
            with self.subTest(token=token):
                self.assertIn(token, self.shell)

        self.assertIn('.uri = "/api/logs"', self.server)
        self.assertIn(".method = HTTP_GET", self.server)
        self.assertIn(".method = HTTP_POST", self.server)

    def test_log_capture_skips_web_formatting_while_disabled(self) -> None:
        self.assertIn("static volatile bool s_capture_enabled", self.log_source)
        self.assertIn("if (!s_capture_enabled)", self.log_source)
        self.assertIn("log_stream_set_enabled(bool enabled)", self.log_source)
        self.assertIn("log_stream_is_enabled(void)", self.log_source)
        self.assertIn("log_stream_set_enabled(bool enabled)", self.log_header)
        self.assertIn("log_stream_is_enabled(void)", self.log_header)

        uart = self.log_source.index("s_orig_vprintf(fmt, uart_args)")
        disabled = self.log_source.index("if (!s_capture_enabled)", uart)
        ring_format = self.log_source.index("vsnprintf(", disabled)
        self.assertLess(uart, disabled)
        self.assertLess(disabled, ring_format)

        setter = self.log_source.index("log_stream_set_enabled(bool enabled)")
        setter_body = self.log_source[setter:]
        self.assertIn("xSemaphoreTake(s_mutex", setter_body)
        self.assertIn("s_head = s_tail = 0;", setter_body)
        self.assertIn("s_capture_enabled ? BROADCAST_INTERVAL_MS : 1000", self.log_source)

    def test_log_capture_persists_user_choice_across_refresh_and_reboot(self) -> None:
        self.assertIn("NVS_KEY_WEB_LOG_ENABLED", self.settings)
        self.assertIn('"web_log_en"', self.settings)
        self.assertIn(
            "bool settings_web_log_enabled(void);", self.settings_header
        )
        self.assertIn(
            "esp_err_t settings_set_web_log_enabled(bool enabled);",
            self.settings_header,
        )
        self.assertIn(
            "nvs_get_u8(nvs, NVS_KEY_WEB_LOG_ENABLED", self.settings
        )
        self.assertIn(
            "nvs_set_u8(nvs, NVS_KEY_WEB_LOG_ENABLED", self.settings
        )
        self.assertIn(
            "s_capture_enabled = settings_web_log_enabled();", self.log_source
        )
        self.assertNotIn("log_stream_set_enabled(true)", self.log_source)

        handler_start = self.server.index("static esp_err_t web_log_post_handler")
        handler_end = self.server.index("static esp_err_t led_brightness_get_handler")
        handler = self.server[handler_start:handler_end]
        self.assertIn("settings_set_web_log_enabled(requested)", handler)

    def test_led_brightness_auto_save_is_serial_and_latest_wins(self) -> None:
        compact = "".join(self.page.split())
        for token in (
            "var ledBrightnessSaveTimer=0;",
            "var pendingLEDBrightness=null;",
            "var ledBrightnessSaveInProgress=false;",
            "function queueLEDBrightnessSave(value,immediate)",
            "setTimeout(savePendingLEDBrightness,300)",
            "async function savePendingLEDBrightness()",
            "if(ledBrightnessSaveInProgress||pendingLEDBrightness===null)",
            "pendingLEDBrightness=null;",
            "ledBrightnessSaveInProgress=true;",
            "ledBrightnessSaveInProgress=false;",
            "if(pendingLEDBrightness!==null)",
            "LED 亮度已自动保存",
        ):
            with self.subTest(token=token):
                self.assertIn("".join(token.split()), compact)

        self.assertIn(
            'oninput="queueLEDBrightnessSave(this.value, false)"', self.page
        )
        self.assertIn(
            'onchange="queueLEDBrightnessSave(this.value, true)"', self.page
        )

    def test_custom_runtime_controls_survive_restored_portal(self) -> None:
        for token in (
            'id="airplay-metadata-enabled"',
            "loadAirPlayMetadataConfig()",
            "fetch('/api/airplay/metadata'",
            'id="storage-file"',
            "'/api/storage/update?reboot=0'",
            "function startBothUpdates()",
            'id="gpio-card"',
            "function loadGPIOConfig()",
            "fetch('/api/gpio/config'",
        ):
            with self.subTest(token=token):
                self.assertIn(token, self.page)

    def test_led_default_and_runtime_update_are_preserved(self) -> None:
        self.assertIn("default 128", self.kconfig)
        self.assertIn("CONFIG_LED_STATUS_BRIGHTNESS=128", self.s3_defaults)
        self.assertIn("settings_get_led_brightness(&saved)", self.led)
        self.assertIn("settings_set_led_brightness(brightness)", self.led)
        self.assertIn("s_brightness = brightness;", self.led)
        self.assertIn("render_state(s_current_state);", self.led)

    def test_saved_i2s_gpio_configuration_drives_audio_output(self) -> None:
        self.assertIn("settings_get_gpio_config(&gpio_cfg)", self.audio_output)
        for field in (
            "i2s_sck",
            "i2s_bck",
            "i2s_ws",
            "i2s_do",
            "i2s_gnd",
            "i2s_vcc",
        ):
            with self.subTest(field=field):
                self.assertIn(f"gpio_cfg.{field}", self.audio_output)

    def test_runtime_update_paths_reject_unsafe_inputs_and_recover_services(self) -> None:
        self.assertIn("settings_gpio_i2s_config_valid", self.settings)
        self.assertIn("GPIO_IS_VALID_OUTPUT_GPIO", self.settings)
        self.assertIn("storage_image_has_valid_spiffs_magic", self.server)
        self.assertIn("Invalid SPIFFS image", self.server)
        self.assertIn("Storage image verification failed", self.server)

        ota_start = self.server.index("static esp_err_t ota_update_handler")
        ota_end = self.server.index("static esp_err_t storage_update_handler", ota_start)
        ota_handler = self.server[ota_start:ota_end]
        self.assertIn("rtsp_server_start()", ota_handler)

        self.assertIn("var uploadCompleted = false;", self.page)
        self.assertIn("request.upload.onload = function()", self.page)
        self.assertIn("uploadCompleted = true;", self.page)
        self.assertIn("uploadCompleted && options.allowDisconnectAfterUpload", self.page)

    def test_restored_graphic_eq_uses_v03_software_biquad_api(self) -> None:
        esp32s3_start = self.platformio.index("[env:esp32s3]")
        esp32s3_end = self.platformio.index("[env:esp32s3-uac]", esp32s3_start)
        esp32s3 = self.platformio[esp32s3_start:esp32s3_end]
        self.assertIn("config/sdkconfig.defaults.software-eq", esp32s3)

        self.assertNotIn("fetch('/api/eq'", self.page)
        self.assertIn("fetch('/api/bq'", self.page)
        self.assertIn("fetch('/api/bq/commit'", self.page)
        self.assertIn("ganged: true", self.page)
        self.assertIn("filters: buildGraphicEQFilters(gains)", self.page)
        self.assertIn("const eqFreqHz = [20,31.5,50,80,125,200,315,500,800,1250,2000,3150,5000,8000,16000]", self.page)

    def test_v021_graphic_eq_values_migrate_once_to_v03_engine(self) -> None:
        self.assertIn('NVS_KEY_LEGACY_EQ_GAINS "eq_gains"', self.settings)
        self.assertIn("settings_get_legacy_eq_gains", self.settings)
        self.assertIn("settings_get_legacy_eq_gains", self.settings_header)
        self.assertIn("settings_get_legacy_eq_gains(legacy_gains)", self.audio_eq)
        self.assertIn("chains_apply_legacy_graphic_eq(legacy_gains)", self.audio_eq)
        self.assertIn("if (migrated && audio_eq_commit() != ESP_OK)", self.audio_eq)


if __name__ == "__main__":
    unittest.main()
