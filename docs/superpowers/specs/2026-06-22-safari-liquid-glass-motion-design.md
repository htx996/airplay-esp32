# Safari Liquid Glass Motion Design

## Objective

Improve the AirPlay configuration portal's card interaction and visual depth without changing its layout, content, APIs, or runtime behavior. The selected direction is C: cards pop outward from their center with an obvious elastic response.

## Motion

- Large cards and the hero scale from their center to `1.022` on hover.
- Cards do not translate vertically or horizontally.
- The scale transition lasts `440ms` and uses an overshooting spring curve.
- The moving card does not animate `box-shadow`. A separate rounded shadow layer changes only `opacity` and `transform`, keeping Safari on a compositor-friendly path.
- Nested controls retain a smaller outward response so the page does not become visually unstable.
- Hover effects remain limited to `@media (hover:hover) and (pointer:fine)`.
- `prefers-reduced-motion` disables scaling and shadow motion.

## Glass Depth

- Increase separation between the page background and panel surfaces in both light and dark modes.
- Use layered translucent gradients for the panel body, a white top highlight, a cyan left refraction edge, and a pink right refraction edge.
- Increase panel edge contrast and use a restrained static ambient shadow.
- Preserve the prismatic cyan and pink background lighting while making the central content area less washed out.
- Nested cards and inputs use a lighter material tier than their parent card so hierarchy remains visible.

## Safari Constraints

- Do not use `backdrop-filter`.
- Do not use `filter: blur()` on rounded or animated surfaces.
- Do not scale elements that animate a large `box-shadow`.
- Do not use persistent `will-change` declarations.
- Keep all rounded material layers clipped with `border-radius`, `overflow`, `background-clip`, and the existing explicit clip path.

## Scope

- Modify CSS in `data/www/index.html` only, plus focused contract tests.
- Do not change HTML layout, copy, JavaScript behavior, backend APIs, NVS settings, or firmware logic.
- Preserve light mode, dark mode, mobile layout, keyboard focus indicators, disabled states, and reduced-motion behavior.

## Verification

- Add contract coverage for center-only scaling, compositor-only shadow motion, and forbidden Safari filter properties.
- Run the complete Python contract test suite.
- Inspect hover behavior in Safari at normal and enlarged page zoom.
- Verify desktop and mobile layouts have no horizontal overflow.
- Build the `esp32s3` SPIFFS image and restore any generated `dependencies.lock` drift.
- Run `git diff --check`.
