# Safari Liquid Glass Motion Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make cards pop outward with the selected strong elastic response while increasing glass/background depth and keeping Safari rendering smooth and artifact-free.

**Architecture:** Keep the existing HTML and JavaScript unchanged. Update the CSS material system so cards animate only compositor-friendly scale and pseudo-layer opacity, while all glass depth comes from static gradients, borders, and inset highlights instead of blur filters or animated large shadows.

**Tech Stack:** Single-file HTML/CSS, Python `unittest` contract tests, Safari, PlatformIO SPIFFS.

---

## File Map

- Modify `data/www/index.html`: motion tokens, glass color tokens, material pseudo-layers, hover states, and reduced-motion behavior.
- Modify `tests/test_web_copy_contract.py`: lock the center-only scale motion, Safari-safe properties, and stronger glass hierarchy.
- Generate `.pio/build/esp32s3/spiffs.bin`: verified Web OTA artifact; do not commit it.

### Task 1: Lock the Selected Motion and Safari Constraints

**Files:**
- Modify: `tests/test_web_copy_contract.py:54-83`

- [ ] **Step 1: Write the failing contract assertions**

Add these assertions to the liquid-glass contract tests:

```python
expected_tokens = (
    "--motion-spring:cubic-bezier(.34,1.56,.64,1)",
    "--surface-pop-duration:.44s",
    "--control-pop-duration:.30s",
    "--lift-card:scale(1.022)",
    "--lift-control:scale(1.012)",
    "--panel-depth-light:rgba(255,255,255,0.72)",
    "--panel-depth-dark:rgba(8,18,42,0.84)",
)
for token in expected_tokens:
    self.assertIn(token, self.page)

self.assertNotIn("translateY(-6px)", self.page)
self.assertNotIn("transition:\n    transform var(--surface-pop-duration) var(--motion-spring),\n    box-shadow", self.page)
self.assertNotIn("backdrop-filter:", self.page)
self.assertNotIn("filter:blur(", self.page)
self.assertNotIn("will-change:transform", self.page)
```

- [ ] **Step 2: Run the focused test and verify RED**

Run:

```bash
python3 -m unittest \
  tests.test_web_copy_contract.WebCopyContractTests.test_prismatic_liquid_glass_tokens_are_preserved \
  tests.test_web_copy_contract.WebCopyContractTests.test_glass_backdrop_layers_are_clipped_to_every_corner
```

Expected: FAIL because the new pop-duration, center-scale, and depth tokens do not exist yet.

### Task 2: Implement Center-Outward Safari-Safe Motion

**Files:**
- Modify: `data/www/index.html:7-70`
- Modify: `data/www/index.html:1100-1425`

- [ ] **Step 1: Replace motion tokens**

Use these exact tokens in `:root`:

```css
--motion-spring:cubic-bezier(.34,1.56,.64,1);
--surface-pop-duration:.44s;
--control-pop-duration:.30s;
--lift-card:scale(1.022);
--lift-control:scale(1.012);
```

- [ ] **Step 2: Make card motion transform-only**

Set the hero/card transition and hover state to:

```css
.hero,
.card{
  transform:scale(1);
  transform-origin:center;
  -webkit-backface-visibility:hidden;
  backface-visibility:hidden;
  transition:transform var(--surface-pop-duration) var(--motion-spring);
}

@media (hover:hover) and (pointer:fine){
  .hero:hover,
  .card:hover{
    transform:var(--lift-card);
  }
}
```

Do not animate the card's `box-shadow`, background, border, or filter properties.

- [ ] **Step 3: Repurpose the decorative pseudo-layer as a static rasterized shadow layer**

Move the cyan/pink corner glow into the material gradient and use `::before` only for the outward-depth shadow:

```css
.hero::before,
.card::before{
  content:"";
  position:absolute;
  inset:10px;
  z-index:-1;
  border-radius:calc(var(--glass-radius) - 6px);
  box-shadow:0 32px 76px rgba(36,61,108,.30);
  opacity:.38;
  transform:scale(.94);
  transition:
    opacity var(--surface-pop-duration) ease,
    transform var(--surface-pop-duration) var(--motion-spring);
  pointer-events:none;
}

@media (hover:hover) and (pointer:fine){
  .hero:hover::before,
  .card:hover::before{
    opacity:.82;
    transform:scale(1);
  }
}
```

Keep the real card shadow static so Safari rasterizes it once.

- [ ] **Step 4: Apply smaller center-outward motion to controls**

Replace control transition durations and hover transforms with:

```css
transition:
  transform var(--control-pop-duration) var(--motion-spring),
  border-color .2s ease,
  background .2s ease,
  opacity .2s ease;

transform:var(--lift-control);
```

Do not add vertical translation.

- [ ] **Step 5: Run the focused tests and verify GREEN**

Run the Task 1 command again.

Expected: both tests PASS.

### Task 3: Increase Background and Glass Hierarchy

**Files:**
- Modify: `data/www/index.html:7-1155`
- Test: `tests/test_web_copy_contract.py`

- [ ] **Step 1: Add explicit dark/light depth tokens**

Add:

```css
:root{
  --panel-depth-dark:rgba(8,18,42,0.84);
  --panel-depth-light:rgba(255,255,255,0.72);
  --glass-rim-cyan:rgba(67,205,255,0.34);
  --glass-rim-pink:rgba(255,94,178,0.27);
}
```

Use `--panel-depth-dark` as the dark material base and override the material base with `--panel-depth-light` inside the light color-scheme media query.

- [ ] **Step 2: Strengthen the page background separation**

Use a deeper neutral center under the cards:

```css
background:
  radial-gradient(circle at 10% 9%, var(--prism-cyan), transparent 30%),
  radial-gradient(circle at 91% 8%, var(--prism-pink), transparent 29%),
  linear-gradient(145deg,var(--bg) 0%,var(--bg-soft) 48%,var(--bg) 100%);
```

Set the light-mode base colors to `--bg:#dceeff` and `--bg-soft:#eee5fb`; preserve the existing dark-mode direction.

- [ ] **Step 3: Build the stronger glass material without blur**

Use the material layer:

```css
.hero::after,
.card::after{
  background:
    linear-gradient(122deg,rgba(255,255,255,.30),transparent 19% 76%,rgba(255,94,178,.11)),
    radial-gradient(circle at 2% 4%,var(--glass-rim-cyan),transparent 35%),
    radial-gradient(circle at 98% 2%,var(--glass-rim-pink),transparent 34%),
    var(--panel);
  border:1px solid var(--glass-edge);
  box-shadow:
    inset 0 2px 0 rgba(255,255,255,.34),
    inset 2px 0 0 rgba(67,205,255,.13),
    inset -2px 0 0 rgba(255,94,178,.11);
}
```

Increase nested-surface opacity enough to distinguish child controls from their parent while keeping their existing dimensions.

- [ ] **Step 4: Verify reduced motion remains complete**

Ensure the reduced-motion block disables both card and pseudo-shadow transforms:

```css
@media (prefers-reduced-motion:reduce){
  .hero:hover,
  .card:hover,
  .hero:hover::before,
  .card:hover::before,
  .runtime-control:hover,
  .group:hover,
  .btn:hover,
  input:hover,
  select:hover{
    transform:none !important;
  }
}
```

- [ ] **Step 5: Run all contract tests**

Run:

```bash
python3 -m unittest discover -s tests -p 'test_*.py'
```

Expected: all tests PASS.

### Task 4: Safari and Firmware Resource Verification

**Files:**
- Verify: `data/www/index.html`
- Generate: `.pio/build/esp32s3/spiffs.bin`

- [ ] **Step 1: Inspect Safari at normal zoom**

Open `data/www/index.html`, move rapidly between large cards, and verify:

- scaling is centered with no vertical drift;
- hover entry and exit do not hitch;
- no rectangular or triangular corner artifacts appear;
- text remains legible during the `1.022` scale.

- [ ] **Step 2: Inspect Safari at enlarged page zoom**

Repeat at enlarged Safari page zoom and verify the same four conditions.

- [ ] **Step 3: Verify mobile layout**

At a `390x844` viewport, verify `document.body.scrollWidth === 390` and `.eq-editor` retains horizontal scrolling.

- [ ] **Step 4: Build SPIFFS**

Run:

```bash
/Users/han/.platformio/penv/bin/pio run -e esp32s3 -t buildfs
```

Expected: SUCCESS and `.pio/build/esp32s3/spiffs.bin` remains within the storage partition.

- [ ] **Step 5: Restore generated dependency drift and run final checks**

Restore `dependencies.lock` to IDF `5.5.4` if PlatformIO changes it, then run:

```bash
rm -rf tests/__pycache__
git diff --check
git diff --exit-code -- dependencies.lock
rg -n "backdrop-filter|filter:blur|will-change:transform" data/www/index.html
```

Expected: no whitespace errors, no dependency drift, and no forbidden Safari properties.

Implementation files already contain pre-existing custom work, so do not commit them automatically. Report the exact changed files and verification results for user review.
