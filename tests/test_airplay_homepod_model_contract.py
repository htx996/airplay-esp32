import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
HOME_POD_MODEL = "AudioAccessory1,1"
HOME_COMPATIBLE_MODEL = "AirPlaySpeaker1,1"


class AirPlayHomePodModelContractTests(unittest.TestCase):
    def test_all_airplay_model_responses_use_one_active_model(self):
        model_header = (ROOT / "main/network/airplay_model.h").read_text(
            encoding="utf-8"
        )
        settings = (ROOT / "main/settings.c").read_text(encoding="utf-8")
        self.assertIn(HOME_POD_MODEL, model_header)
        self.assertIn(HOME_COMPATIBLE_MODEL, model_header)
        self.assertIn("CONFIG_AIRPLAY_HOMEKIT_SPEAKER_MODEL", model_header)
        self.assertIn('"AirPort10,115"', settings)
        self.assertIn('"AudioAccessory5,1"', settings)
        self.assertIn('"AudioAccessory6,1"', settings)
        self.assertIn('"AppleTV6,2"', settings)
        self.assertNotIn('"Speaker1,1"', settings)
        self.assertIn("canonical_airplay_model(model)", settings)
        self.assertIn("nvs_set_str(nvs, NVS_KEY_AIRPLAY_MODEL", settings)
        self.assertIn("g_airplay_model_active = model", settings)
        self.assertNotIn("g_airplay_model_active = canonical", settings)

        mdns = (ROOT / "main/network/mdns_airplay.c").read_text(encoding="utf-8")
        handlers = (ROOT / "main/rtsp/rtsp_handlers.c").read_text(encoding="utf-8")
        builder = (ROOT / "main/plist/bplist_builder.c").read_text(encoding="utf-8")
        self.assertIn('{"model", settings_get_airplay_model()}', mdns)
        self.assertIn('{"am", settings_get_airplay_model()}', mdns)
        self.assertIn('"model", settings_get_airplay_model()', handlers)
        self.assertIn('device_name,\n          settings_get_airplay_model()', handlers)
        self.assertIn("bplist_write_ascii_string(out, capacity, &pos, device_model)", builder)

    def test_web_model_choices_match_the_firmware_allowlist(self):
        page = (ROOT / "data/www/index.html").read_text(encoding="utf-8")
        web = (ROOT / "main/network/web_server.c").read_text(encoding="utf-8")
        settings = (ROOT / "main/settings.c").read_text(encoding="utf-8")
        models = (
            "AirPlaySpeaker1,1", "AirPort10,115", "AudioAccessory5,1",
            "AudioAccessory1,1", "AudioAccessory6,1", "AppleTV6,2",
        )
        for model in models:
            self.assertIn(f'value="{model}"', page)
            self.assertIn(f'"{model}"', settings)
        for label in (
            "扬声器 · 可加入家庭", "AirPort · 可加入家庭",
            "HomePod mini · 不可加入家庭", "HomePod 一代 · 不可加入家庭",
            "HomePod 二代 · 不可加入家庭", "Apple TV 4K · 不可加入家庭",
        ):
            self.assertIn(label, page)
        self.assertNotIn("家庭 App 未验证", page)
        self.assertIn("此机型不可加入家庭 App", page)
        self.assertIn('id="airplay-model-restart" hidden', page)
        self.assertIn("/api/airplay/model", page)
        self.assertIn('"/api/airplay/model"', web)
        self.assertIn("settings_set_airplay_model(value->valuestring)", web)
        self.assertIn("config.max_uri_handlers += 2; // AirPlay model get/post", web)


if __name__ == "__main__":
    unittest.main()
