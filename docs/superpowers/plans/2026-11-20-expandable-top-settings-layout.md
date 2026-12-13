# Expandable Top Settings Layout Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 将首页顶部改为全宽 Wi‑Fi 紧凑区和全宽双列设备设置区，使后续新增设置不会造成单侧无限增长。

**Architecture:** 保持单文件离线页面结构，只重组 `top-grid` 内的 CSS Grid 和设备设置 DOM 包装层。现有元素 ID、事件函数和 API 调用保持不变，响应式断点继续使用 960px 与 640px。

**Tech Stack:** 静态 HTML、原生 CSS Grid、原生 JavaScript、Python `unittest`、PlatformIO SPIFFS

**Spec:** `docs/superpowers/specs/2026-11-20-expandable-top-settings-layout-design.md`

## Global Constraints

- 不修改设置 API、保存逻辑、元素 ID 或现有中文文案。
- Wi‑Fi、设备名称和 GPIO 的持久化按钮默认隐藏，只有对应表单变脏时显示。
- 不引入依赖、外部资源、玻璃滤镜或新的动画层。
- 保留当前未提交的 AirPlay 身份修复，不创建 Git 提交。
- 只 OTA 网页资源 `spiffs.bin`，不重复刷写应用固件。

## Review Focus

- Sendspin 控件从隐藏变为显示时，应占据一个正常网格单元且不发生重叠。
- 设备名称输入和保存按钮在窄屏必须完整可操作。
- Wi‑Fi 扫描结果展开时不能挤压或覆盖输入区域。
- 960px 和 640px 两个断点不能出现横向滚动或过窄控件。
- 重组 DOM 后所有既有元素 ID 和内联事件必须继续工作。

---

### Task 1: 锁定可扩展布局契约

**Files:**
- Modify: `tests/test_web_copy_contract.py`

**Interfaces:**
- Consumes: `data/www/index.html` 中的内联 CSS 与顶部设置 DOM。
- Produces: 对全宽堆叠、设备双列网格、移动单列和关键元素 ID 的回归保护。

- [ ] **Step 1: 写入失败测试**

新增 `test_top_settings_layout_scales_without_a_tall_right_column`，断言存在全宽顶部堆叠、`.device-settings-grid` 两列规则、960px 单列规则和关键控制 ID。

- [ ] **Step 2: 验证测试按预期失败**

Run: `PYTHONDONTWRITEBYTECODE=1 python3 -m unittest tests.test_web_copy_contract.WebCopyContractTests.test_top_settings_layout_scales_without_a_tall_right_column -v`

Expected: FAIL，缺少新的布局选择器或 DOM 包装层。

### Task 2: 实现桌面和移动布局

**Files:**
- Modify: `data/www/index.html:166-330`
- Modify: `data/www/index.html:1159-1190`
- Modify: `data/www/index.html:1201-1303`

**Interfaces:**
- Consumes: 现有 `.top-grid`、`.wifi-card`、`.device-card`、`.runtime-control` 和全部控制 ID。
- Produces: `.wifi-form-grid`、`.device-settings-grid` 及稳定的桌面/移动响应式布局。

- [ ] **Step 1: 实现最小 CSS 和 DOM 重组**

使 `.top-grid` 单列；Wi‑Fi 表单桌面端采用横向网格；设备名称独占整行；其余运行时控件包装进 `.device-settings-grid` 并采用两列自适应网格。保留所有消息容器紧邻对应控件。

- [ ] **Step 2: 验证契约测试转绿**

Run: `PYTHONDONTWRITEBYTECODE=1 python3 -m unittest tests.test_web_copy_contract -v`

Expected: 全部 PASS。

- [ ] **Step 3: 验证完整页面测试**

Run: `PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s tests -p 'test_*.py' -v`

Expected: 0 failures。

### Task 3: 构建、视觉检查和 SPIFFS OTA

**Files:**
- Build artifact: `.pio/build/esp32s3/spiffs.bin`

**Interfaces:**
- Consumes: 更新后的 `data/www/index.html`。
- Produces: 设备可安装的压缩网页资源镜像。

- [ ] **Step 1: 构建网页资源**

Run: `/Users/han/.platformio/penv/bin/pio run -e esp32s3 -t buildfs`

Expected: SUCCESS，生成 `spiffs.bin`。

- [ ] **Step 2: OTA 网页资源并等待设备恢复**

POST `spiffs.bin` 到设备存储更新接口，确认设备重新上线且配置保留。

- [ ] **Step 3: 真实页面视觉与交互验证**

在桌面和移动视口检查页面身份、非空内容、无错误覆盖层、控制台、截图；操作一个不改变设备配置的目标控件，确认布局和状态反馈正常。

- [ ] **Step 4: 最终差异与设备状态检查**

运行 `git diff --check`、查看限定文件差异，并确认上一轮 AirPlay 身份修复仍在工作区中。

### Task 4: 按改动显示持久化操作

**Files:**
- Modify: `data/www/index.html`
- Modify: `tests/test_web_copy_contract.py`

**Interfaces:**
- Consumes: Wi‑Fi、设备名称和 GPIO 的现有输入框与保存函数。
- Produces: 默认隐藏、表单变脏时显示、保存或重新加载后隐藏的操作按钮。

- [ ] **Step 1: 写入并验证失败测试**

断言三个按钮带 `hidden` 初始状态，设备名称区域最大宽度为 640px，并存在对应的脏状态更新函数。

- [ ] **Step 2: 实现按钮脏状态和响应式布局**

只在用户修改字段、选择扫描网络或恢复 GPIO 默认值后显示对应按钮；保存成功或重新载入值后隐藏。

- [ ] **Step 3: 运行页面和完整测试**

Run: `PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s tests -p 'test_*.py' -v`

Expected: 0 failures。

- [ ] **Step 4: 重新构建、OTA 和真实页面交互验证**

验证三个按钮的默认隐藏、编辑后显示及桌面/移动布局。
