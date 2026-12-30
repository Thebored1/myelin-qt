# Myelin — project rules

## Fundamentals are mandatory

Read [`docs/fundamentals.md`](docs/fundamentals.md) before changing a surface,
data format, worker, storage path or UI primitive. The `fundamentals` ctest
guards them mechanically (`tests/fundamentals_test.cpp`).

Key universal rules:
- **Local Version History on every editable surface.** Any new surface that
  changes persisted work must integrate `HistoryStore` + `HistoryDialog`:
  persistent revisions/cursor/redo across restarts, non-destructive restore,
  user-controlled deletion (no automatic pruning), configurable warning limit
  notification, and restart tests. A surface without persistent history is
  incomplete.
- **Never flatten editable content.** Source identity/region, text, vector
  geometry, visual data+recipe and groups stay structured; flattening belongs
  to export only.
- **Persisted models are schema-versioned.** Every persisted/exported model carries `schema_version`; upgrades are pure `N -> N+1` steps validated at load/save/import/export with golden old-version fixtures; derived warnings are computed, never persisted as authoritative fields.
- **Curated presentation is explicit; history is private.** Reader-visible
  stages and alternatives are named, native, content-addressed Work data
  outside `history.sqlite` and survive history deletion. Never auto-publish
  raw undo history; exports include only curated show-in-process material
  plus native construction.
- **Speed is enforced** (see budget rules below): every new hot path gets a
  `perf-bench` metric; never raise a budget.
- **Source bytes are immutable, identity is SHA-256**, verification is never
  fuzzy, local data is offline/private, writes are atomic, workers never block
  the GUI, and only allowed LGPL Qt modules on the Qt 6.8 baseline are used.
- **One window.** Every dialog, question and source view opens through
  `InWindow` (`src/inwindow.h`), never as a window of its own; only the
  system's file chooser is separate.
- When a new fundamental is established: add it to `docs/fundamentals.md`,
  add it to this file if it constrains every change, and add an enforcement
  check to `tests/fundamentals_test.cpp` where possible.

## Performance is the key requirement

Before any design or implementation decision, ask: **is this the most
performant way to do it?** Pick the fastest reasonable approach, and say why
when there is a trade-off.

In practice:
- Never do whole-file work (hashing, reading, text extraction) on a hot path
  (cursor moves, note/source switches, mouse moves, paints). Cache it, keyed on
  something cheap to check (size + mtime), and do it once.
- Never do O(n) or worse per mouse move or per paint when it can be computed
  once and reused (e.g. PDF page layout).
- No Qt stylesheets (`setStyleSheet`): they slow every widget's painting. Use
  `QPalette` + the custom `QProxyStyle` in `src/theme.cpp`.
- Measure before and after changes that could affect responsiveness (note
  switch, typing, scrolling, PDF selection) and report the numbers.

## Performance budgets are enforced

`tests/perf_bench.cpp` runs the real app offscreen and fails if any hot path
exceeds its budget. Run it after every change, before calling work done:

```
cmake --build build && (cd build && ctest --output-on-failure)
```

- Never raise a budget to make a change pass. Make the change faster, or
  stop and tell the user what it costs and why.
- A new feature that adds a hot path (something run per keystroke, cursor
  move, mouse move, paint or switch) gets a new metric and budget in the
  benchmark in the same change.
- Current baseline (dev machine, offscreen): note switch ~45 ms with a 15 MB
  PDF (note text painted ~2 ms after a tap; sources load on the next
  pass), 35 KB formatted note render ~40 ms, cursor into another paragraph
  ~4.5 ms (re-renders only the two paragraphs; was ~700 ms), full render ~0.9 ms, cursor move on anchor line ~0.06 ms, keystroke
  ~0.15 ms, PDF drag ~4 ms per frame, Ctrl+K search ~0 ms GUI cost and
  ~4 ms keystroke-to-results, Ctrl+F note keystroke ~1.5 ms / PDF ~0.01 ms GUI cost (pages scanned on the find thread) and ~0.8 ms to the first match, activity bar update ~0.1 ms, note editor resize re-wrap ~6 ms / sideways block scroll ~1.5 ms, liquid view (1k blocks) load ~3 ms / resize
  ~2 ms / scroll+paint ~1.5 ms / drag ~0.6 ms / crop text drag ~0.7 ms, block extraction ~10 ms/page,
  OCR page layout refine ~1.5 ms (dense 1.3k-word page), liquid formula
  page arrival ~0.2 ms / formula crop text ~0.2 ms / scroll+paint with
  formula layer ~0.5 ms, formulas set as type: page of them re-set in view
  ~4 ms / resize ~3 ms / scroll+paint ~2 ms.
- PDF geometry comes from pdfium (third_party/pdfium, dlopen'd, see
  src/pdfiumlib.h); QtPdf page text stays the offset authority. Never get
  geometry through QPdfDocument::getSelection*: each call re-parses the page.
  Render a page region (crops, lightbox, copy region) with
  `Pdfium::renderRegion`, never QtPdf's `setScaledClipRect`: it shows the
  wrong region of scanned pages at small scales.
- Formula recognition (ONNX Runtime, dlopen'd; models pinned by SHA-256 in
  `resources/formula-models.json`) runs only on the FormulaIndex worker,
  visible Liquid pages first, results stored per page in formula.sqlite.
  Models must be permissively licensed: never an AGPL detector.
- Search queries never run on the GUI thread (reader thread, latest query
  wins via sqlite3_interrupt). Long text sources are indexed in ~3000-char
  sections: big FTS5 rows make ranking/snippets slow.
