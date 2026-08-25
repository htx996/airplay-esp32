import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def read(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8")


class AirPlayVolumeUpstreamContractTests(unittest.TestCase):
    def test_volume_control_matches_upstream_v0_2_0(self) -> None:
        connection = read("main/rtsp/rtsp_conn.c")
        output = read("main/audio/audio_output.c")
        cmake = read("main/CMakeLists.txt")

        self.assertFalse((ROOT / "main/audio/speaker_wake.c").exists())
        self.assertFalse((ROOT / "main/audio/speaker_wake.h").exists())
        self.assertFalse((ROOT / "main/rtsp/airplay_volume.c").exists())
        self.assertFalse((ROOT / "main/rtsp/airplay_volume.h").exists())
        self.assertNotIn("speaker_wake", output)
        self.assertNotIn("speaker_wake", cmake)
        self.assertNotIn("airplay_volume", connection)
        self.assertNotIn("airplay_volume", cmake)

        self.assertIn(
            "conn->volume_q15 = (int32_t)(normalized * normalized * 32768.0f);",
            connection,
        )
        self.assertIn("float curved = normalized * normalized;", connection)
        self.assertIn(
            "conn->volume_q15 = (int32_t)(curved * 32768.0f);",
            connection,
        )
        self.assertIn("static int32_t cur_q15 = -1;", output)
        self.assertIn("int32_t target = airplay_get_volume_q15();", output)
        self.assertIn("int32_t step = diff / 256;", output)
        self.assertIn("buf[i] = (int16_t)(((int32_t)buf[i] * cur_q15) >> 15);", output)
        self.assertNotIn("volume_diag", connection + output)


if __name__ == "__main__":
    unittest.main()
