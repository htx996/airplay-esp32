import shutil
import subprocess
import tempfile
import textwrap
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
POLICY_SOURCE = ROOT / "main/network/wifi_reconnect_policy.c"
NETWORK_INCLUDE = ROOT / "main/network"


class WifiReconnectPolicyTests(unittest.TestCase):
    def test_retry_policy_matches_production_backoff(self) -> None:
        compiler = shutil.which("cc")
        self.assertIsNotNone(compiler, "A host C compiler is required")

        harness = textwrap.dedent(
            """
            #include <assert.h>
            #include "wifi_reconnect_policy.h"

            int main(void) {
              assert(wifi_reconnect_delay_ms(1, 0) == 1000);
              assert(wifi_reconnect_delay_ms(2, 0) == 2000);
              assert(wifi_reconnect_delay_ms(3, 0) == 4000);
              assert(wifi_reconnect_delay_ms(4, 0) == 8000);
              assert(wifi_reconnect_delay_ms(5, 0) == 15000);
              assert(wifi_reconnect_delay_ms(6, 0) == 30000);
              assert(wifi_reconnect_delay_ms(50, 5000) == 31000);

              assert(!wifi_reconnect_should_enable_fallback(4));
              assert(wifi_reconnect_should_enable_fallback(5));
              assert(wifi_reconnect_should_refresh_bssid(4));
              assert(!wifi_reconnect_should_refresh_bssid(5));
              return 0;
            }
            """
        )

        with tempfile.TemporaryDirectory() as temp_dir:
            temp = Path(temp_dir)
            harness_path = temp / "wifi_reconnect_policy_test.c"
            executable = temp / "wifi_reconnect_policy_test"
            harness_path.write_text(harness, encoding="utf-8")

            build = subprocess.run(
                [
                    compiler,
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    f"-I{NETWORK_INCLUDE}",
                    str(POLICY_SOURCE),
                    str(harness_path),
                    "-o",
                    str(executable),
                ],
                capture_output=True,
                text=True,
            )
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)

            run = subprocess.run(
                [str(executable)], capture_output=True, text=True
            )
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
