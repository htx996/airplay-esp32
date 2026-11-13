import gzip
import importlib.util
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
PREPARE_SCRIPT = ROOT / "scripts/prepare_web_assets.py"


class WebAssetDeliveryContractTests(unittest.TestCase):
    def test_server_negotiates_gzip_and_conditional_cache_validation(self) -> None:
        source = (ROOT / "main/network/web_server.c").read_text(encoding="utf-8")

        expected_tokens = (
            '"Accept-Encoding"',
            '"Content-Encoding", "gzip"',
            '"Vary", "Accept-Encoding"',
            '"Cache-Control", "no-cache"',
            '"ETag"',
            '"If-None-Match"',
            '"304 Not Modified"',
        )
        for token in expected_tokens:
            with self.subTest(token=token):
                self.assertIn(token, source)

        self.assertNotIn('"Cache-Control", "no-store"', source)

    def test_builds_generate_deterministic_compressed_pages(self) -> None:
        spec = importlib.util.spec_from_file_location(
            "prepare_web_assets", PREPARE_SCRIPT
        )
        self.assertIsNotNone(spec)
        self.assertIsNotNone(spec.loader)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)

        with tempfile.TemporaryDirectory() as temporary_directory:
            destination = Path(temporary_directory) / "web-data"
            module.prepare_web_assets(ROOT / "data", destination)

            for relative_path in (
                Path("www/index.html"),
                Path("www/eq.html"),
                Path("www/logs.html"),
            ):
                with self.subTest(path=str(relative_path)):
                    original = (ROOT / "data" / relative_path).read_bytes()
                    copied = (destination / relative_path).read_bytes()
                    compressed = (destination / f"{relative_path}.gz").read_bytes()

                    self.assertEqual(copied, original)
                    self.assertEqual(gzip.decompress(compressed), original)
                    self.assertLess(len(compressed), len(original) // 2)

    def test_platformio_and_idf_use_prepared_web_assets(self) -> None:
        platformio = (ROOT / "platformio.ini").read_text(encoding="utf-8")
        cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")

        self.assertIn("data_dir = .pio/web-data", platformio)
        self.assertIn(
            "extra_scripts = pre:scripts/platformio_web_assets.py", platformio
        )
        self.assertIn("prepare_web_assets.py", cmake)
        self.assertIn('spiffs_create_partition_image(storage "${WEB_ASSET_DIR}"', cmake)


if __name__ == "__main__":
    unittest.main()
