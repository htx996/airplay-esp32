import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
HOME_POD_MODEL = "AudioAccessory1,1"
HOME_POD_MINI_MODEL = "AudioAccessory5,1"
HOME_COMPATIBLE_MODEL = "AirPlaySpeaker1,1"


class AirPlayHomePodModelContractTests(unittest.TestCase):
    def test_all_airplay_model_responses_use_one_configured_model(self):
        model_header = (ROOT / "main/network/airplay_model.h").read_text(
            encoding="utf-8"
        )
        self.assertIn(HOME_POD_MODEL, model_header)
        self.assertIn(HOME_COMPATIBLE_MODEL, model_header)
        self.assertNotIn(HOME_POD_MINI_MODEL, model_header)
        self.assertIn("CONFIG_AIRPLAY_HOMEKIT_SPEAKER_MODEL", model_header)
        sources = [
            ROOT / "main/network/mdns_airplay.c",
            ROOT / "main/plist/bplist_builder.c",
            ROOT / "main/rtsp/rtsp_handlers.c",
        ]

        for source in sources:
            text = source.read_text(encoding="utf-8")
            self.assertIn("AIRPLAY_MODEL_ID", text, source)
            self.assertNotIn(HOME_POD_MINI_MODEL, text, source)


if __name__ == "__main__":
    unittest.main()
