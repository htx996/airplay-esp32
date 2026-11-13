import gzip
import importlib.util
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
STAGE_SCRIPT = ROOT / "scripts/gen_spiffs_image.py"


class WebAssetDeliveryContractTests(unittest.TestCase):
    def test_server_serves_split_gzip_assets_with_plain_override_fallback(self) -> None:
        source = (ROOT / "main/network/web_server.c").read_text(encoding="utf-8")
        self.assertIn('snprintf(gz_path, sizeof(gz_path), "%s.gz", path)', source)
        self.assertIn('httpd_resp_set_hdr(req, "Content-Encoding", "gzip")', source)
        self.assertLess(source.index("fopen(path, \"r\")"), source.index("fopen(gz_path, \"r\")"))
        for asset in ("index.html", "network.html", "app.css", "shell.js", "logs.html"):
            self.assertIn(asset, source)

    def test_builds_generate_deterministic_compressed_split_pages(self) -> None:
        spec = importlib.util.spec_from_file_location("gen_spiffs_image", STAGE_SCRIPT)
        self.assertIsNotNone(spec)
        self.assertIsNotNone(spec.loader)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)

        with tempfile.TemporaryDirectory() as temporary_directory:
            first = Path(temporary_directory) / "first"
            second = Path(temporary_directory) / "second"
            module.stage(ROOT / "data", first)
            module.stage(ROOT / "data", second)

            for relative_path in (
                Path("www/index.html"),
                Path("www/network.html"),
                Path("www/app.css"),
                Path("www/shell.js"),
                Path("www/logs.html"),
            ):
                with self.subTest(path=str(relative_path)):
                    original = (ROOT / "data" / relative_path).read_bytes()
                    compressed_one = (first / f"{relative_path}.gz").read_bytes()
                    compressed_two = (second / f"{relative_path}.gz").read_bytes()
                    self.assertEqual(compressed_one, compressed_two)
                    self.assertEqual(gzip.decompress(compressed_one), original)
                    self.assertFalse((first / relative_path).exists())

    def test_platformio_and_idf_use_the_same_staged_web_assets(self) -> None:
        platformio = (ROOT / "platformio.ini").read_text(encoding="utf-8")
        cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        pio_stage = (ROOT / "scripts/pio_stage_spiffs.py").read_text(encoding="utf-8")

        self.assertIn("extra_scripts = pre:scripts/pio_stage_spiffs.py", platformio)
        self.assertIn("scripts/gen_spiffs_image.py", cmake)
        self.assertIn('spiffs_create_partition_image(storage "${spiffs_image_dir}"', cmake)
        self.assertIn('"scripts", "gen_spiffs_image.py"', pio_stage)


if __name__ == "__main__":
    unittest.main()
