# Production Wi-Fi Reconnect Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make an ESP32-S3 with saved credentials reconnect indefinitely after a router restart while exposing AP+STA only as a recoverable fallback.

**Architecture:** Keep ESP-IDF event handling in `wifi.c`, but serialize all connection work through one guarded worker and one retry timer. Put deterministic retry timing decisions in a small ESP-independent policy module so they can be compiled and executed as host tests.

**Tech Stack:** ESP-IDF Wi-Fi events, FreeRTOS tasks/critical sections, `esp_timer`, Python `unittest`, host C compiler, PlatformIO `esp32s3`.

## Global Constraints

- Preserve the Chinese portal, custom Web APIs, GPIO settings, dual OTA, software EQ, metadata control, HomePod identity, and five-cycle Wi-Fi reset.
- Do not change the Wi-Fi credentials NVS format.
- Do not replace the custom portal with ESP-IDF Provisioning Manager.
- Keep Ethernet priority and automatic Wi-Fi fallback.
- Automatic fallback AP closes after STA recovers; manually enabled AP remains active.
- Never log the saved Wi-Fi password.
- Do not commit `release/` or build-generated `dependencies.lock` drift.

---

### Task 1: Deterministic Reconnect Policy

**Files:**
- Create: `main/network/wifi_reconnect_policy.h`
- Create: `main/network/wifi_reconnect_policy.c`
- Create: `tests/test_wifi_reconnect_policy.py`

**Interfaces:**
- Produces: `uint32_t wifi_reconnect_delay_ms(uint32_t attempt, uint32_t jitter_ms)`
- Produces: `bool wifi_reconnect_should_enable_fallback(uint32_t attempt)`
- Produces: `bool wifi_reconnect_should_refresh_bssid(uint32_t attempt)`

- [x] **Step 1: Write the failing host test**

Create a Python unittest that writes a temporary C harness, compiles it with the local `cc`, and asserts:

```c
assert(wifi_reconnect_delay_ms(1, 0) == 1000);
assert(wifi_reconnect_delay_ms(2, 0) == 2000);
assert(wifi_reconnect_delay_ms(3, 0) == 4000);
assert(wifi_reconnect_delay_ms(4, 0) == 8000);
assert(wifi_reconnect_delay_ms(5, 0) == 15000);
assert(wifi_reconnect_delay_ms(6, 0) == 30000);
assert(wifi_reconnect_delay_ms(50, 5000) <= 31000);
assert(!wifi_reconnect_should_enable_fallback(4));
assert(wifi_reconnect_should_enable_fallback(5));
assert(wifi_reconnect_should_refresh_bssid(4));
assert(!wifi_reconnect_should_refresh_bssid(5));
```

- [x] **Step 2: Run the host test and verify RED**

Run: `python3 -m unittest -v tests/test_wifi_reconnect_policy.py`

Expected: FAIL because `wifi_reconnect_policy.c` and its symbols do not exist.

- [x] **Step 3: Implement the pure policy**

Use a fixed base-delay table `{1000, 2000, 4000, 8000, 15000, 30000}`. Clamp jitter to `0..1000` ms, cap the total at `31000` ms, enable fallback from attempt 5, and request BSSID refresh every fourth attempt.

- [x] **Step 4: Run the host test and verify GREEN**

Run: `python3 -m unittest -v tests/test_wifi_reconnect_policy.py`

Expected: one passing test and exit code 0.

---

### Task 2: Single-Flight ESP-IDF Reconnect State Machine

**Files:**
- Modify: `main/network/wifi.c`
- Modify: `main/network/wifi.h`
- Modify: `main/CMakeLists.txt`
- Create: `tests/test_wifi_reconnect_contract.py`

**Interfaces:**
- Consumes: policy functions from Task 1.
- Preserves: `void wifi_init_apsta(const char *, const char *)`
- Preserves: `esp_err_t wifi_enable_ap_mode(void)` as the manual-AP entry point.
- Preserves: `void wifi_stop(void)` for Ethernet priority.

- [x] **Step 1: Write failing source-contract tests**

Add assertions that `wifi.c`:

```python
self.assertIn("s_connect_worker_running", self.source)
self.assertIn("s_fallback_ap_active", self.source)
self.assertIn("s_manual_ap_active", self.source)
self.assertNotIn("err != ESP_OK && err != ESP_ERR_WIFI_CONN", self.source)
self.assertIn("wifi_reconnect_should_enable_fallback", self.source)
self.assertIn("wifi_reconnect_should_refresh_bssid", self.source)
self.assertRegex(self.source, r"s_fallback_ap_active\s*&&\s*!s_manual_ap_active")
```

Also assert `main/CMakeLists.txt` compiles `network/wifi_reconnect_policy.c`.

- [x] **Step 2: Run the contract test and verify RED**

Run: `python3 -m unittest -v tests/test_wifi_reconnect_contract.py`

Expected: FAIL because the single-flight and AP ownership state do not exist.

- [x] **Step 3: Add state and worker serialization**

In `wifi.c`, add a FreeRTOS critical-section guard around `s_connect_worker_running`. `start_scan_connect_task()` must refuse duplicate workers and leave a retry timer armed. Every worker exit path must clear the flag.

- [x] **Step 4: Route every failure back to the retry timer**

Increment attempts when a worker begins. Treat every non-`ESP_OK` return, including `ESP_ERR_WIFI_CONN`, as a logged synchronous failure and call the common scheduler. When `esp_wifi_connect()` returns `ESP_OK`, arm a 15-second watchdog so a missing driver event cannot terminate the retry chain.

- [x] **Step 5: Reduce scan contention**

Use direct STA connection for normal retries. Clear stale BSSID locks after disconnect and call `wifi_select_best_ap()` only when `wifi_reconnect_should_refresh_bssid(attempt)` is true. Serialize background and Web scans with one FreeRTOS mutex.

- [x] **Step 6: Separate fallback AP from manual AP**

Create an internal AP enable helper taking an ownership flag. `wifi_enable_ap_mode()` marks `s_manual_ap_active`; automatic retry marks `s_fallback_ap_active`. On `IP_EVENT_STA_GOT_IP`, switch to `WIFI_MODE_STA` only when fallback is active and manual AP is false.

- [x] **Step 7: Preserve Wi-Fi driver initialization across Ethernet stops**

Make `wifi_stop()` stop the timer and Wi-Fi driver without registering duplicate event handlers or allocating duplicate timers on the next `wifi_init_apsta()`. Reset retry, worker, connection, BSSID and AP ownership state before restart.

- [x] **Step 8: Run focused tests and verify GREEN**

Run:

```bash
python3 -m unittest -v tests/test_wifi_reconnect_policy.py
python3 -m unittest -v tests/test_wifi_reconnect_contract.py
```

Expected: all focused tests pass.

---

### Task 3: Regression Verification and Firmware Packaging

**Files:**
- Verify: `tests/test_*.py`
- Build: `.pio/build/esp32s3/firmware.bin`
- Create locally: `release/airplay-esp32-esp32s3-wifi-reconnect-<timestamp>/`

**Interfaces:**
- Produces: application OTA firmware for ESP32-S3.
- Produces: 16 MB full-flash merged image for ESP32-S3 N16R8.
- Does not produce a new SPIFFS image because Web resources are unchanged.

- [x] **Step 1: Run all contract tests**

Run: `python3 -m unittest discover -s tests -p 'test_*.py' -v`

Expected: all tests pass with zero failures.

- [x] **Step 2: Compile the ESP32-S3 application**

Run: `/Users/han/.platformio/penv/bin/platformio run -e esp32s3`

Expected: `SUCCESS` and `.pio/build/esp32s3/firmware.bin` exists.

- [x] **Step 3: Remove build-only dependency drift**

Run: `git diff -- dependencies.lock`

If PlatformIO changed only resolved build versions, restore the pre-build file content without touching unrelated workspace changes.

- [x] **Step 4: Create timestamped OTA and full-flash artifacts**

Copy `firmware.bin` to a timestamped release directory and merge the ESP32-S3 16 MB image using these offsets:

```text
0x0000  bootloader.bin
0x8000  partitions.bin
0x19000 ota_data_initial.bin
0x20000 firmware.bin
0x620000 spiffs.bin
```

Use the existing built SPIFFS image only after confirming it matches current `data/www`; otherwise run `platformio run -e esp32s3 -t buildfs` before merging.

- [x] **Step 5: Verify artifacts**

Check file sizes, run `esptool.py image_info` on the OTA image, and generate `SHA256SUMS.txt`. The merged image must be exactly 16,777,216 bytes.

- [x] **Step 6: Final workspace validation**

Run:

```bash
git diff --check
git status --short
```

Report only task-related changes and leave all pre-existing custom Web changes untouched.
