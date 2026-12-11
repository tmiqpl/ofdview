# Full review remediation Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Close the full review findings and outstanding TODO items with regression tests.

**Architecture:** Keep the existing document/renderer seam. Fix ownership, geometry and identity at the layer which owns the relevant state; preserve the public C ABI.

**Tech Stack:** C++20, Win32, Direct2D, GDI+, pugixml, zlib, CMake, MSVC.

**Spec:** `docs/superpowers/specs/2026-12-11-full-review-fixes-design.md`

## Global Constraints

- Preserve the existing C ABI, architecture, Win32/XP compatibility goal, both backends, and documented choices about unsupported OFD features.
- No new dependencies beyond existing Windows APIs and vendored libraries.
- Do not push or merge automatically.
- Verify Debug and Release with both backends; actual XP runtime testing is external if no XP environment is available.

## Review Focus

- Repeated images from one artwork and same resource ID from independent packages must retain correct bytes and share storage.
- Four pages with local sizes different from default must retain measured dimensions after layout eviction and update offsets.
- Navigation by wheel or key must update the active page, but explicit navigation must remain predictable.
- A placed mask and an outlined glyph must follow their artwork's scale and resource indexes exactly.
- A filtered test command that runs no tests must not report success.

## Task 1: Resource ownership and identity

**Files:** `src/ofd/display_list.hpp/.cpp`, `src/ofd/layout_internal.hpp`, `src/ofd/page_layout.cpp`, `src/ofd/paint_page.cpp`, `src/doc/doc_core.hpp/.cpp`, `src/view/view_internal.hpp/.cpp`, `src/api/ofd_doc_api.cpp`, `src/render/gdiplus/gdiplus_images.hpp/.cpp`, file reading helpers, `tests/test_signature.cpp`, `tests/test_doc_api.cpp`, `tests/test_gdiplus_image.cpp`.

- [ ] RED: repeated `append_transformed` of one 4 KiB image has the same payload storage; separate packages' image requests decode distinct pictures. Prior page snapshots outlive eviction and use shared storage. Test ordinary resource ownership, not resource exhaustion.
- [ ] GREEN: introduce immutable reference-counted encoded payloads with read-only `size`, `empty`, `data`, `operator[]`, and `span` access; preserve existing aggregate construction. Namespace resource keys in nested packages. Hold page snapshots rather than copying whole lists. Retain GDI+ backing stream or decode into an independent bitmap. Centralize defensive file-size and resource accounting checks.
- [x] Verify focused tests and full Debug suite; record evidence.

## Task 2: Geometry and navigation

**Files:** `src/doc/doc_core.*`, `src/view/view.*`, `tests/test_doc_api.cpp`, `tests/test_view_input.cpp`.

- [ ] RED: measure four 200 mm pages under a 297 mm document default, evict their layouts, confirm measured page height remains 200 mm. Scroll into page two, assert `current_page==1` and one page-change event. Check offset recomputation, wheel page scrolling and dialog key handling.
- [ ] GREEN: persist measured geometry separately, recompute positions when dimensions learned, distinguish explicit selection from passive scrolling, and synchronize events. Respect wheel settings and zoom.
- [x] Verify focused tests and full Debug suite.

## Task 3: Rendering correctness

**Files:** `src/ofd/display_list.cpp`, `src/render/gradient_raster.cpp`, both canvas/font implementations, `src/ofd/resources.*`, `src/ofd/page_layout.cpp`, `src/ofd/paint_page.cpp`, relevant rendering/resource tests.

- [ ] RED: place a masked image after three target images (`mask_index==4`); a 2 DIP stroke at scale 2 has final width 4 DIP for text and paths. Add nonconcentric radial repeat/reflect phase cases, short-stop pad endpoint case, page-space glyph ramps, distinct same-sized font files, cross-table palette, PageRes and fallback diagnostics.
- [ ] GREEN: fix placement indexes and scale; select geometrically valid radial roots; explicitly preserve pad endpoint colors; use page-space paint for gradient glyph outlines; compare identity for font payloads, resolve colors after tables are merged, load page-local resources, carry renderer diagnostics.
- [x] Verify focused tests and full Debug suite.

## Task 4: API and lifecycle

**Files:** `src/api/*_api.cpp`, `src/view/view.cpp`, `src/render/system_module.cpp`, `src/render/d2d/*`, `src/render/gdiplus/*`, `include/ofdview/*`, `demo/main.cpp`, `tests/test_doc_api.cpp`, `tests/test_view_input.cpp`, `tests/test_demo_smoke.cpp`.

- [ ] RED: negative stride refused without changing caller structure; successful calls clear the prior error; frame failure does not leave stale state; invalid demo page arguments rejected. Pin COM balance and existing callback/reentrancy behavior.
- [ ] GREEN: consistent validation/status, RAII for paint/frame state, correct error lifecycle, explicit COM ownership, no allocating noexcept boundary, strict page argument parsing.
- [x] Verify focused tests and full Debug suite.

## Task 5: Performance and XP

**Files:** both canvas/backends, `include/ofdview/ofdview.hpp`, `tests/test_d2d_canvas.cpp`, `tests/test_gdiplus_canvas.cpp`, `tests/test_backend.cpp`, `tests/test_export.cpp`.

- [ ] RED: rectangle clip and rotated clip retain pixel boundaries, frame recreation/failure, group scratch reuse, PNG writer density and backend compatibility.
- [ ] GREEN: axis-aligned clip stack, group ink/visible extent and reusable scratch, consistent surface destruction and recovery, use GDI+ PNG encoding when WIC unavailable. Keep XP load contract.
- [x] Verify focused tests and full Debug suite.

## Task 6: Build, docs and release verification

**Files:** `CMakeLists.txt`, `Directory.Build.props`, `tests/test_framework.hpp`, `tests/main.cpp`, `tests/test_no_d3d_imports.cpp`, `README*.md`, `docs/ofd-semantics*.md`, `TODO.md`.

- [ ] RED: empty test filter returns nonzero, /MD build has appropriately scoped CRT tests, all test files in target, skips/failures counted accurately.
- [ ] GREEN: fix harness/build policy, reconcile documentation and only close verified TODO entries.
- [x] Verify the final working tree in Debug and Release with both backends and `git diff --check`.

## Implementation status

The remediation is on `fix/full-code-review`. The bounded file reader, shared payloads/layouts, page geometry and navigation, renderer correctness, ABI-preserving lifecycle corrections, rectangle clipping, GDI+ layer pooling, WIC-independent PNG output, and test/build fixes have been implemented. Regression tests cover the primary failures; exact seal threshold coverage and comprehensive font-dependent group bounds remain open in `TODO.md`.

Final Win32 CTest: Debug `/MT` 2/2 (820 Direct2D-entry cases and 697 GDI+ entry cases), Release `/MT` 2/2 (819 and 697, one additional runtime skip), Release `/MD` 2/2. `git diff --check` exited zero. The historical Direct2D flake cannot be diagnosed from the missing original log. Real XP execution has not been verified; PE import tests and the GDI+ encoder test are not a substitute.
