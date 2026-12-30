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
- formula corrections (`kind = "formulas"`, scope = document SHA-256 hex)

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

Native creation must stay editable and structured: notes keep Markdown + linked
anchors; sources keep immutable identity + page/region; labels stay real text;
vector geometry, visual data+recipe, groups and exact source blocks stay native.
Creating something in Myelin must never produce a flattened PNG placed back into
the app. Flattening happens only during explicit export. Canvas-specific model
payloads, field lists and rendering layers are specified in
[`docs/canvas-contract.md`](canvas-contract.md).

**Enforcement:** `semantic-test`, `regression-test` and `canvas-contract`
behavioral round-trips.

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
- Every persisted or exported object that refers to Source bytes records the
  immutable revision identity explicitly; source-library identity, evidence
  locators and verification rules are detailed in
  [`docs/canvas-contract.md`](canvas-contract.md). Verification recalculates
  actual bytes without trusting metadata caches; verification failure is
  surfaced in the UI and blocks publication. Persisted models carry explicit
  schema versions with pure migrations and golden old-version fixtures.
- OCR text is derived data, never source identity: it is cached in
  `AppDataLocation/ocr.sqlite` keyed by source SHA-256 + page + OCR recipe
  (engine/lang/DPI/traineddata hash/preprocessing) and is used for search,
  annotation and Liquid on pages without a usable native text layer. Figures/
  tables/equations remain visual crops, OCR runs on a low-priority background
  worker off the GUI path, mixed pages keep exact native blocks beside OCR body
  blocks rather than substituting one for the other, and OCR text is never an
  ordinary verified anchor or evidence locator. The cache holds Tesseract's
  raw output; readers get it layout-refined (`OcrLayout::refine`, versioned
  with the OCR block recipe), so layout improvements never re-run OCR. An
  image page OCR reads nothing in gets a second look for lettering laid over
  the picture (`OcrOverlay`); that text is for search and marking, and Liquid
  still shows the picture.
- Opening the app re-indexes nothing: a source is read again only when its
  size/mtime, its OCR recipe or its cached OCR pages changed. The search and
  paragraph indexes record the OCR recipe they were built from, and
  `OcrIndex::finished` says whether anything new was cached.
- Formula LaTeX readings are derived data too: `formula.sqlite` keyed by
  source SHA-256 + page + formula recipe (pipeline version + every pinned
  model hash), computed lazily on a low-priority worker (visible Liquid pages
  first), never an anchor. Trust status is computed from the stored readings,
  never stored. The user's formula corrections are user data
  (`formulacorrections.sqlite`) with Local Version History.
- Model files are pinned by SHA-256 in a resource manifest and hashed before
  they are loaded; the app never downloads them. The formula models ship with
  the app (`resources/formula-models/`); a new set replaces the old files
  there in the same change as the manifest. Inference runtimes are loaded at runtime, never linked.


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

- Myelin is GPL-3.0-only (`LICENSE`). Exported pages, with the reader code
  in them, are outside the GPL (`LICENSE-EXPORT-EXCEPTION`); a new file that
  exports copy from the app is added to the list there.
- Target **Qt 6.8 LTS** (documented in `docs/qt-lts.md`); no 6.12-only API
  unless the baseline is deliberately moved with a review.
- Only LGPLv3 Qt modules: Core, Gui, Widgets, Pdf, PdfWidgets, Network
  (plus Qt Test for tests only). No GPL-only modules (Qt Charts, Qt Data
  Visualization, Qt Virtual Keyboard, Qt WebEngine, ...). Qt is linked
  dynamically.
- External libraries keep their notices in `LICENSE-THIRD-PARTY`
  (md4c MIT, zlib, SQLite public domain, pdfium BSD-3/Apache-2.0, Harrier
  model/llama.cpp MIT, bundled fonts OFL).
- PDFium is loaded at runtime, not linked (it carries its own FreeType).
- ONNX Runtime (MIT) is loaded at runtime, not linked. MicroTeX (MIT) is built
  from vendored source with the XITS Math font (OFL 1.1). Formula models are
  permissive only (PP-DocLayoutV3 Apache-2.0, Pix2Text MFR MIT); AGPL models
  (e.g. Ultralytics-trained YOLO detectors) are not allowed.

**Enforcement:** `fundamentals-test` CMake Qt component audit + required Qt
version/docs check + presence of all three licence files.

---

## 11. Theme and visual discipline

- One set of design tokens in `src/theme.h` with a dark and a light value each;
  approachable controls and readable typography. Paint with tokens, never with
  colours of your own, and look at every new surface in both schemes. What keeps
  a token (text formats, cached pictures) refreshes on `Theme::Notifier`.
- **The scheme is only how the app looks.** Stored canvas colours
  (`Theme::DefaultStroke/DefaultFill`, `Theme::shown`) and exports
  (`Theme::ExportColors`) are the same in both.
- Use `QPalette` + the custom `QProxyStyle` (`src/theme.cpp`) for widget
  styling and `Theme::tint/framePane/roundCorners` for pane surfaces.
- **One icon set, one tool button.** Tool rows use `ToolBar::button/gap/layoutRow`
  and the drawn icons of `src/toolbar.cpp`; painted widgets use
  `ToolBar::paintIcon`. Never a character as an icon: its look depends on the
  system's fonts.
- **One window.** Dialogs, questions and full source views open inside the
  window through `InWindow` (`src/inwindow.h`): a panel over the dimmed work, or
  a page under the top bar with its own **← Back**. Never `QDialog::exec/show`,
  `QMessageBox::warning` or `QInputDialog::getText` directly. Only the system's
  file chooser is a window of its own.
- **No Qt stylesheets** anywhere in `src/` and no `.qss` files.
- **Three faces, one job each.** Inter (from the system) is the interface,
  labels, canvas and Liquid reading text; bundled Noto Mono is note text;
  bundled JetBrains Mono is code, in notes and Liquid. No other font is named
  or bundled (typeset mathematics keeps XITS Math), and faces are named only
  through `src/theme.h`. A canvas text object may use any installed font the
  author picks: that is content, stored with the object, not interface. Notes and Liquid share the reading-column measure.
- Performance-sensitive surfaces paint custom widgets with cached layouts and
  no per-paint Markdown/source parsing.

**Enforcement:** fundamentals static checks for `setStyleSheet`/`.qss` and for
dialogs opened outside `InWindow`; `inwindow-test`; visual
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
- Reader-facing stages, alternatives and process material are explicit, named Work data with authored decisions/status; the author chooses which ones are shown. Only explicitly curated show-in-process material is published; raw history is never exported.
- Curated snapshots are native structured Work payloads stored content-addressed and atomically outside `history.sqlite`; deleting history must never destroy a retained stage or alternative, and they are never flattened into images.
- Pinning, ordering, renaming, hiding, promoting and deleting curated records are ordinary undoable Work edits recorded in local history.
- Canvas-specific curation payloads, export fields and tests are specified in [`docs/canvas-contract.md`](canvas-contract.md).

**Enforcement:** behavioral curated-survival/export tests in `tests/canvas_contract_test.cpp` and `tests/regression_test.cpp`.

---

## 14. Persisted models are schema-versioned

- Every persisted/exported model structure (`CanvasWork`, curated snapshots, future Work types) carries an explicit `schema_version`.
- Schema upgrades are pure `N → N+1` transformations with no file, registry, widget or UI access, validated structurally at load, save, import and export boundaries.
- Golden fixtures of old versions live under `tests/fixtures/` and are migrated/validated in behavioral tests. Unsupported future versions fail loudly.
- Derived warnings/state are computed from persisted intent/signatures and are not stored as competing authoritative fields.

**Enforcement:** `tests/canvas_contract_test.cpp` golden v1 fixture migration, future-version rejection, and boundary validation.
