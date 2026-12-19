# Myelin Fundamentals

These are the non-negotiable product and engineering constraints of Myelin
Notes. They are not feature wishlists: every new feature, data format, surface
or background worker must preserve them. When a new fundamental is discovered,
add it here, update `CLAUDE.md` if it must constrain every future change, and
add an enforcement check to `tests/fundamentals_test.cpp` where practical.

The `fundamentals` ctest runs static source audits and behavioral checks for
most of these rules. Existing feature suites (`perf-bench`, `semantic-test`,
`selection-test`, `format-test`, `regression-test`) cover the deeper behavior.

---

## 1. Local Version History is mandatory on every editable surface

Every surface that changes persisted work must keep a **persistent local
revision history** in `AppDataLocation/history.sqlite`:

- notes (`kind = "note"`, scope = note id)
- canvas works (`kind = "canvas"`, scope = canvas id)
- PDF marks (`kind = "marks"`, scope = document SHA-256 hex)

What this means for every new surface:

1. Every committed change creates a revision (content-addressed,
   zlib-compressed snapshot; identical snapshots deduplicate).
2. The current revision cursor **and redo stack persist across restarts**.
3. `Ctrl+Z` / `Ctrl+Y` / `Ctrl+Shift+Z` operate on the persistent history, not
   a session-only stack.
4. A **History** control is visible in the surface header: revisions are
   viewable with preview, **restore** is non-destructive (creates a new
   revision), and the user can delete history themselves.
5. There is **no automatic pruning and no hard budget**. History has a
   configurable warning threshold (default 50 MB) with a one-time notification
   when it grows large. The user manages deletion (older than N days for one
   surface or all work, or delete all history for a surface). Deleting history
   never changes live work.
6. Opening a surface reconciles the live file with the stored cursor; a newer
   live state (e.g. after a crash) is recorded as a recovered revision.
7. New history integrations get restart/reconcile tests like the existing
   note/canvas/PDF mark ones.

**Enforcement:** `HistoryStore`, `HistoryDialog`, per-surface history files
(`mainwindow_history.cpp`, `canvaswidget_history.cpp`,
`pdfselectionview_history.cpp`), `regression-test` persistence tests, and
`fundamentals-test` surface wiring checks.

---

## 2. Speed is a feature; performance budgets are enforced

Performance is the primary product requirement. Every hot path must feel
instant and regressions fail the build.

- Never do whole-file work (hashing, reading, text extraction) on a hot path
  (cursor moves, note/source switches, mouse moves, paints). Cache keyed by a
  cheap check (size + mtime), and do it once.
- Never do O(n) or worse per mouse move or paint when it can be cached/reused
  (e.g. PDF page layout, embedded visual layouts).
- No Qt stylesheets (`setStyleSheet`/`.qss`): they slow every widget's paint.
  Use `QPalette` + the custom `QProxyStyle` in `src/theme.cpp` and the design
  tokens in `src/theme.h`.
- `tests/perf_bench.cpp` runs the real app offscreen and fails if any hot path
  exceeds its budget. Run `cmake --build build && (cd build && ctest
  --output-on-failure)` after every change.
- Never raise a budget to make a change pass. Make the change faster or stop
  and report the cost.
- A new feature that adds a hot path (run per keystroke, cursor move, mouse
  move, paint or switch) must add a metric + budget to `perf-bench` in the
  same change.
- Background work must not block the GUI: index/model/search/extraction run on
  workers, latest query wins (`sqlite3_interrupt`), workers stop cooperatively
  (no `QThread::terminate()`).
- PDF geometry comes from pdfium (`third_party/pdfium`, `dlopen`'d); QtPdf
  page text remains the offset authority. Never get geometry through
  `QPdfDocument::getSelection*` on a hot path (it re-parses the page).
- Route views record intended framing (world frame, reference aspect, target
  object IDs) plus separate frame and scene signatures. Broken frames (target
  moved/resized/removed or Source revision incompatible) block export until
  reframed. Scene-content changes (text, colour, crop, visual data/recipe,
  links, groups) retain the existing camera and require explicit author
  acknowledgement; they never silently reroute or force routine reframing.
  Viewport aspect changes fit the intended frame.

**Enforcement:** `perf-bench` ctest, `MYELIN_PERF_SCALE` only scales budgets on
slow CI machines, and `fundamentals-test` checks the benchmark gate exists and
that no stylesheet shortcuts are present.

---

## 3. Never flatten editable content; export is the only flattening point

Native creation must stay editable and structured:

- **Note** → Markdown source + linked anchors; no baked images.
- **Detail/source** → source identity + page + crop region + transformation
  (mask, opacity, grayscale); the source bytes are rendered live.
- **Label/callout** → real text (+ numbered badge), never a rasterized label.
- **Shape/connector** → vector geometry/relationships.
- **Structured visual** → data + visual recipe rendered live
  (timeline/matrix/radar/map/relations), never an arbitrary pasted bitmap.
  Calculations (proportions, value scaling, colours, label geometry) live in
  one C++ display-list layer serialized for the exported reader; the web
  reader paints that list rather than reimplementing chart math.
- **Group** → objects + relationships (`CanvasGroup` + link ids).
- **Liquid blocks/anchor quotes** → exact source text slices + page offsets.

Creating something in Myelin must never produce a flattened PNG that is then
placed back onto the canvas or into a note. Flattening happens only during
explicit export. Deleting/restoring history or reopening the app must keep the
editable representation intact.

**Enforcement:** `semantic-test`/`regression-test` canvas and anchor
round-trips (source/mask/grayscale, real text callouts, vector shapes, visual
data+recipe, groups), plus a fundamentals source/wiring check that canvas
objects stay native.

---

## 4. Source bytes are immutable; identity is content-addressed

- Attached sources are copied privately into the work's own folder and made
  read-only; the original file is never edited.
- A source's identity is its SHA-256 bytes, not its path or filename. Marks
  are keyed by SHA; exported anchors name the hash of **the copy the author
  used**.
- Paths are locator hints only. A changed file fails the hash rung and goes
  through the verification ladder.
- Licence/bundling decisions are per file/location; a CC BY preprint never
  makes a publisher PDF bundleable.
- Canvas source objects and the canvas source manifest record three distinct
  things: the private-copy bytes hash (`source_sha256`), the Source-library
  document identity (`source_id`: the existing `SourceInfo.id` when known,
  otherwise the deterministic content-addressed `sha256:<hex>` identity), and
  its immutable revision (`source_revision`). Importing identical bytes into a
  canvas deduplicates the private copy by revision hash; subsequent copies
  inherit the known `SourceInfo` identity binding. Export/compare/process
  verification recalculates the actual bytes (never the size/mtime metadata
  cache); replaced or missing bytes block export loudly, old curated stages
  cannot silently resolve against changed bytes, and verification failure is
  surfaced inside the Canvas (persistent warning banner) rather than only
  logs/export errors.
- Evidence identity is separate from presentation. `CanvasLink` may carry an
  existing note anchor ID or a visual-region locator bound to the Source
  revision; whole-object links are explicitly loose associations and are never
  presented or exported as verified support. Anchor evidence is verified by
  `AnchorResolver` against the placed revision's actual page text at the exact
  recorded offsets (a matching hash plus unchecked offsets is rejected), and
  export carries the resolved page/start/end/block/quote locator. Following an
  evidence link opens the exact span/region in the Source surface; camera
  framing lives in `CanvasView`, not in the evidence claim.
- Canvas export fails loudly if a source file/page is missing, unreadable or
  cannot be rendered; it never degrades to a placeholder and returns success.

**Enforcement:** `semantic-test`/`regression-test` source copy/hash tests and
fundamentals private-copy checks (read-only copies, original edits do not
change copies); Canvas manifest/export verification tests in `regression-test`.

---

## 5. Verification is never a fuzzy guess

- A position without its quote is a guess. Every anchor locator checks the
  exact characters first: block span + intra-block offsets, then page offsets,
  then exact search; never a fuzzy match.
- Resolution states are explicit: `verified` (hash matches and quote at
  offsets), `relocated`, `ambiguous`, `broken`. Ambiguous/broken are not
  placed; status colours are visible in the source pane.
- Lazy migration keeps anchor IDs stable; split pieces share the ID; deleting
  another quote shifts nothing.
- Export only attaches `verified_at_export` geometry when the quote is at its
  offsets in the author's copy; `verify.py` follows the same ladder and labels
  exactly what it proved (including engine-difference caveats).

**Enforcement:** `tests/semantic_test.cpp` anchor ladder/migration tests,
`resources/verify.py`, and fundamentals Anchor JSON field checks.

---

## 6. Offline and private by default

- All work lives locally: notes/canvases as JSON, indexes and history in
  SQLite under `AppDataLocation`. No cloud service, account, telemetry or
  analytics.
- Search indexing, block extraction and the local paragraph model run on this
  machine. `llama-server` listens on `127.0.0.1` only; the model hash is pinned
  and verified before launch.
- Network requests happen only on explicit user actions (arXiv/DOI/OpenAlex
  paper lookup, opening a support link, fetching a published paper in the
  exported reader). They send no account, email or user identifier (client
  name `MyelinNotes/0.1`) and respect source licences.
- Local history is local SQLite; it never leaves the machine.

**Enforcement:** network-manager source audit in `fundamentals-test` (only
`paperfetch.cpp` and local `paragraphindex.cpp` create network managers; user
agent literal present), `network-dialog-test`, and README/docs privacy notes.

---

## 7. Background work never blocks the GUI; workers stop cooperatively

- Search queries run on a reader thread (latest generation wins via
  `sqlite3_interrupt`); indexing/extraction run on worker threads.
- Block extraction, paragraph embedding/model management, history snapshot
  work and PDF flattening are off the paint/typing path where expensive.
- Workers check stop/interruption flags between pages/sections; no
  `QThread::terminate()` for in-process index workers; child model servers are
  stopped and cleaned up on shutdown.

**Enforcement:** shutdown timing in `regression-test`, `tests/perf_bench.cpp`,
and fundamentals static check that forbidden `QThread::terminate()` calls are
absent.

---

## 8. Crash-safe local persistence

- User data files (notes, canvases, document metadata) are written atomically
  with `QSaveFile`; SQLite stores use WAL and transactions.
- Corrupt/unreadable JSON records are skipped with a warning and never
  silently overwritten; valid records remain loadable.
- Deleting work/source copies is explicit; orphaned derived data is garbage
  collected on a background worker.
- History records are committed atomically with their cursor; opening a
  surface reconciles live state with the cursor (recovered state becomes a new
  revision).

**Enforcement:** fundamentals static check for `QSaveFile` in every JSON store
and WAL in SQLite stores; `regression-test` corrupt-record and history
reopen tests.

---

## 9. Deterministic, content-addressed data

- Block IDs and history blobs are deterministic SHA-256 content addresses over
  canonical, length-prefixed encodings; recipe versions are independent
  (text vs visual/parser changes do not churn unrelated IDs).
- Re-ingesting identical bytes/recipes is idempotent (`INSERT OR IGNORE`).
- Hash iteration order must never affect extracted output/order; blocks and
  visual groups are ordered deterministically.
- Stable anchor IDs are independent of other anchors; old numbered links are
  upgraded once.

**Enforcement:** golden block-ID values in `regression-test`, deterministic
hash-seed extraction check in `semantic-test`, and `fundamentals-test`
canonical-id checks.

---

## 10. Licensing and Qt baseline

- Target **Qt 6.8 LTS** (documented in `docs/qt-lts.md`); no 6.12-only API
  unless the baseline is deliberately moved with a review.
- Only LGPLv3 Qt modules: Core, Gui, Widgets, Pdf, PdfWidgets, Network
  (plus Qt Test for tests only). No GPL-only modules (Qt Charts, Qt Data
  Visualization, Qt Virtual Keyboard, Qt WebEngine, ...). Qt is linked
  dynamically.
- External libraries keep their notices in `LICENSE-THIRD-PARTY`
  (md4c MIT, zlib, SQLite public domain, pdfium BSD-3/Apache-2.0, Harrier
  model/llama.cpp MIT, bundled font OFL).
- PDFium is loaded at runtime, not linked (it carries its own FreeType).

**Enforcement:** `fundamentals-test` CMake Qt component audit + required Qt
version/docs check + LICENSE-THIRD-PARTY presence.

---

## 11. Theme and visual discipline

- One dark design-token palette in `src/theme.h`; approachable controls and
  readable typography.
- Use `QPalette` + the custom `QProxyStyle` (`src/theme.cpp`) for widget
  styling and `Theme::tint/framePane/roundCorners` for pane surfaces.
- **No Qt stylesheets** anywhere in `src/` and no `.qss` files.
- Notes and Liquid share the reading-column measure/faces; code uses the
  bundled JetBrains Mono; system Inter is the single UI/reading face.
- Performance-sensitive surfaces paint custom widgets with cached layouts and
  no per-paint Markdown/source parsing.

**Enforcement:** fundamentals static check for `setStyleSheet`/`.qss`; visual
tests in `format-test`/`selection-test`; performance budgets.

---

## 12. Tests, benchmarks and docs gate every change

- Every bug fix and feature gets regression coverage in the relevant test
  binary; new behavior must not rely on manual checks alone.
- Run `cmake --build build && (cd build && ctest --output-on-failure)` before
  calling work done. `ctest` includes perf budgets, semantic, selection,
  formatting, network dialog and regression tests.
- New data formats/migrations must remain backwards compatible or be upgraded
  once at startup; persisted state keys remain stable.
- Update this file and `CLAUDE.md` when a new fundamental is introduced.

---

## Checklist for every new surface or major feature

- [ ] **Local Version History**: persistent revisions + cursor/redo + History
      UI with view/restore + user deletion + reconciliation + restart tests.
- [ ] **Performance**: hot-path budget in `tests/perf_bench.cpp` (never raise a
      budget); cache whole-file/O(n) work; no stylesheets; background work on
      workers with cooperative shutdown.
- [ ] **Editable source of truth**: structured/live data, never flattened
      native PNGs; flatten only on export.
- [ ] **Source immutability / content identity**: private read-only copies,
      SHA-based identity, licence handling.
- [ ] **Verification**: quote-checked, explicit statuses, no fuzzy matching.
- [ ] **Offline/privacy**: local storage; explicit network only; no identifiers;
      document any new endpoint.
- [ ] **Persistence**: atomic writes/SQLite transactions, corrupt-record
      handling, backwards-compatible migration.
- [ ] **Determinism**: stable IDs/order; recipe versions when parsers change.
- [ ] **Licensing**: allowed Qt modules only, Qt 6.8 baseline, notices updated.
- [ ] **Tests + docs**: behavior tests, restart/corrupt cases, docs updated.

## How to add a new fundamental

1. Write it here with the rule, why it matters, enforcement and checklist.
2. Add it to `CLAUDE.md` if every future change must respect it.
3. Add an executable guard to `tests/fundamentals_test.cpp` (static audit or
   behavioral check) whenever it can be tested mechanically.
4. Add feature-level tests for the behavior itself; run the full ctest suite.

---

## 13. Curated presentation is explicit, native and separate from undo history

- Undo/crash history is private. It is never automatically published or exported.
- Reader-facing stages and alternatives are explicit, named Work data with authored decisions/status. The author chooses which ones are shown in the process view.
- Curated snapshot payloads are native CanvasWork / group-object JSON stored content-addressed under the Work's own folder, written atomically and verified by SHA-256. They live outside `history.sqlite`; deleting history must never destroy a retained stage or alternative.
- Stages/alternatives never flatten construction into images. Export includes the current native Work plus only curated show-in-process stages/alternatives (and required source assets); it never writes `history.sqlite`, unpinned revisions or raw undo history.
- Pinning, ordering, renaming, hiding, promoting and deleting curated records are ordinary undoable Work edits recorded in local history.

**Enforcement:** `regression-test` curated stage/alternative round-trip, native comparison, promotion, history-deletion survival and Canvas export tests; static checks in `fundamentals-test` for curated snapshot wiring and history-free Canvas export.
