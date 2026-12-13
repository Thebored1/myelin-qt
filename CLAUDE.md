# Myelin Notes — project rules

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
  ~2 ms / scroll+paint ~1.5 ms / drag ~0.6 ms / crop text drag ~0.7 ms, block extraction ~10 ms/page.
- PDF geometry comes from pdfium (third_party/pdfium, dlopen'd, see
  src/pdfiumlib.h); QtPdf page text stays the offset authority. Never get
  geometry through QPdfDocument::getSelection*: each call re-parses the page.
- Search queries never run on the GUI thread (reader thread, latest query
  wins via sqlite3_interrupt). Long text sources are indexed in ~3000-char
  sections: big FTS5 rows make ranking/snippets slow.
