# Canvas Contract

Canvas-specific persisted model rules and public behavior. Cross-product
fundamentals (history, privacy, performance, licensing) live in
`docs/fundamentals.md`; this document describes the Canvas contract and the
headless modules that enforce it.

## Persisted model and schema versions

- `CanvasWork` JSON carries `schema_version` (`CanvasMigrations::kCurrentSchemaVersion`).
- Older Works migrate deterministically through pure `N → N+1` steps in
  `canvasmigrations.cpp` (no file, registry, UI or widget access). Schema v3 adds
  native `drawing` objects with structured brush strokes; schema v4 adds the optional
  whole-canvas drawing board flag; schema v5 adds optional `text_color`, `font_family`
  and `rotation`; older records migrate purely, step by step.
- Migrations are validated at load, save, import and export boundaries
  (`CanvasMigrations::validate`): allowed object kinds, finite positive
  geometry, Source revision/manifest identity, view target references, group
  member/link references, evidence locator shape, and absence of persisted
  derived route state. Unsupported future versions fail loudly. Golden fixtures
  live in `tests/fixtures/`; a legacy fixture load/save round-trip is golden-tested.
- Derived route warnings (`frameBroken`, `sceneChanged`, `stale`, `staleReason`)
  are **not persisted**. Only intent and signatures are stored; diagnostics are
  derived by `CanvasRoute::evaluate`.

## Native editable content

- `CanvasObject` keeps identity, transform and common appearance separate from
  content payloads: text, Source placement + identity/crop, vector shapes,
  structured visual data+recipe and native illustration (`kind: "drawing"`).
- **Text style.** A text or label may carry `text_color` (`#rrggbb`) and `font_family`
  (one installed family). Absent means the scheme's text colour and Inter, and absent is
  how it is saved, so unstyled works are byte-for-byte what they were. Fonts are named,
  never embedded: a reader without the font sees Inter or their own sans.
- **Rotation.** `rotation` is degrees clockwise (0 to 360) about the centre of the
  object's own `x/y/w/h` box, for every kind except connectors and the ink board.
  Content is laid out upright and turned, so the pivot never depends on fonts or wrapping.
  `CanvasObject::toWorld/toLocal/worldBounds` are the only conversions: `bounds()` is the
  upright box, `worldBounds()` what the object covers (culling, alignment, snapping,
  routes, sheet height). Connector ports follow the turned box. Rotation belongs to a
  view's frame signature, colour and font to its scene signature.
- On the desktop the round handle turns the selected object, settling on quarter turns;
  Shift steps by 15 degrees. Resizing a turned object keeps the opposite corner in place.
- A `drawing` carries a `strokes` array of native brush strokes. Each stroke keeps
  its own id, normalized points (`0..1` relative to the drawing bounds), optional
  per-point pressures (`0..1`), colour, width and opacity; points and pressures
  must have matching counts when pressures are present. Moving or resizing the
  drawing transforms the normalized vector geometry without rasterization. Erasing
  removes individual strokes; clearing is undoable/history-persisted. The schema
  rejects strokes on non-drawing objects and invalid/duplicate stroke data. The
  desktop CanvasWidget and exported web reader paint one canonical
  `CanvasStrokes::display` list (`drawing_display` in export, fail-loud when absent).
  Pressure maps deterministically to `[0.02, 1.0]` width factors; uniform pressure or
  mouse strokes become one smooth path, varying pressure becomes deterministic
  width-bucketed segment paths, and single points become exact-radius dots. Golden
  fixture `tests/fixtures/stroke_display_v1.json` covers low pressure, tapering,
  constant low pressure, smooth paths and single-point dots; C++ paints the display
  and a Node reader check verifies the exported web canvas consumes the same payload.
- Desktop drawing caches are world-space 256-unit tiles rendered on demand for the
  visible viewport at the required device resolution (no whole-board scale or 2048-pixel
  cap). Render scales use 1.5x geometric buckets at or above the required scale; above
  scale 4 the tile grid splits so tile bitmaps stay near 1k pixels. Higher-resolution
  tiles are reused while zooming out; total tile bytes are bounded to 64 MB per object.
  Tall boards therefore stay crisp at close inspection without repainting every zoom
  frame. `perf-bench` covers a 180-stroke tall board through a cold-cache continuous
  zoom sweep (average frame and p95 frame).
- A `drawing` object may carry `canvas_board: true` to be the Work's single whole-canvas
  ink board. It spans the 1080-wide sheet and grows vertically as strokes are added;
  its sheet-height computation has no extra trailing margin, so growing the board does
  not grow the sheet recursively. Validation rejects board flags on non-drawings and
  multiple boards in one Work. Board ink is not a movable/resizable box: hit-testing is
  stroke-distance based, selection paints no bounding box, and normal objects are not
  blocked by the board's bounds. Canvas ink board frame signatures use stable layer
  identity while scene signatures include its strokes; views treat it as a global layer.
  A selected native drawing panel still accepts panel-local strokes, preserving
  editable storyboard/illustration panels.
- Nothing created on Canvas is flattened into a bitmap; flattening belongs to
  explicit export only.
- Structured visual calculations live in one C++ display-list layer
  (`CanvasVisuals::display`/`paintDisplay`), serialized for the exported reader
  as `visual_display`; the web reader paints that list rather than reimplementing
  chart calculations.

## Source identity and verification

- A placed Source records:
  - `source_sha256` — hash of the private-copy bytes;
  - `source_id` — Source-library identity (`SourceInfo.id` when known, otherwise
    deterministic `sha256:<hex>`);
  - `source_revision` — immutable revision hash (bytes SHA-256 hex);
  - optional `source_kind` from `SourceInfo`.
- `SourceIdentityBinder::bindSource()` owns binding policy: a known note
  `SourceInfo` is inherited only when actual bytes hash identically (path is a
  locator hint, never identity); a path match with different bytes records a
  separate `relatedLibraryId` relationship. Otherwise detect arXiv/DOI identity
  from the original file name / first page. MainWindow only gathers inputs and
  shows failures. Identical revisions are bound consistently and deduplicate
  within a canvas private-source folder by revision hash.
- One headless verification service (`CanvasValidation`) owns
  `verifyWorkSources`, `verifySourceObjects`, `verifyEvidence`,
  `verifyAllEvidence`, `verifyCuratedSnapshot` and the single publication
  entry point `checkPublication()` returning separate phases: structural,
  Source bytes, evidence, routes and asset completeness. <!-- -->
  Export/storage call `checkPublication()` instead of sequencing individual
  services. It never uses the size/mtime hash cache; actual bytes are read and
  verified.
- Verification failure blocks export and is surfaced inside the Canvas.
- `CanvasWidget::setCanvas()` verifies Sources **asynchronously** with explicit
  `Verifying / Verified / Failed` state; no whole-file hashing runs on the
  normal open/paint hot path. `refreshSourceVerification()` is the explicit
  synchronous re-check used by author actions/tests. Legacy Works missing a
  recorded hash backfill it once through the schema-migration/load boundary;
  normal Works with hashes perform no file reads until the async verifier.

## Evidence identity

- `CanvasLink` distinguishes:
  - `association` — explicit loose whole-object association; never verified
    support;
  - `anchor` — existing note anchor ID (`note_id` + `anchor_id`) resolved by
    `AnchorResolver` against the placed Source revision's actual page text; the
    exact characters at page/start/end must verify;
  - `region` — page + region geometry bound to the Source revision and checked
    against the placed PDF page bounds.
- Export writes resolved evidence locators (`evidence_resolved`: page, start,
  end, quote, source/revision identity, optional block offsets/rect) and marks
  associations vs verified evidence distinctly.
- Following evidence opens the exact span/region in the Source surface (desktop
  `SourcePane`/`showAnchor`, web Source excursion at the resolved page/rect/quote),
  not merely the two Canvas objects. Cameras remain route data, separate from
  evidence claims.

## Source excursion continuity

- Desktop non-image Source windows open the real `SourcePane` at the same path,
  page and region (selection, search/find bar, marks, Liquid, history), not a
  separate image viewer. It is a page of the main window (`InWindow`), never a
  window of its own.
- Exported web readers provide Source excursions, support-link reveal, touch
  route controls and an explicit **Incomplete publication** state when bundled
  evidence/assets are missing.

## Reader text

- Prose in the exported reader (text, labels, chart labels) is painted on the
  stage **and** present as DOM text at the same place: selectable, copyable,
  found by the browser's find and read by screen readers. The painted pixels
  stay the only appearance; the DOM text is transparent.
- Both use one line layout (`textLayout`/`labelLayout`). Wrapping copies as a
  space; only breaks the author typed copy as newlines.
- DOM order is reading order, not paint order: text above the route, then each
  view in authored order as a named section, then the rest.
- The layer is a scroll area synchronised with the camera, so a find match,
  keyboard focus or an extended selection moves the camera. It leaves the route
  as exploration; **Return to route** restores the place.
- Every source window is also a labelled button that opens its excursion (a
  link to the bundled file when the source has no page image).
- The layer is built once. A frame only scrolls and scales it.
- Not covered: text inside rendered PDF pages and source images, and prose in
  Process previews of retained stages/alternatives, are still pixels.

## Routes

- `CanvasRoute` (`canvasroute.cpp`) is pure domain logic:
  - `frameSignature`: target geometry, target existence and Source revision
    identity → **broken frame** blocks export until reframed;
  - `contentSignature`: text, colour, crop, visual data/recipe, links, groups →
    **scene changed** retains the camera and requires author acknowledgement
    (export blocked until acknowledged);
  - `effectiveCamera`: viewport-aspect-aware framing for views with intended
    frames.
- Derived warnings are computed, never authoritative fields; no silent
  rerouting.

## Curated stages and alternatives

- Curated records live as native Work data outside `history.sqlite`; snapshot
  payloads are content-addressed, SHA-256 verified, atomically written and
  survive history deletion.
- Only explicitly `show_in_process` records export; raw history is never
  exported.
- Retained alternatives remain readable even if their live group is deleted.

## Behavior test

`tests/canvas_style_test.cpp` (ctest `canvas-style`) covers text colour, font and rotation:
the v4 golden fixture, validation, geometry, route signatures, painting, the handle,
resizing, ink in a turned panel, the properties panel and the exported reader.

`tests/canvas_contract_test.cpp` (ctest `canvas-contract`) covers schema
migration/golden v1 and v2 fixtures, native drawing stroke validation/round-trip/
curated/export preservation, actual-byte source verification, exact anchor
resolution and export blocking, consistent source binding, frame/scene route
policy, curated survival, reader incompleteness, reader text, and a publication-check test
that violates one independent condition per phase (structure, source,
evidence, route, asset) and verifies `allErrors()` preserves all five concrete
phase-labelled failures. UI interaction smoke tests stay separate in
`tests/regression_test.cpp`, including whole-canvas board drawing/expansion,
stroke-only hit testing, optional panel targeting, eraser/clear undo/redo, mapped
tablet pressure samples, marker/highlighter pressure behavior, draft/final
display equality for low-pressure and tapering strokes, board growth preserving
existing stroke world coordinates, Shift straight lines, Draw-tile toggling,
and drawing history across restarts.

Committed proving fixtures under `tests/fixtures/storyboard-last-bearing/`
(editor/export contract export) and `tests/fixtures/storyboard-artistic/`
(all-native drawn panels with a rejected drawn alternative) are independently
checked by the contract test: the first reconstructs a Work from sanitized
relative paths, rehashes bundled source bytes, builds the script anchor from
actual offsets/slicing and runs the shared `verifyEvidence`/`verifyAllEvidence`
validators instead of trusting exported flags; the second verifies three
native-drawn panels (>300 strokes total), no imported imagery and a rejected
alternative whose `drawing_display` differs from the live drawn panel.
