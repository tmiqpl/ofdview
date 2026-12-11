# Direct2D on Windows 7 SP1

**Baseline:** Win32, Windows 7 SP1 without the Platform Update (KB2670838). The actual backend must be Direct2D for a normal Windows 7 installation with both Direct2D and DirectWrite available. Do not change the C ABI, the Direct2D 1.0 render targets, the GDI+ backend or its policy when the required DLLs are missing.

Dynamic loading already uses the right DLLs and the render targets already use the Direct2D 1.0 API. The blocker is the unconditional `IDWriteFactory5` in the font provider. Asking for this interface fails before a window or WIC target is created.

## Approach

- **Chosen:** Require only the base `IDWriteFactory`. Use base DirectWrite file/collection/face APIs for in-memory embedded fonts on all systems. Keep `IDWriteFactory2` fallback and its scale when it is available; otherwise take the covered face from a base `IDWriteTextLayout` using the system fallback. OFD remains responsible for glyph positioning and written advances in both cases.
- **Rejected:** Keep `IDWriteFactory5` and add another complete embedded-font provider only for older systems. This duplicates ownership and exact-file cache logic for the same job.
- **Rejected:** Accept a GDI+ fallback on Win7 or require KB2670838. Neither meets the baseline (and the update does not provide Factory5).

## Acceptance

On the current machine, reject newer factory interface IDs at the DirectWrite boundary without replacing the installed DLLs. Verify explicit Direct2D selection, an HWND frame, a WIC page with text and an image, embedded exact-file glyphs and fallback for missing characters. Run Win32 Debug and Release CTest entries, the PE checks and an explicit Direct2D PNG smoke test. Simulated interface absence is not execution on Windows 7; actual Win7 SP1 runtime validation remains pending.
