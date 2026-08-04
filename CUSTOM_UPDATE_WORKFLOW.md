# Custom Update Workflow

本仓库以作者 `origin/main` 为上游，并在 `custom-portal-gpio-zh` 分支维护中文门户、运行时 GPIO、双 OTA、软件 EQ、元数据开关和配网恢复逻辑。

## 同步作者更新

```bash
git switch custom-portal-gpio-zh
git fetch origin --tags --prune
git merge origin/main
```

不要直接用作者文件覆盖整个自定义分支。发生冲突时，优先保留作者的 AirPlay、音频时序、解码和板级更新，再重新接入自定义网页与运行时配置。

同步后检查分支关系：

```bash
git rev-list --left-right --count origin/main...HEAD
git diff --name-status origin/main...HEAD
```

## ESP32-S3 N16R8 构建

```bash
/Users/han/.platformio/penv/bin/pio run -e esp32s3
/Users/han/.platformio/penv/bin/pio run -e esp32s3 -t buildfs
python3 -m unittest discover -s tests -v
```

应用 OTA 使用 `.pio/build/esp32s3/firmware.bin`，网页 OTA 使用 `.pio/build/esp32s3/spiffs.bin`。16MB 全量包必须按当前分区表合并，并校验最终大小为 `16777216` 字节。

## 必须保留的自定义功能

- 中文 AP 配网页面及当前文案和布局
- GPIO 运行时配置与 `-1` 禁用
- Firmware 与 SPIFFS 双 OTA
- 五次通断电清除 Wi-Fi
- STA 自动重连与 AP 配网入口
- 软件 EQ 与 TAS58XX 硬件 EQ
- LED 亮度和 AirPlay 元数据开关
- HomePod 型号标识

## 发布文件

本地构建产物放在 `release/`。若要提交二进制文件，使用独立发布分支或 GitHub Release，避免把每次构建产生的固件混入源码提交。

分支名可以自定义；改名后同时更新本文档和自动化脚本中的分支引用。
