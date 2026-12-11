# Internal naming cleanup implementation plan

> **For agentic workers:** Execute the batches in order, preserving behavior and using the existing tests as characterization tests.

**Goal:** Clarify misleading or ambiguous internal file and function names.

**Architecture:** The existing OFD schema, package, document, graphics and UI layers stay in place. Use explicit names where similarly named entry points differ in responsibility or ownership.

**Tech Stack:** C++20, MSVC, CMake, in-repo CTest harness.

**Spec:** `docs/superpowers/specs/2026-12-11-internal-naming-design.md`

## Global constraints

Keep public C/C++ declarations, include paths, DLL exports, CLI flags, behavior and test coverage unchanged. Preserve dated reports and plans. Limit changes to first-party source, build references, tests and current explanatory docs.

## Review focus

Retained display-list ownership vs borrowed references; GDI+ recovery without a lost hardware device; visible seals vs signature validation; drawing paths vs ZIP entry paths; page-export tests vs DLL-export and PE-compatibility tests. The existing render/export, navigation, seal and PE suites cover these boundaries.

## Task 1: Name files after their contents

- [x] Establish a passing Win32 baseline. Move `ofd/signature.*` to `ofd/seal_artwork.*`, `ofd/path.hpp` to `ofd/package_paths.hpp`, `ofd/schema/read.*` to `ofd/schema/xml_reader.*`, `doc/outline.*` to `doc/outline_index.*`, `view/view.cpp` and `view_internal.hpp` to `view/view_core.*`, and `api/ofdview_api.cpp` to `api/ofd_view_api.cpp`.
- [x] Rename `test_signature` → `test_seal_artwork`, `test_schema_read` → `test_schema_xml_reader`, `test_no_d3d_imports` → `test_pe_compatibility`, `test_exports` → `test_dll_exports`, and `test_export` → `test_page_export`. Update all current includes, CMake source lists and docs, without changing test case selectors.

## Task 2: Clarify internal call sites

- [x] Distinguish `extract_seal_stamps`, `resolve_package_entry`, `package_entry_directory`, and `Package::load_document_metadata` from unrelated reading and path operations.
- [x] Name the render factory `create_backend`, the failure predicate `needs_surface_recreation` and the action `recreate_surface_after_failure`; use `register_embedded_font` for the font-library operation (distinct from looking up an already registered face).
- [x] Use `borrow_page_display_list` and `retain_page_display_list` consistently in `DocCore` and `ViewCore`; make the document API helper `display_list_for_page` and its render operation `render_page_to_surface`. Clarify demo names for command dispatch, message handling, tree lookup and the zero-based export page parser.

## Task 3: Verify behavior and scope

- [x] Verify old active names are gone, public headers and export symbol list unchanged, and diff is rename-only except for explanatory text. Run fresh Win32 Debug and Release builds, both CTest entries, and `git diff --check`. Leave changes uncommitted unless requested.

**Evidence:** Win32 Debug and Release each passed both CTest entries (2/2). Release had one runtime skip for the existing GDI+ nameless-font case. Verified 15 file renames and 19 identifier renames, identical C++ tokens after normalizing the names and non-semantic ordering/formatting, no changes to the public headers or DLL export entries, and no whitespace errors.
