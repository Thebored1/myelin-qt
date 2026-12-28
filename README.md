# Myelin Notes

A desktop workspace for notes and source documents, built with Qt Widgets.
Notes are one kind of work, not the only one.

## Features

- Create, edit and delete notes
- Open a PDF, EPUB, HTML, Markdown, text or image file as its own **document**, with no note attached
- **+ New work** opens a screen to choose: create a note, or open a document
- The Home sidebar lists every **Work** (notes and canvases) with its own dropdown filter
  (**All work**, **Notes**, **Canvases**) and compact tags (NOTE, CANVAS). Imported files are
  not works until a note or canvas uses them; until then they are under Home's **Workspace**
  scope. When Home is narrower than 900 px the sidebar is replaced by a compact **☰ Works**
  menu in the top bar. The sidebar has no Sources section and is independent of Home's
  tabs/search.
- **Import media** copies files into the workspace without touching originals; it is the
  primary action at Home's top right and is also in the sidebar (New work remains in the
  sidebar and Ctrl+N). Imported media opens as a
  Workspace item and is indexed/OCR'd for search.
- Home's segmented tabs filter the workspace **media library**: every copied source across
  standalone documents, notes and canvases, grouped by SHA-256 identity. Tabs are **All**,
  **Docs**, **Images**, **PDFs**, **Other**; rows show media type, used-by works and modified
  time. Image rows show an inline cached thumbnail preview in the list (decoded off the GUI
  thread, are.na-style list cards); images copied by notes/canvases also appear under
  Images. A **Works / Workspace** selector sits before the view: **Works** lists the actual
  works themselves (notes and canvases, with their source counts), while **Workspace** lists
  each individual copied media item as just that media item (duplicate copies and no work
  associations) and shows the media tabs. Switching between them clears the search; opening
  an item keeps it, so Home still shows the results when you return. Clicking any item in Workspace mode opens it
  directly in the main window to view, with **← Back** (Alt+Left) beside its name, and editing a Workspace item (such as adding PDF
  marks or pinning a quote) automatically creates a new Note work for it, which then appears
  under Works. Right-click an imported copy in Workspace to delete it (the original is
  untouched); copies owned by a Work are removed from that Work instead.
- Search across note titles and content, and across every attached or standalone source, including OCR text from scanned PDFs and images
- Auto-save (500 ms debounce) plus `Ctrl+S`
- Typora-style Markdown editing: the line under the cursor stays raw, everything else renders inline (headings, emphasis, lists, tables, code)
- Each note is a workspace bound to a small set of source documents
- A source pane sits to the left of the note or document: PDF, EPUB, HTML, text and image files
- **Canvas works**: a 1080-logical-unit-wide sheet with free placement, placed text and
  live source windows (PDF page regions and images), native vector drawings and
  storyboard panels, groups, curated stages and alternatives, plus an ordered view path
  whose camera positions the reader scrolls through in Read mode
- **Liquid** reflows any source into a responsive reading column using
  deterministic content-addressed blocks: columns, paragraphs, headings,
  footnotes and figures (as page crops) come from real PDF geometry (pdfium).
  Scanned PDFs and standalone images use native Tesseract OCR (direct C++ link,
  no Python) for prose, with figures/tables/equations kept as visual crops.
  Everything the original view does works in liquid and vice versa: selection,
  copy, Pin quote, permanent marks, anchor status highlights and Ctrl+K
  previews (see docs/liquid-sources.md)
- **OCR + global media search:** OCR runs in a low-priority background worker
  as soon as media is imported or a new revision is attached, including light or
  dark lettering laid over a picture (cached by source
  SHA-256 + page + OCR recipe in `AppDataLocation/ocr.sqlite`). The Home search
  field searches notes, canvases, documents, scanned PDF pages and images
  across all imported/created media, combining FTS5 term hits with the local
  paragraph embedding model for fuzzy meaning matches; activating a page hit
  opens the source and marks the matching term (OCR word boxes or native PDF/
  image selection). Search results become available page-by-page while a scan
  is still being recognized, and primary UI work never waits for OCR.
- Every note and document keeps its own source-pane width; every source keeps its own Liquid mode, page, zoom and markup visibility
- Cursor-driven anchors select and jump within the source pane; dots at the bottom-left show which source is active
- One JSON file per note, saved atomically

## Source documents

A document can exist on its own: **+ New work → Open document** imports any
file (PDF, EPUB, HTML, Markdown, text, images) into `AppDataLocation/documents`,
opens it in the source pane, and keeps it under Home's **Workspace** scope. Images get their
own image reader and OCR/Liquid support. It is independent of every note, has its own read-only copy,
and is deleted from Home like any other work.

Use **+ Source** above a note's source pane to attach a PDF, EPUB, HTML,
Markdown, text or image file to that note. Each note takes a private copy of the file
into its own sources folder, so later edits to the original cannot silently
invalidate citations. Use **Remove** to detach the current source from the
note.

## Canvas works

**+ New work → Create canvas** opens a 1080-unit-wide canvas (height grows with the work).
Objects are placed freely: **+ Source** imports a PDF, image or other source file
(survey, measurements, model) as a private copy and places a window onto it; **+ Insert**
adds text, a numbered callout label, a vector shape, a structured visual or a blank native
drawing. Drag to move, drag the lower-right handle to resize, and **Edit** (F2, or
double-click a non-source object) sets text content/font/alignment, a drawing's stroke
properties or a source's page and crop rectangle (PDF points, or image pixels; width/height
0 means the whole source).

The canvas header is mode-aware. Composing shows **+ Source**, **+ Insert**, **Compose**
(group, align, distribute, order, mask), **Curate** (stages and alternatives), **Draw**
(native illustration brush/eraser), undo/redo and **History**; **Edit** and **Link** appear only while something is selected. Reading
shows only **Overview**, **Free inspect** / **Return to route** and **Process**.
Right-click an object for its actions (edit, link/unlink, group, align, order, mask,
retain as alternative, delete) or empty canvas to insert, add a view or capture a stage.
Shortcuts while the canvas has focus: Del delete, F2 edit, Ctrl+A select all, Ctrl+G /
Ctrl+Shift+G group/ungroup, Ctrl+] / Ctrl+[ forward/backward, Ctrl+Shift+] / Ctrl+Shift+[
front/back, arrows nudge (Shift ×10).

**Pinch to zoom.** A touchpad pinch zooms the canvas (around the point between your
fingers), the PDF source view, Liquid and the full-screen source excursion, as Ctrl+wheel
does. Both native touchpad gestures (X11 XInput 2.4, Wayland) and the fine-grained
Ctrl+wheel stream some touchpads send for a pinch are handled. PDF and image source
windows render the original bytes live — never a frozen crop, and the PDF is never
modified; other file types sit as live source cards that open in their own application.

Selection editing lives inline in a permanent left rail (**SELECTION**): selecting an
object shows its editable properties directly in the sidebar — text/font/alignment,
shape/connector geometry and colours, structured visual data+recipe JSON, native drawing
stroke count/colour/width/opacity, or Source page/crop/mask/opacity/grayscale — with
**Link**, **Unlink** and **Delete** actions below. No modal edit window is opened for
object properties. The header keeps the global Insert / Compose / Curate / source /
history / reading controls and the view path stays on the right.

**Inspect the original.** Opening a source (double-click in Edit or Read mode) gives a
full-screen source excursion: images open at native full resolution, PDFs render a
high-resolution page, and the authored crop region is highlighted. Fit, 1:1, zoom
(touchpad pinch, Ctrl+wheel / − / +) and drag-pan let the reader survey details. **Open original ↗**
hands the private source copy to the system application for surveys, measurements or
model inspection. **← Back to canvas** (or Esc) closes the excursion and returns to the
exact canvas camera they left.

**Stop and inspect freely.** In Read mode, scroll follows the directed route until the
reader pauses — **Free inspect**, **Overview**, dragging, pinching, Ctrl+wheel, or opening a
linked relation all leave the route position untouched while the canvas behaves like a
free pan/zoom surface. **Return to route** (or Esc) flies back to that exact route place;
scrolling again resumes the route from there.

**Views** are an ordered list of camera positions (centre + zoom) over the same canvas,
not copied panels or exports. Click the top **Views** tile (alongside Compose and Curate):
the views list opens in the permanent left sidebar and the canvas enters capture mode.
Drag a rectangle over the canvas to turn that region into a view; capture stays active,
so drag one region then another without clicking the tile again. Click a view to fly
there, double-click to name it, right-click to reframe/acknowledge/remove, reorder with ↑ / ↓
or the list context menu. Click **Views** again (or press Esc) to finish capturing. In
**Read** mode, scrolling moves the canvas physically between views (smooth pan/zoom
interpolation, reversible by scrolling back); the sidebar inspects the selected object
in Edit mode. **Overview** fits the whole sheet.

**See which observation supports which decision.** In Edit mode select a text decision
or a source observation and press **Link**: pick the counterpart and give the relation a
label (default `supports`). A dashed arrow points from the observation toward the
decision it supports, with both object frames highlighted. **Unlink** removes the links
for the selected object. In Read mode, clicking a linked object frames that exact pair
(observation + decision), highlights the relation, and pauses the route; returning to
the route keeps the reader's place. Deleting an object removes links that referenced it.

**Native illustration and storyboards.** Click **Draw** in the composing header to
open the **DRAW · NATIVE ILLUSTRATION** sidebar. The drawing board is the **whole
canvas**: draw anywhere on the sheet without making a box, and the canvas ink board
grows downward as you draw lower. Its vector ink never blocks clicks on empty canvas;
click a stroke in Select mode to select the board. **Clear canvas ink** clears it
undoably. Choose **Pen** (tablet pressure varies width), **Marker** (solid width) or
**Highlighter** (translucent), plus colour, size and opacity. Pen pressure maps raw
tablet `QTabletEvent` pressure through **Min width** and stores a pressure sample per
point; **Smoothing** stabilizes jitter by averaging pointer samples, **Shift** while
dragging constrains a straight line, and a brush/eraser cursor ring previews the nib.
Pressure geometry is shared deterministically between desktop and exported web
readers as one display list; drawing caches render only visible tiles at the
resolution required for the current zoom, so close inspection stays crisp.
The eraser removes strokes under the pointer. Optionally **New drawing panel** creates
a rectangular native drawing object; selecting that panel before entering Draw targets
it instead of the canvas board (useful for storyboard overlays). Strokes live as
normalized vector points inside `drawing` objects, so edits, erasing and clearing
remain undoable and persistent in local history. Combine board/panel ink with live
source stills, real text, vector frames, groups, views, curated stages and retained
alternatives; Esc or toggling **Draw** off returns to selection. Nothing is rasterized
or flattened.

**Editable visual composition, not a flattened image.** The canvas is a composition
tool with native primitives: live source windows with crop rectangles and
rectangular/elliptical/polygon masks; vector frames, fills, rectangles, ellipses,
lines, arrows, polygon shapes and anchored connectors; real text and numbered callout
labels; native freehand drawing objects with vector strokes and optional pressure;
opacity and grayscale treatment; editable groups with layering, alignment,
distribution and snapping. **+ Visual** adds structured objects (timeline, matrix,
radar chart, map, relational diagram) that render from editable `data` + `recipe` JSON.
Nothing created on the canvas turns into a PNG placed back on the canvas: a plate or
storyboard panel remains a group of details (source identity + region + transform),
labels (real text), shapes (vector geometry), drawings (vector strokes + pressure),
visuals (data + recipe) and groups (objects + relationships). Flattening belongs to
export only.

### Curated stages, rejected alternatives and the process view

History is a private undo/crash log. The Work also carries **curated presentation** you
explicitly choose:

- **Retain a rejected alternative:** select a panel (or group its objects), use
  **Curate → Retain selection as alternative…** (or right-click the selection), give it a name, status (`rejected`,
  `exploration`, `candidate`), an authored decision and optional comparison framing.
  The live group stays selected; the alternative keeps a native snapshot of that group's
  objects and links — never a flattened image.
- **Compare and promote:** **Curate → Compare alternatives…** shows the live
  selected group beside a retained alternative at the same framing, with the decision
  text. **Promote to selected** restores the alternative's native construction as the live
  group in one undoable edit.
- **Pin revisions as stages:** in a canvas **History** dialog, select a revision and press
  **Pin as stage…** to keep a named reader-visible stage with role, decision text and
  `Show in reader process view`. Curated stages and alternatives live content-addressed
  under `canvases/<id>/curated/` (SHA-256 verified, atomic, read-only) — deleting undo
  history never deletes them.
- **Process view:** the canvas **Process** button (Read mode) or **Curate → Preview
  process view** opens the reader-facing excursion:
  curated stages, selected vs rejected alternative comparisons, and **Construction**
  listing the current native objects (text, live sources, vector shapes, data+recipe
  visuals, groups and links). **← Back to Work** returns to the exact canvas camera/route.
- **Stages manager:** **Curate → Capture stage…** captures the current canvas directly;
  **Curate → Stages…** also captures the current canvas as a stage,
  reorders, edits, shows/hides or deletes curated stages; **Pin from history…** opens the
  history dialog.

**Ctrl+Shift+E** on a Canvas exports a self-contained folder (`work.html`, `work.json`,
`sources/`): the native current Work plus only curated `show in process` stages and
alternatives, with live source windows rendered from bundled assets. Undo history,
hidden curation and unpinned revisions are never exported. The exported reader supports
the directed route, overview/free-inspect/return, curated process/alternatives comparison
and a native construction inspector on desktop and narrow screens.

### Local history (persistent undo/redo)

Every note, canvas and PDF source keeps a local revision history in
`AppDataLocation/history.sqlite`. Snapshots are content-addressed and
zlib-compressed; each scope (note id, canvas id, PDF SHA-256) has a persistent
cursor and redo stack, so **Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z work across
restarts** instead of disappearing when the app closes. Notes coalesce typing
into edit revisions; canvas and PDF mark edits record per operation. Duplicate
snapshots are deduplicated and old snapshots are never automatically deleted.

Press **History** in the note header, canvas header or PDF source header to
view revisions (with a preview), restore any revision (non-destructively,
creating a new revision), or delete history yourself: revisions older than N
days for one surface or all work, or all history for a surface. History has no
hard size budget; when the compressed store crosses the configurable warning
limit (default 50 MB) Myelin notifies you that history has grown large so you
can prune it. Live work is never modified by deleting history.

Canvas JSON lives under `AppDataLocation/canvases/<id>.json`, with private source copies
in `canvases/<id>/sources/`. Home lists canvases alongside notes and documents, and
deleting a canvas removes its copies.

Instead of PDF-style tabs, put anchors in the note and let the cursor drive
the source pane:

```
[[doc:1]]        show source 1
[[doc:2#p3]]     show source 2, jump to page 3
```

Moving the cursor onto a line containing an anchor switches the source pane
to that document (and page). The dots at the bottom-left of the pane show the
active source number; clicking a dot switches manually and hovering a dot
expands it to show the source's number and name.

Hold **Ctrl** to expand the bottom dots into labelled source pills with their
numbers and names (long names are truncated when there are many sources).
Press **Ctrl+1**…**Ctrl+9** to open that source; pressing the same number
again returns to the source you were on before.

EPUB support reads the first XHTML chapters from the archive (a lightweight
reader, not a full EPUB layout engine).

## Anchors and verification

PDF sources support real text selection: drag to select (highlighted live,
confined to one page), double-click for a word, **Ctrl+C** or right-click to
copy. Pin a quote with right-click → **Pin quote as anchor**; in EPUB/HTML/text
sources select text normally. The quote is sliced from the source by offsets,
never typed. An `Anchor` stores the
exact characters sliced from the source, page-local `start`/`end` offsets,
the `page`, about 40 characters of `prefix`/`suffix`, the source file's
`source_sha256`, and (for anchors pinned since blocks) the `block_id` with
intra-block `block_start`/`block_end`. It does not store a timestamp or a
bounding rectangle: block → page and box is the drawing path, and rectangles
are derived.

**A position without its quote is a guess.** Every locator is checked
against the quote before it is used: a block span only if its characters
equal the stored text, page offsets only if the page text matches there.
Otherwise the ladder below decides.

Resolution is a ladder, never a fuzzy guess:

1. Hash matches — offsets are used directly (byte-identical source).
2. Hash differs, text found — re-anchored and shown as **relocated**.
3. Several matches with no disambiguating context — **ambiguous**.
4. Text absent — **broken**, shown as a visible state.

Even on a hash match the characters at the offsets are compared. When the
hash differs, the anchor's own page is searched first, then the other pages
(so an inserted page relocates). The anchor under the cursor is highlighted
in the PDF: green for verified, amber for relocated; ambiguous and broken are
not placed. The "v2" label is derived, not stored: per source file, each new
hash in anchor order is the next version. `source_uri` is a locator hint for
finding the file, never its identity.

In the note a quote is a link, `[“quote”](anchor:ID)`. The ID is stable:
deleting another quote shifts nothing, and when a quote is split across new
source blocks its pieces keep the ID, so the note's text never changes.
Older notes with numbered links (`anchor:3`) are upgraded once at startup.

Anchors carry their own hash and page, so a note can draw on any number of
sources independently; there is no note-wide "current source" in the data
model. The viewer shows the source for the anchor under the cursor. One
anchor is one span — a multi-sentence claim is several anchors.

## Page annotations

PDF sources also carry their own page-level annotations, independent of
note anchors: text highlights, pen strokes, text labels, boxes, ellipses,
lines, arrows and rectangular regions. Use the mark toolbar above the PDF
(view, select/edit, pan, highlight, pen, label, box, ellipse, line, arrow,
region, eraser), click a mark with the select tool to move/resize/recolor it,
and use undo/redo or Delete. Marks live in
`AppDataLocation/sourcemarks.sqlite` keyed by the source's SHA-256 bytes —
identical copies share annotations, the PDF itself is never modified, and
removing a note or document garbage-collects unreferenced marks and blocks on
a background worker. **Show or hide marks** toggles display per source; the
PDF toolbar’s export button writes a flattened PDF with all marks rendered
onto the pages (off the GUI thread).

View state — Liquid mode, page, zoom and markup visibility — is stored per
source path, so every note and standalone document keeps its own opening
view, including separate copies of the same paper. Source marks are
content-addressed by document bytes instead, so they follow the file.

Canvas-specific persisted model, schema versioning, verification and route
contracts are documented in [`docs/canvas-contract.md`](docs/canvas-contract.md).

## Source identity, route intent and exported reader interactions

- Canvas source windows and the canvas source manifest record the private-copy SHA-256, the
  Source-library identity (the existing `SourceInfo.id` when known, else deterministic
  `sha256:<hex>`) and the immutable source revision. Identical revisions dedupe to one private copy
  per canvas and subsequent copies inherit known SourceInfo bindings. Verification recalculates
  actual bytes (never a size/mtime cache); replaced or missing bytes fail verification, show a
  persistent warning banner inside the Canvas, and block export. Export also fails if a PDF page
  cannot be rendered or an image is unreadable; the exported reader shows an explicit
  **Incomplete publication** banner if a bundled asset is missing or fails to load.
- Whole-object links are explicitly **associations** (loose, not verified evidence). The Link dialog
  can bind a claim to an existing note anchor or a visual-region locator on the placed Source. Anchor
  evidence is resolved with `AnchorResolver` against the placed revision's actual page text at the
  exact recorded offsets; a corrupt offset is rejected even if the hash and ID match. Verified links
  open the exact span/region in the Source surface and export the resolved locator
  (`page/start/end/block/quote/rect`); unresolved anchor evidence blocks export. Loose associations
  are marked distinctly and never presented as verified support.
- Each authored view records its intended frame, reference aspect, target objects and separate
  frame/scene signatures. Moving, resizing, removing or changing the Source revision of intended
  objects marks a **⚠ broken frame** and blocks export until reframed (right-click → Update to
  current camera). Text, colour, crop or visual data/recipe changes mark **⚠ scene changed**: the
  camera is retained and the author acknowledges the content change (right-click → Acknowledge
  content change) before publishing. Views are never silently rerouted.
- The desktop and exported readers share one visual display list (timeline/matrix/radar/map/
  relations calculations are computed once in C++ and painted by the web reader), so value scaling,
  proportions and colours do not drift between platforms.
- The exported Canvas reader supports desktop and touch interaction: previous/next view controls,
  source-window taps/double-clicks opening a full-screen Source with pan/zoom/crop highlight and
  exact camera return, support-link reveal framing, Process, and Construction inspection. Its prose is
  real text: readers can select and copy it, find it with the browser's own search (the camera moves
  to the match) and hear it in reading order with a screen reader. On the
  desktop, a Canvas Source window opens the real Source surface (selection, search, marks, Liquid,
  history) at the same path, page and region rather than a separate image-only viewer.

## Publishing

**Ctrl+Shift+E** on a Canvas exports a native Canvas Work folder (`work.html`,
`work.json`, source assets, curated stages/alternatives); see Canvas works above.

On a Note, **Ctrl+Shift+E** exports the note to a folder: `note.html`, `anchors.json`,
`verify.py`, `sources/` for the files that may be redistributed, and
`quotes/N.png` (each quote highlighted on its page) for bundled PDFs. On narrow
screens the exported reader turns its two panes into two screens: clicking an
anchor opens the source full-screen with a **← Back to work** button, and going
back restores the reader's exact scroll position.

Raw HTML in a note is rendered as text in exports (never as markup), and the
exported reader page carries a Content-Security-Policy.

At export every anchor is checked against the author's copy. Only if the
quote is at its offsets does it get `verified_at_export: true` and its
geometry: the `block` row (page, box, text range, recipe; never the block's
text), `quote_rects` (one per line, PDF points, top-left origin) with
`page_size`, and the crop. Anchors pinned before blocks get the active block
that holds the verified span. A quote not at its offsets exports no position.

`verify.py` resolves block first (block row + intra-block offsets), then page
offsets, then search; every rung compares the quote. It reads PDFs with
pypdfium2, whose pdfium build can differ from QtPdf's on a few pages
(soft-hyphen codes, glyph order): on an identical file a quote found on its
own page at a shifted offset is still verified, and those engine-specific
characters are ignored in the search. Without pypdfium2 an identical file is
reported as `IDENTICAL`, not verified: the quote was not checked.

Each source has a kind, set automatically on attach (arXiv stamp / file name,
DOI on the first page) and editable via right-click on its tab:

| Kind | Export |
|---|---|
| Local file (your own) | bundled |
| arXiv / DOI, open licence (CC-BY) | bundled, shown in the embedded viewer |
| arXiv, not marked open | linked; the viewer embeds arxiv.org's PDF |
| DOI, not open | linked only: opens in a new tab, never re-hosted |

Every anchor carries `source_kind`/`source_id` plus `source_sha256`, and the
page says plainly that the hash is of **the copy the author used**.

Verification, labelled for what it proves:

- **Online** (page served over HTTPS): bundled sources are fetched and hashed
  automatically: "Matches the author's copy". arXiv PDFs fetched from arXiv
  itself: "Matches the published paper" (or "differs").
- **Offline**: drop your copy onto the page; the browser hashes it locally:
  "Your file is byte-identical to the author's copy". Or run
  `python3 verify.py paper.pdf`.
- **No file**: "Not verified here", with the DOI link.

### Adding papers

**+ Source** offers *From file*, *By arXiv ID* (downloads from arxiv.org) and
*By DOI*. A DOI is looked up on OpenAlex; if a location lists a PDF under
CC BY, CC BY-SA, CC0 or public domain, that copy is downloaded and its licence
recorded. The licence check is per location: a CC BY preprint never makes a
publisher PDF bundleable. Downloads must be real PDFs (Content-Type and
`%PDF-` header); challenge pages fall through to the next location. Closed
papers ask for your own copy, which is never auto-marked as open.

Bundled CC BY / BY-SA sources are published unmodified as separate files, and
the export prints attribution (title, authors, link, licence) on the page.

Privacy: lookups and downloads send no account, email or user identifier
(client name `MyelinNotes/0.1`). The servers contacted (OpenAlex, arXiv,
publisher hosts) do see your IP address, as with any web request. An optional
free OpenAlex API key can be set in **Settings** if you hit rate limits.

## Requirements

- CMake 3.16+
- A C++20 compiler
- Qt 6.8 LTS (Core, Gui, Widgets, Pdf, PdfWidgets, Network). Chosen over Qt 6.12
  LTS: 6.8 is supported to 2029 and remains maintained, while 6.12 is the
  newest LTS and no Myelin feature needs it; 6.8 is what this tree is built and
  tested against. See [docs/qt-lts.md](docs/qt-lts.md).
- md4c (development package: `libmd4c-dev` on Debian/Ubuntu)
- zlib (`zlib1g-dev` on Debian/Ubuntu)
- pdfium runtime shared library (bundled under `third_party/pdfium/lib` for
  Linux x86-64; on other platforms pass a matching build with
  `-DPDFIUM_LIBRARY_SOURCE=/path/to/library`)

## Build and run

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/myelin-notes
```

## Where notes are stored

Notes live in `QStandardPaths::AppDataLocation/notes`, e.g.
`~/.local/share/Myelin/Myelin Notes/notes` on Linux. Standalone documents live in
`documents/`, and canvases live in `canvases/`.

## Licensing

Myelin Notes is Copyright (C) 2026 Thebored1 and is free software under the
**GNU General Public License, version 3 only** ([LICENSE](LICENSE)).

**Pages and files you export are yours.** An additional permission
([LICENSE-EXPORT-EXCEPTION](LICENSE-EXPORT-EXCEPTION)) keeps them, and the
reader code embedded in them, outside the GPL. Third-party components and their
licences are listed in [LICENSE-THIRD-PARTY](LICENSE-THIRD-PARTY).

Qt modules used, all under **LGPLv3**:

- Qt Core, Qt Gui, Qt Widgets
- Qt Pdf and Qt Pdf Widgets (Debian copyright: "LGPL-3 or GPL-2"; used under LGPLv3)
- Qt Network (OpenAlex/arXiv/publisher lookups and the local model connection)

No GPL-only Qt modules (such as Qt Charts, Qt Data Visualization or
Qt Virtual Keyboard) are used. Qt is linked dynamically, as required when
using it under the LGPL.

Markdown rendering uses **md4c** (MIT licensed), zlib (zlib license) is used
for EPUB extraction, and all are linked as external libraries. No
anti-tamper or license-check code is present.

The optional paragraph model is **Harrier-OSS-v1-0.6B Q4_K_M** (weights and
tokenizer MIT, Copyright (c) Microsoft Corporation; GGUF conversion MIT,
Copyright (c) 2025 SuperPauly) and the runtime is **llama.cpp** (MIT,
Copyright (c) 2023-2026 The ggml authors). The full notices and the pinned
model SHA-256 are in LICENSE-THIRD-PARTY; the machine-readable pin is
resources/harrier-model.json.

## Find a paragraph you vaguely remember (Ctrl+K)

**Ctrl+K in the note pane** is a citation picker. It seeds the query from the
sentence at the cursor and returns **up to ten real paragraphs** from that
note's PDFs, each with a two-line preview and its page. The panel opens over
the note pane. Nothing is preselected: Up/Down (or a click) chooses a result,
and the source pane scrolls to and spotlights that passage live; the editor
caret does not move. **Enter** writes an Anchor for the exact span and inserts
its Markdown link at the caret, ready to keep typing. Enter without choosing a
result does nothing (the picker asks you to choose first).

It runs completely offline: a single 379 MB Harrier-OSS-v1-0.6B Q4_K_M GGUF
served by a local llama-server on 127.0.0.1. No cloud API, no chatbot, no
generated summary. The model file is pinned by size and SHA-256
(90d684bf550ca2c50de9191f6d18c5d8b20d89dba78257478eb746e88c66ecb3) in
resources/harrier-model.json and checked before every launch of the server.

Indexing and query embedding happen on a worker thread; the GUI never reads a
PDF for this. Paragraphs are stored with page-local offsets (the same
coordinates as anchors) in semantic.sqlite next to search.sqlite, and are
re-embedded only when a source's size, mtime or the model hash changes.

Setup, model/runtime locations and the licence chain are in
docs/semantic-search.md. **Settings → Appearance** chooses dark, light or the
system's scheme, at once; canvases and exports keep their stored colours.
**Settings → Paragraph model device** switches the
local model between GPU (fastest) and CPU (no CUDA required); it applies
immediately. If the model or runtime is missing, Ctrl+K explains what is
missing and falls back to the text index below.

## Text search fallback (Ctrl+K without the model)

The same palette can still search every note (title and body) and every page
of every attached source with SQLite FTS5/BM25 (titles weigh more). Results
show a snippet with the matched words in bold and open on Enter. Every word is
a prefix match (`evid` finds *evidence*) and accents are ignored. Exact phrase
matches come first; other results must contain every query word, so unrelated
pages matching only a common word are never appended. There is no query syntax
to learn and none that can break.

The index is SQLite FTS5 in `search.sqlite` next to the notes folder. It is
built on a background thread with its own connection, so indexing never
blocks typing. Queries run on their own reader thread: each keystroke
cancels the previous query, so the palette never makes typing wait. Sources are re-extracted only when a
file's size or modification time changes.

## Performance

Performance is the key requirement. `ctest` runs `perf-bench`, which drives
the real app offscreen with generated 15 MB PDFs and fails if any hot path
(note switch, render, cursor move, keystroke, PDF drag-select) exceeds its
budget. Set `MYELIN_PERF_SCALE=2` to loosen budgets on slow machines. The
app-wide invariants — Local Version History on every editable surface, speed
budgets, never flattening native content, immutable sources, quote-checked
verification, offline/private storage, atomic persistence, deterministic IDs,
Qt 6.8/LGPL licensing and the surface checklist — are documented in
[docs/fundamentals.md](docs/fundamentals.md) and guarded by `fundamentals-test`
in `ctest`.

```
cmake --build build && (cd build && ctest --output-on-failure)
```

For a sanitizer build (GCC/Clang):

```sh
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DMYELIN_SANITIZE=ON
cmake --build build-asan && (cd build-asan && ctest --output-on-failure)
```
