import pathlib
import plistlib
import subprocess
import tempfile
import textwrap
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


class DeviceNameContractTests(unittest.TestCase):
    def test_binary_info_plist_preserves_unicode_name(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            temp = pathlib.Path(temp_dir)
            (temp / "audio_stream.h").write_text(
                textwrap.dedent(
                    """
                    #pragma once
                    #include <stdbool.h>
                    typedef int audio_stream_type_t;
                    bool audio_stream_uses_buffer(audio_stream_type_t type);
                    """
                ),
                encoding="utf-8",
            )
            (temp / "harness.c").write_text(
                textwrap.dedent(
                    """
                    #include <stdbool.h>
                    #include <stdint.h>
                    #include <stdio.h>
                    #include "audio_stream.h"
                    #include "plist.h"

                    bool audio_stream_uses_buffer(audio_stream_type_t type) {
                      return type == 103;
                    }

                    int main(int argc, char **argv) {
                      if (argc != 2) {
                        return 2;
                      }
                      uint8_t output[2048];
                      uint8_t public_key[32] = {0};
                      size_t len = bplist_build_info_response(
                          output, sizeof(output), "A4:CB:8F:D4:54:50", argv[1],
                          public_key, sizeof(public_key), 0, 2);
                      if (len == 0) {
                        return 3;
                      }
                      return fwrite(output, 1, len, stdout) == len ? 0 : 4;
                    }
                    """
                ),
                encoding="utf-8",
            )

            binary = temp / "bplist-info"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-I",
                    str(temp),
                    "-I",
                    str(ROOT / "main/plist"),
                    "-I",
                    str(ROOT / "main/network"),
                    str(ROOT / "main/plist/bplist_builder.c"),
                    str(temp / "harness.c"),
                    "-o",
                    str(binary),
                ],
                check=True,
                capture_output=True,
            )

            for name in ("哈曼", "音箱🔊"):
                with self.subTest(name=name):
                    result = subprocess.run(
                        [str(binary), name], check=True, capture_output=True
                    )
                    try:
                        info = plistlib.loads(result.stdout)
                    except Exception as exc:
                        self.fail(f"binary plist did not decode {name!r}: {exc}")
                    self.assertEqual(info["name"], name)

    def test_saved_name_is_reannounced_over_mdns(self):
        header = (ROOT / "main/network/mdns_airplay.h").read_text(encoding="utf-8")
        mdns = (ROOT / "main/network/mdns_airplay.c").read_text(encoding="utf-8")
        web = (ROOT / "main/network/web_server.c").read_text(encoding="utf-8")

        self.assertIn("mdns_airplay_update_name", header)
        self.assertIn("mdns_service_instance_name_set", mdns)
        self.assertNotIn("mdns_hostname_set(device_name)", mdns)
        self.assertIn("mdns_airplay_update_name(name)", web)

    def test_web_form_displays_current_name_as_input_value(self):
        page = (ROOT / "data/www/index.html").read_text(encoding="utf-8")
        self.assertIn("var nameInput = document.getElementById('dev-name');", page)
        self.assertIn("nameInput.value = currentName;", page)
        self.assertNotIn("nameInput.placeholder = currentName", page)


if __name__ == "__main__":
    unittest.main()
