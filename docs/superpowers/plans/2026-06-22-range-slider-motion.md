# Range Slider Motion Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Keep spring motion on LED brightness while giving the equalizer native vertical controls transform-free neon feedback without changing values, layout, or APIs.

**Architecture:** Keep native range inputs and style WebKit and Firefox tracks/thumbs with CSS. LED brightness uses spring scaling; EQ uses `writing-mode:vertical-lr`, `direction:rtl`, and glow/brightness transitions only, with no transform on the EQ input or thumb. Existing `input` listeners continue updating signed values in real time.

**Tech Stack:** Static HTML/CSS, native `<input type="range">`, Python `unittest` contract tests, PlatformIO SPIFFS build.

---

### Task 1: Lock the range-motion contract

**Files:**
- Modify: `tests/test_web_copy_contract.py`

- [ ] **Step 1: Write a failing contract test**

Add assertions for shared range motion, WebKit and Firefox thumb transitions, hover/active scale values, EQ value emphasis, focus-visible styling, and reduced-motion coverage.

- [ ] **Step 2: Verify the test fails**

Run: `python3 -m unittest tests.test_web_copy_contract.WebCopyContractTests.test_all_range_controls_have_spring_motion`

Expected: FAIL because the enhanced range selectors and motion tokens do not exist yet.

### Task 2: Implement range motion

**Files:**
- Modify: `data/www/index.html`
- Test: `tests/test_web_copy_contract.py`

- [ ] **Step 1: Add shared range variables and transitions**

Use `--range-hover-scale:1.10`, `--range-thumb-hover-scale:1.65`, and `--range-thumb-active-scale:1.85` for LED brightness only. Keep EQ feedback on box-shadow, filter, background, color, and text-shadow.

- [ ] **Step 2: Style LED and EQ tracks/thumbs**

Add matching WebKit and Firefox transitions, hover glow, active drag emphasis, and focus-visible rings. Preserve the existing horizontal LED and vertical EQ geometry.

- [ ] **Step 3: Add accessibility fallbacks**

Restrict hover motion to fine pointers, retain active feedback on touch, and suppress scale transitions under `prefers-reduced-motion`.

- [ ] **Step 4: Verify focused and full tests**

Run:

```bash
python3 -m unittest tests.test_web_copy_contract.WebCopyContractTests.test_all_range_controls_have_spring_motion
python3 -m unittest discover -s tests -p 'test_*.py'
```

Expected: all tests pass.

- [ ] **Step 5: Build and inspect SPIFFS**

Run:

```bash
/Users/han/.platformio/penv/bin/platformio run -e esp32s3 -t buildfs
git diff --check
```

Expected: SPIFFS succeeds, no whitespace errors, and no `dependencies.lock` build drift remains.
