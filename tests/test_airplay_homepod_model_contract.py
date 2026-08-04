import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
HOME_POD_MODEL = "AudioAccessory1,1"
HOME_POD_MINI_MODEL = "AudioAccessory5,1"


class AirPlayHomePodModelContractTests(unittest.TestCase):
    def test_all_airplay_model_responses_use_homepod(self):
        sources = [
            ROOT / "main/network/mdns_airplay.c",
            ROOT / "main/plist/bplist_builder.c",
            ROOT / "main/rtsp/rtsp_handlers.c",
        ]

        for source in sources:
            text = source.read_text(encoding="utf-8")
            self.assertIn(HOME_POD_MODEL, text, source)
            self.assertNotIn(HOME_POD_MINI_MODEL, text, source)


if __name__ == "__main__":
    unittest.main()
