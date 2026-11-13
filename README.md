<div align="center">

<img src="docs/assets/logo_airplay_esp32.png" alt="AirPlay ESP32" width="400">

# ESP32 AirPlay 2 Receiver

**Stream music from your Apple devices — or from any phone over Bluetooth — to any speaker for about $10**

[![GitHub stars](https://img.shields.io/github/stars/rbouteiller/airplay-esp32?style=flat-square)](https://github.com/rbouteiller/airplay-esp32/stargazers)
[![GitHub forks](https://img.shields.io/github/forks/rbouteiller/airplay-esp32?style=flat-square)](https://github.com/rbouteiller/airplay-esp32/network)
[![License](https://img.shields.io/badge/license-GPL--3.0--or--later-blue?style=flat-square)](LICENSE)
[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v6.1+-red?style=flat-square)](https://docs.espressif.com/projects/esp-idf/)
[![Platform](https://img.shields.io/badge/platform-ESP32%20%7C%20S2%20%7C%20S3%20%7C%20C5-green?style=flat-square)](https://www.espressif.com/en/products/socs)

### [Documentation](https://rbouteiller.github.io/airplay-esp32/) · [Install from your browser](https://rbouteiller.github.io/airplay-esp32/getting-started/flashing/) · [Troubleshooting](https://rbouteiller.github.io/airplay-esp32/troubleshooting/)

</div>

---

## 定制版本说明

这是基于 [rbouteiller/airplay-esp32](https://github.com/rbouteiller/airplay-esp32) 的私人定制版本，主要面向 **ESP32-S3-WROOM-1 N16R8**。当前版本包含中文 AP 配网页面、运行时 GPIO 配置、应用与 SPIFFS 双 OTA、15 段软件均衡器、HomePod 图标、日志控制、LED 亮度自动保存、五轮通断电恢复配网，以及路由器重启后的 Wi-Fi 自动重连。

<div align="center">
  <img src="docs/screenshots/airplay-config-center.png" alt="AirPlay 配置中心网页" width="100%">
</div>

### 最新固件

从本仓库的 [Releases](https://github.com/htx996/AirPlay2-ESP32/releases/latest) 下载：

- `AirPlay2-ESP32-N16R8-full-16MB.bin`：ESP32-S3 N16R8 全量固件，新机或完全擦除后烧录到 `0x0`。
- `AirPlay2-ESP32-N16R8-firmware-OTA.bin`：应用 OTA，只更新程序和后端逻辑。
- `AirPlay2-ESP32-N16R8-SPIFFS-OTA.bin`：网页资源 OTA，只更新配置中心页面。
- `AirPlay2-ESP32-N16R8-release.zip`：完整发布包，包含上述固件、分段镜像、刷机脚本、构建配置和 SHA-256 校验文件。

### OTA 更新顺序

本地构建后，应用 OTA 使用 `.pio/build/esp32s3/firmware.bin`，网页资源 OTA 使用 `.pio/build/esp32s3/spiffs.bin`。更新设备时先上传 SPIFFS 到 `/api/storage/update?reboot=0`，确认页面资源在线后，再上传应用固件到 `/api/ota/update` 触发一次重启。不要把 16MB 全量固件当作 OTA 文件上传。

### 清除 Wi-Fi 配置

设备已联网时：

1. 打开设备的 Web 配置中心。
2. 进入“系统快照”区域。
3. 点击“重置 Wi-Fi”并确认。
4. 设备会清除已保存的 SSID 和密码、自动重启，并开启 `ESP32-AirPlay-Setup` 配网热点。

也可以点击“开启 AP”临时打开配网热点。此操作不会删除现有 Wi-Fi 配置，STA 仍会继续尝试连接已保存的路由器。

### 五轮通断电恢复配网

无法打开 Web 页面时，可以通过快速通断电清除 Wi-Fi：

1. 不管设备当前是通电还是断电，都从**下一次上电**开始计数。
2. 连续完成 5 轮“上电后在 5 秒内断电”。
3. 完成第 5 轮后再次上电，设备会清除 Wi-Fi 凭据并进入 AP 配网模式。
4. 任意一轮上电超过 5 秒，当前计数会清零；下一次上电重新作为第 1 轮。

该操作只清除 Wi-Fi 凭据，不会清除设备名称、GPIO、均衡器和 LED 亮度等其他 NVS 设置。

### 完全恢复出厂

如需连同所有 NVS 设置一起清除，需要通过 USB 串口完全擦除 Flash，然后重新烧录全量固件：

```bash
esptool.py --chip esp32s3 --port /dev/cu.usbmodemXXXX erase_flash
esptool.py --chip esp32s3 --port /dev/cu.usbmodemXXXX --baud 921600 \
  write_flash --flash_mode dio --flash_size 16MB 0x0 \
  AirPlay2-ESP32-N16R8-full-16MB.bin
```

完全擦除会删除 Wi-Fi、设备名称、GPIO、EQ、LED 亮度和其他全部配置。

---

## What is this?

This turns a cheap ESP32 board into a wireless AirPlay 2 speaker. Plug it into any
amplifier or powered speakers and it shows up on your iPhone, iPad or Mac just like a
HomePod or an AirPlay TV.

Works with **ESP32**, **ESP32-S2**, **ESP32-S3** and **ESP32-C5** chips, including the
[SqueezeAMP](https://github.com/philippe44/SqueezeAMP) (ESP32 + TAS5756) and
[Esparagus Audio Brick](https://sonocotta.com/espragus-audio-brick/) (ESP32 + TAS5825M)
boards, which have amplifiers built in.

ESP32-based boards also support **Bluetooth A2DP**, so anything that can pair with a
Bluetooth speaker can play to them when AirPlay is idle. The Esparagus Audio Brick
additionally supports **wired Ethernet** through an optional W5500 module.

**No cloud. No app. Just tap and play.**

## Quick start

The fastest route is the browser installer — no toolchain, no command line:

**[→ Install from your browser](https://rbouteiller.github.io/airplay-esp32/getting-started/flashing/)**

Building from parts instead? You need an ESP32-S3 dev board, a PCM5102A DAC and a female
pin header, roughly $10 total, and no soldering. See the
[getting started guide](https://rbouteiller.github.io/airplay-esp32/getting-started/).

Building from this custom branch:

```bash
git clone --recursive https://github.com/htx996/AirPlay2-ESP32
cd AirPlay2-ESP32
pio run -e esp32s3 -t upload
pio run -e esp32s3 -t uploadfs   # required — writes the web UI to SPIFFS
```

## Features

- **AirPlay 2** — appears natively in Control Center and every AirPlay-capable app
- **ALAC and AAC decoding** — live streaming (Siri, calls) and music playback
- **Multi-room** — PTP-based timing for synchronised playback
- **Bluetooth A2DP** — receive audio from phones and tablets (ESP32 boards only)
- **W5500 Ethernet** — wired networking with automatic WiFi failover
- **Web configuration** and **OTA updates** — USB is only needed for the first flash
- **48 kHz output** — optional 44.1 → 48 kHz conversion via a sinc resampler
- **Displays** — optional OLED or 320×170 colour TFT with track metadata
- **Hardware buttons** — optional play/pause, volume and track skip

Audio only, one speaker per board, and a decent WiFi signal is required.

## Documentation

| | |
| --- | --- |
| [Getting started](https://rbouteiller.github.io/airplay-esp32/getting-started/) | Shopping list, assembly, flashing, first boot |
| [Supported boards](https://rbouteiller.github.io/airplay-esp32/boards/) | SqueezeAMP, Esparagus Audio Brick, XIAO ESP32-C5, custom boards |
| [Features](https://rbouteiller.github.io/airplay-esp32/features/bluetooth/) | Bluetooth, Ethernet, displays, buttons, AirPlay tuning |
| [Reference](https://rbouteiller.github.io/airplay-esp32/reference/build-environments/) | Build environments, SPIFFS, OTA, architecture |
| [Troubleshooting](https://rbouteiller.github.io/airplay-esp32/troubleshooting/) | No sound, no setup WiFi, dropouts, build errors |

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) and the
[contributing guide](https://rbouteiller.github.io/airplay-esp32/contributing/).
Documentation lives in [`docs/`](docs/) and is built with [Zensical](https://zensical.org/)
— every page on the site has an edit link that takes you straight to the GitHub editor.

## Acknowledgements

- [Shairport Sync](https://github.com/mikebrady/shairport-sync) — the reference AirPlay implementation
- [openairplay/airplay2-receiver](https://github.com/openairplay/airplay2-receiver) — Python AirPlay 2 implementation
- [Espressif](https://github.com/espressif) — ESP-IDF framework and codec libraries

## License

Copyright © 2026 Rémi Bouteiller and the airplay-esp32 contributors.

This program is free software: you can redistribute it and/or modify it under the terms of
the GNU General Public License as published by the Free Software Foundation, either
version 3 of the License, or (at your option) any later version. It is distributed in the
hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty
of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See [LICENSE](LICENSE) for the
full text.

[LICENSE-EXCEPTION](LICENSE-EXCEPTION) grants the additional permission needed to link
this firmware against Espressif's closed binary components — notably the `esp_audio_codec`
ALAC and AAC decoders, whose license restricts use to Espressif chips. Without it, neither
this project nor anyone downstream could ship a working binary.
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md) lists the licenses of everything else
that ends up in the firmware.

Building a product on this? You may, including commercially, provided you release your
source under the GPL as well.

## Legal

This is an independent project based on protocol analysis. Not affiliated with Apple Inc.
Not guaranteed to work with future iOS or macOS versions. Provided as-is without warranty.
