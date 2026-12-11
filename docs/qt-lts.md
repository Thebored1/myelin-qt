# Qt baseline: 6.8 LTS

**Decision: target Qt 6.8 LTS.** Qt 6.12 is the latest LTS, but Myelin stays
on 6.8 unless a concrete need appears.

## The two LTS lines

| | Qt 6.8 LTS | Qt 6.12 LTS |
|---|---|---|
| Status | previous LTS, still maintained | latest LTS |
| Released | 2024 | 30 Sep 2026 |
| Support | to 2029 | longer runway |
| In this tree | installed and verified (6.8.2) | not installed/validated |

Patch numbers move; do not pin a patch in this document. 6.8.x is current as
of December 2026 (the 6.8.10 patch was released around 10 Dec 2026 — medium
confidence on the exact patch, high confidence the 6.8 LTS line is still
maintained).

## Why 6.8

- **Verified, not assumed.** The app, QtPdf/QtPdfWidgets, the FTS and
  paragraph indexes, the perf budgets and the export path all build and run
  against the installed 6.8.2. Moving to 6.12 would require a fresh
  compatibility and licence review for the exact patch.
- **No missing feature.** The editor, PDF selection, anchors, local model and
  publishing use APIs available in 6.8. There is no 6.12-only dependency.
- **LTS support is sufficient.** 6.8 is supported to 2029 and still receives
  patches, so targeting it is not stale. 6.12 being "newer" is not by itself a
  reason to invalidate a working, supported baseline.
- **The upgrade is reversible later.** When 6.8 nears end of support, or a
  required module/API becomes 6.12-only, bump the CMake minimum, run the full
  ctest suite, re-check Qt module licences at the new exact version, and
  update this note.

## Consequences

- `CMakeLists.txt` requires Qt 6.8.
- Code that needs Qt 6.7+ APIs stays guarded by `QT_VERSION` checks (for
  example the Linux parent-death signal in the model server).
- Do not use Qt 6.12-only APIs unless the baseline is deliberately moved.