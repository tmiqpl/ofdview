# Full review remediation

## Intent and constraints

Resolve the 2026-12-11 full-checkout review, including the outstanding TODO entries. Preserve the existing C ABI, architecture, Win32/XP compatibility goal, both backends, and documented choices about unsupported OFD features. No new dependencies beyond existing Windows APIs and vendored libraries. Work in six independently verified batches; do not push or merge automatically. Verify Debug and Release with both backends; actual XP runtime testing is external if no XP environment is available.

## Approaches

- Local fixes only can address short API defects, but cannot cure repeated graph/resource copies or the unstable page-size cache.
- Rewrite of the rendering/document architecture is unnecessary and would risk the existing pixel contracts.
- Selected: incremental changes at existing boundaries, keeping immutable resources and layouts alive across consumers, giving resources stable identities and separating geometry metadata from the evictable layout cache. Preserve public handles and calling conventions. Pin each visible behavior with a regression, and test both backends.

## Batches

1. Resource ownership and identity: immutable image/font payloads, shared page snapshots, seal placement references, unique package-scoped image cache keys, GDI+ image/stream lifetime, checked file sizes and bounded cumulative resource use. Test ordinary repeated art and independent resource namespaces.
2. Page geometry and navigation: remember measured dimensions independent of layout lifetime, synchronize active visible page and scroll, remeasure offsets when new geometry is learned, support wheel page units and dialog keys. Keep explicit navigation and fit coherent.
3. Rendering: remap mask indexes, consistent stroke scaling, correct radial roots and clamped axial end colors, page-space gradient text, true font file identity, cross-resource color resolution and PageRes, meaningful fallback reporting. Preserve normal document rendering.
4. API and lifecycle: uniform status policy, stride validation, exception-safe frame/paint scopes, recoverable errors, COM and GDI+ ownership; reject invalid CLI page arguments. Maintain public ABI and idempotence contracts.
5. Performance and compatibility: rect clip fast path with correct stack unwinding, group scratch lifetime and bounded allocation, native GDI+ PNG encoder fallback for XP, retain output DPI. Verify compatibility contracts without overstating actual XP execution.
6. Tests/build/docs: fail empty test filters, honor /MD option, detect unlisted test files, accurate skip/failure reporting, document new behaviors and reconcile TODO entries with verified evidence.

## Success

Each completed item has a targeted regression and passing suite. Report explicitly any item not yet addressed or environment-dependent behavior that cannot be verified; do not mark it complete based only on inspection.
