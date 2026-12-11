# Internal naming cleanup

Clarify misleading names and distinguish similarly named modules where their layers do different jobs. Adopt semantic renames in first-party source, demo and tests, not a blanket style rewrite. Short names that already read clearly in scope and names that mirror OFD XML stay unchanged. Keep public C/C++ declarations, include paths, DLL exports, CLI flags, behavior and test coverage unchanged. Historical reports and plans keep their original names as dated records; update live build references and documentation.

Examples: extraction of visible seal artwork is not signature validation; an archive entry path is not a vector drawing path; a GDI+ render surface can need rebuilding without a hardware device being lost. Prefer names that say what callers can rely on, including ownership where a display list can be borrowed or retained.

We chose this semantic cleanup over sweeping style renames or public API renames. The former would add review noise with no gain in meaning; the latter would require users to migrate.
