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
