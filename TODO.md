# Follow-ups

This list tracks work that still needs evidence or implementation. Intentional format and UI limitations are in the README.

## Verify running on actual Windows XP

The Win32 static-runtime build checks its PE version and imports. PNG export now also has a GDI+ encoder, tested independently of WIC with pixel density checks. Neither test runs the executable on Windows XP; verify that separately on an XP VM before treating it as a tested deployment platform.

## Verify Direct2D on actual Windows 7 SP1 (without KB2670838)

The simulated baseline tests on newer Windows refuse newer DirectWrite interfaces and exercise the real base interfaces, including HWND paint, embedded fonts, glyph fallback, and PNG export. On an actual Windows 7 SP1 machine, repeat the README's window and export checks and confirm the reported backend is `direct2d`, not `gdiplus`.

## Historical Direct2D test flake

Two runs failed just after a rebuild on 2026-12-09; their diagnostic logs were overwritten and no root cause is known. The demo smoke tests now use attempt-local stderr paths, removing a known cross-process conflict. If a failure recurs, save `build-x86/Testing/Temporary/LastTest.log` before retrying. Do not mark the original flake resolved solely on the strength of later passing runs.

## GDI+ group bounds when font-dependent

Group scratch surfaces now survive across frames and have a total budget. Image/path groups use conservative ink bounds; groups containing text still fall back to the visible clip because the actual bound depends on font selection. A tighter text bound can be computed from shaped glyph outlines if profiling justifies that work. Tests exercise both the group-budget refusal and the backend's separate surface resize/recovery path.

## Seal resource budget coverage

Seal candidate and document-wide artwork budgets bound scanning and retained compressed artwork; placed operations and decoded raster memory have separate limits. The historical tests cover noisy signatures and repeated placements, not every precise threshold. Add focused limit-boundary checks as the format fixtures evolve.

## Resolved in the full review pass

- Direct2D uses axis-aligned clip primitives for rectangles that remain axis-aligned, and still uses masked layers for other geometry. The document and control export equivalence case now tests this path.
- GDI+ group surfaces are reused and bounded, and release their graphics before the backing bitmap. The backend tests cover a zero-area client, an oversized surface refusal and recovery.
- GDI+ PNG export does not require WIC; the `pHYs` tests check the density for both encoders.
- Font fallback applies DirectWrite's scale, or a GDI+ ascent estimate when both faces are available, without rescaling written advances.
- COM references are balanced with their factory or encoder lifetime; a fresh thread test checks that it can enter another apartment after closing and shutting down the document API.
- New frames and exports no longer reuse a stale failure string. The retry test checks that a successful frame clears the preceding frame error.
- GDI+ axial pad endpoints are sampled over the painted region; a transition near either endpoint cannot substitute the entire pad color.
- The GDI+ embedded-font repaint test now repeats the render on the same backend; a fresh backend would test system font re-registration rather than reuse.

Earlier review rationale is retained in `docs/reviews/2026-12-09-codebase-review.md` and the corresponding design and plan files.
