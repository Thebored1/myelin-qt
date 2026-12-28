# Liquid source view and content-addressed blocks

The **Liquid** button in the source pane reflows a source into a single,
width-responsive reading column. The original file is never modified; the
PDF/text view is still one click away.

## Blocks

Every source is parsed once into blocks:

```
block_id        deterministic SHA-256 content address
doc_sha256      source bytes
recipe          "text" or "visual"
recipe_version  independent per recipe
page            source page (0-based)
box             page points; drawing only
text            exact extracted text (text blocks)
text_start/end  page-local offsets into the source page text
order, kind     reading order and heading/paragraph/list/caption/visual
```

IDs are minted from a canonical, length-prefixed encoding:

```
text:   SHA256("myelin.block.text"   + version + doc_sha + page + box + normalized_text)
visual: SHA256("myelin.block.visual" + version + doc_sha + page + box + visual_fingerprint)
```

The text and visual recipes have independent versions. A text-parser upgrade
changes only text block IDs; visual blocks keep theirs. Re-ingesting the same
bytes and recipe version uses `INSERT OR IGNORE`, so nothing churns.

Blocks live in `sourceblocks.sqlite` under the app data directory
(schema-versioned with `PRAGMA user_version`; `open()` migrates one pure
step at a time and refuses a newer file). A document row holds the current
recipe versions. The **live** set is exactly the latest extraction's blocks:
each ingest retires the recipe's previous live rows and upserts the new ones
(a block produced again takes its new order and kind) in one transaction, so
readers never see two sets. This matters within one recipe version too: when
OCR arrives for a scanned page, the page's whole-scan crop is no longer
extracted and stops showing. Retired blocks stay readable by ID for anchors
until `pruneSuperseded` drops the unreferenced ones.

## Anchors

An anchor now carries:

```
block_id + block_start/end + exact text
source_sha256
page + page-local start/end (recovery when the block store is gone)
```

Block → page and box is the only drawing path. A block span is used only if
its characters equal the anchor's text; otherwise the page-text ladder places
the quote. `source_version` was retired: the version label is derived from
the order of hashes per source.

The block ID alone is not enough; the intra-block offsets distinguish multiple
quotes in one block. When an old anchor is tapped:

1. Same document bytes only (the hash decides); the page offsets are then
   exact coordinates. Nothing is searched, so a quote that occurs twice can
   never move to the wrong copy.
2. The page span is cut at active text-block boundaries: one child anchor per
   block (**N**-way splits), each with its own block ID and offsets.
3. Every child's block text must equal the quote's characters at the same
   position, and the gaps between blocks may only be whitespace. Block and
   page coordinates must agree on the text, or nothing migrates and the
   anchor stays on its page offsets (still quote-checked).
4. The note is updated immediately (old anchor replaced by the N children and
   link tokens renumbered).

Migration happens on tap. Anchors pinned before blocks existed are linked
once in the background (same rule, single block only).

## Selection, copy and citations

Liquid text is real text, not an image:

- drag to select across one or more blocks; **Ctrl+C** copies it
- right-click offers **Copy** and **Pin quote as anchor**
- a pinned selection becomes one Anchor per selected block, carrying the
  block ID, intra-block offsets and page-local offsets
- anchors pinned in the PDF/text view highlight in liquid view and vice versa
- semantic-search results preview in whichever view is active; Enter still
  inserts the citation at the editor caret

## Extraction

- **PDF:** pdfplumber-style geometry read natively through **pdfium**
  (`third_party/pdfium`, BSD-3/Apache-2.0, prebuilt by bblanchon/pdfium-binaries).
  QtPdf does not expose per-character boxes, so pdfium is loaded directly
  (`dlopen` with `RTLD_LOCAL | RTLD_DEEPBIND`; it carries its own FreeType,
  which must never replace Qt's). Characters with their boxes become visual
  lines, lines become blocks by column, spacing, indent, font size and
  weight, and short last lines (ragged-right columns handled). A paragraph
  that runs on into the next column stays one block.
- **Offsets:** QtPdf's page text stays the authority (every anchor uses it);
  pdfium's text is aligned to it character by character. A page where the two
  disagree on more than a few visible characters falls back to text-only
  paragraphs. Characters without a code (a tall bracket built from pieces) are
  read as U+FFFE by `Pdfium::pageText`, one entry per character index: left out,
  they shifted every later character off its box and cost the page its layout.
- **Figures and tables:** image objects, included graphics (form XObjects),
  clusters of vector paths, ruled tables (3+ stacked rules), shaded panels
  holding table cells, and spatial clusters of short side-by-side text become
  visual blocks; any short text lying on one (labels, tick marks, plot
  markers drawn as glyphs) belongs to it. Liquid shows them as crops of the original
  page, rendered off the GUI thread. A scanned page is one visual block.
- **Kinds:** heading (larger or bold, or a numbered section line), caption,
  note (smaller type: footnotes, affiliations), margin (running headers and
  page numbers, hidden in liquid), list, paragraph.
- **Scans (OCR):** the OCR cache keeps Tesseract's raw page; every reader
  gets it through `OcrLayout::refine` (`src/ocrlayout.cpp`, pure, ~1.5 ms for
  a dense page), so layout fixes never re-run recognition. Refinement keeps
  Tesseract's paragraph order (it follows columns and both pages of a two-up
  scan; sorting by height would interleave them) and its lines (they follow
  skew), drops specks read as words (i-dots of italics), splits running heads
  glued to a heading, re-joins a first line Tesseract split off, and classes
  headings by letter height or capitals only when they read as words. A
  caption with no figure above it gets one: the column band between the
  nearest text above and the caption, absorbing the labels read as text.
  Across the document, short edge lines that repeat on other pages, carry a
  page number in capitals, or are only a number become margin blocks. A
  figure is placed right before its caption. Liquid shows a line-break
  hyphen of OCR text as a soft hyphen (display only).
- **Scanned tables and mathematics:** Tesseract reads a table (a contents
  page) as one paragraph per column and cannot read formulas. Column
  paragraphs whose lines share rows (never across the spine of a two-up
  scan) become one `table` paragraph, its text row by row; lines dominated
  by operators, symbols and one-letter variables become `formula`
  paragraphs, with touching pieces of a multi-line formula (fractions)
  joined. Both are shown as crops of the scan, so the layout survives; their
  OCR text stays in the page for search and is the crop's selectable,
  copyable text until the formula recogniser has read them (below).
- **Crop rendering:** every crop (Liquid, the figure lightbox, copy region)
  is rendered by `Pdfium::renderRegion`, pdfium's offset render, on a
  one-thread worker for Liquid. QtPdf's clipped render
  (`setScaledClipRect`) drew the wrong part of scanned pages at small
  scales (a one-line formula crop showed the lines below it); the
  `fundamentals` test forbids it.
- **TXT / Markdown / HTML / EPUB:** paragraph blocks from the same text the
  source view shows (one shared loader, so offsets agree); long paragraphs
  are cut at a sentence end.
- Parse once on a worker thread, then served from the store. Measured on the
  attached papers: 4–48 pages in 0.05–0.5 s (about 10 ms per page).

## Scanned formulas: LaTeX readings

Formula crops stay the scan (the scan is what the author printed); the
recogniser adds the LaTeX beneath it, as derived data like OCR text.

- **Pipeline** (`src/formulaengine.*`, worker only): the page is rendered at
  288 dpi; PP-DocLayoutV3 (PaddlePaddle, Apache-2.0) finds display and inline
  formulas and equation numbers (a scan with two book pages side by side,
  told by its print and the gap between the pages, not by the sheet's shape, is
  also searched one page at a time: at the detector's fixed 800 x 800 pixels
  the whole spread lost 63 displayed formulas of Coxeter and 1,300 in the
  text); each formula inside a formula block is cut
  out with connected-component trimming (ink mostly outside the detector box
  is whitened, glyphs the box clipped at letter spacing come back); two
  readers read it independently, Pix2Text MFR 1.5 and MFR 1.0 (MIT), both
  trained further on formulas set and worn like old books
  (`tools/formula-training`), greedy decoding with token probabilities. Where
  they differ, both also read four altered views of the crop (margins, stroke
  weight) and the most frequent reading is shown. A formula block the detector
  misses is read whole. Pre-processing is Pillow-exact (bicubic, 8-bit fixed
  point) so the C++ pipeline gives the same LaTeX as Pix2Text in Python
  (130/130 readings identical on the evaluation crops).
- **Formulas the layout misses:** the page layout (Tesseract + `OcrLayout`)
  took 440 of Coxeter's 1,543 displayed formulas for figures, prose, headings
  or margins. So every displayed formula of a scanned page is read, wherever it
  lies. In a figure or table crop its reading is simply attached. In prose, or
  where Tesseract read nothing, the page is laid out again with the formula's
  lines as a crop (`OcrLayout::withDisplays`, `SourcePane::relayoutFormulas`):
  once per page, for pages in view at once and for the rest when the source has
  been read. The page text and its offsets never change, so quotes, marks and
  search are unaffected. All 1,555 detected displays then have a crop (1,331
  before; extraction 1.4 s -> 1.5 s for the 243 scans).
- **Runtime and models:** ONNX Runtime (MIT, `third_party/onnxruntime`) is
  `dlopen`'d like pdfium. The models (185 MB, weights stored as float16) are pinned by size and
  SHA-256 in `resources/formula-models.json` and are hashed before every load.
  They ship with the app: `resources/formula-models/` in the repository,
  `share/myelin-notes/models/formula` once installed
  (`$MYELIN_FORMULA_MODELS` names another folder). The app makes no network
  request for them.
- **Lazy, visible first:** `FormulaIndex` works on the source open in
  Liquid. The Liquid view reports the pages in view (throttled, 120 ms); those
  pages are read first, then the next pages, then the rest of the source in
  order, one page at a time on a low-priority thread (half the cores, at
  most 4 inference threads, which sleep instead of spinning when idle). The
  first reader reads the page's formulas and each reading shows as soon as it
  exists; the second then reads them again for the agreement check. Measured on
  this machine under load (load average 13): a page of 16-23 formulas gets
  its first readings in 15-25 s and is fully read in about 40 s (the
  decoders have no KV cache, so long formulas cost quadratically). Every page is stored in `formula.sqlite` as soon
  as it is done (source SHA-256 + page + recipe = pipeline version and every
  model hash), so scrolling back, reopening or restarting serves stored pages
  in milliseconds without loading a model.
- **Trust:** a reading is *trusted* when both readers agree (normalised
  LaTeX: spacing, bracing, font family and environment layout ignored; bold,
  brackets, symbols and structure compared) and it renders. Otherwise it
  *needs a look*. An agreed reading also needs a look when it has a sign that
  is a known misreading (`FormulaLatex::misread`): † after a closing bracket
  (a small raised ½), or †, ♯, • on the line. Status is computed when read,
  never stored.
- **Which reading is shown** when they differ (`FormulaRecord::best`): one
  that does not render loses, then the one with fewer votes among the ten
  readings, then one with a known misreading, then the less confident.
- **Evaluation (judged by eye against the scan, 2026-12-25).**
  - *A book the readers never saw:* Lang, *Basic Mathematics* (1971), 40 random
    pages picked after the last change to the training material: 153 of 158
    displayed formulas right; 4 of the 5 wrong ones are flagged. (40 other pages
    before that change: 194 of 206; their misses, false bold in heavy type and
    the sign ≦, prompted it. No page of the book was trained on.)
  - *Coxeter:* the readers were trained on its 1,543 displayed formulas, each
    checked by eye, and read all 1,543. That shows this book is covered, not how
    other books will fare. Its in-sentence formulas (5,022, leaving out 26
    scraps of quoted words the detector took for formulas) were all looked at
    under the reading they got, the mistakes corrected in the training labels,
    and are all read right as well.
  - *A lone letter* gives the readers no scale: all 67 lone capital O's were read
    as o. `FormulaImage::withLetterCase` tells the case by the letter's height
    on its line (67 of 67, no other lone letter of the book changed wrongly).
- **Contents and index pages** of a scan are text, one printed line per line
  (block kind `listing`), never a crop. A contents page is told by its rows
  ending in a column of page numbers, or by its head (`OcrLayout::contentsRegions`,
  one region per book page), and read a second time as one block of rows at twice
  the size: the automatic page mode loses many of its numbers. Older caches drop
  only those pages (ocr.sqlite schema 2). Liquid lines the page numbers up and
  sets chapter lines bold; the text and its offsets keep a plain space. Two
  columns of words side by side are an index, not a table. The fold of a two-up
  scan is the widest empty band *near the middle*: a contents page has a wider
  one before its page numbers.
- **Formulas of pages with a text layer.** The text layer spells a displayed
  formula as a scramble ("Pk i=1 pi"), so it is a formula block: told at once by
  its fonts (TeX's mathematics faces, hardly a word, set in or in pieces), and
  by the detector once the page has been read (`pdfPageBlocks`, `displays`). Its
  equation number goes with it. Pages that show mathematics are read like scans;
  `readPdfTextPage` gives the page's letters with QtPdf offsets, so a formula in
  a sentence takes the place of exactly its characters. The page's own fonts
  decide bold, script and transpose signs, which the recognisers often drop
  (`FormulaLatex::withPageStyles`); they do so only when a reading has exactly
  the page's letters, otherwise it is left as read. Program code is never
  read (`FormulaEngine::setExcluded`).
- **Garbled text is shown as the scan.** A book page whose lines Tesseract tore
  apart (it lies askew: many paragraphs lie across each other,
  `OcrLayout::tangledPages`) becomes one picture. So does a paragraph read with
  little confidence whose words the source does not otherwise use
  (`OcrLayout::withScans`; the vocabulary is the source's own surely read words,
  so no dictionary or language is assumed); garbled mathematics becomes a formula
  crop instead, to be read and set as type. In Coxeter that is one book page
  (scan 151, left) and about 150 small pieces. The text stays searchable.
- **Set as type:** Liquid shows a trusted formula as mathematics in the reading
  font size, not as the scan (`src/liquidview_typeset.cpp`, MicroTeX). A crop is
  set as type only when all of its readings are trusted or corrected, the other
  words in it are plain (an equation number, "and"; `FormulaPlace::plainWord`),
  and no ink on it is left unexplained (`FormulaPlace::strayInk`, measured by the
  worker on its page render and stored with the page, schema 3). So drawings,
  tables and doubtful readings stay the scan. A formula inside a sentence takes
  the place of its OCR characters (`FormulaPlace::place`): the shown text has one
  hidden letter per formula, spaced out to its width, and lines grow for tall
  ones. A doubtful one is shown as that piece of the scan. Where a formula's edge
  falls inside an OCR word, or the "formula" is a quoted word, the OCR text
  stays. Display only: block text, offsets, marks, anchors and search are the
  OCR's as before; copying gives LaTeX.
- **Order of work:** a page's crops and displays are read by both readers first,
  then the formulas inside its sentences, which appear together so the text
  moves once, with the reading position held.
- **Known misreading:** a worn D∞ reads as D_x with both readers sure of it
  (2 places in Coxeter, scans 32 and 156, found when the text was first set as
  type; the checked list had them wrong). `FormulaLatex::misread` never trusts
  C_x or D_x, so the scan is shown there.
- **In Liquid:** a formula crop's text (selection, copy) is its OCR words
  around the formulas plus each formula's LaTeX (`$…$` inline, `$$…$$`
  display); "Copy formula as LaTeX" on the context menu. A crop with a
  reading that needs a look carries an amber badge; the badge or "Review
  formula…" opens the review.
- **Review and corrections:** the review (in the source pane, in place of the
  reading view; never a window of its own) shows the scan, both
  readings rendered, and a LaTeX editor with live preview. "Save correction"
  or "Looks right" stores the user's reading in `formulacorrections.sqlite`
  (user data, matched to fresh readings by overlap so it survives model
  updates) and always wins over the machine. Corrections are an editable
  surface with Local Version History (kind `formulas`, scope = source
  SHA-256): persistent undo/redo, History dialog with non-destructive
  restore, reconciliation on open, snapshots
  `{"schema_version": 1, "corrections": [...]}` (golden fixture in
  `tests/fixtures/formula_corrections_v1.json`).

## Parity with the original view

| | PDF / text view | Liquid view |
|---|---|---|
| Drag, shift-click extend, double-click word, triple-click paragraph, Ctrl+C | yes | yes |
| Ctrl+A | current page | every block |
| Pin quote (context menu) | yes | yes |
| Permanent marks for every referenced quote | yes | yes (same yellow) |
| Anchor under the cursor, status colour (verified/relocated) | yes | yes |
| Ctrl+K search preview: transient highlight, selected, cleared by a click elsewhere | yes | yes |
| Figures and tables | rendered | page crops on white, full pane width; click to enlarge |
| Zoom | Ctrl+wheel, Ctrl+= / Ctrl+- / Ctrl+0 (fit to width) | Ctrl+scroll, Ctrl+= / Ctrl+- / Ctrl+0 (100%, remembered) |
| Read/navigate | Home/End, PageUp/PageDown, Space / Shift+Space, arrows | same |
| Reading place kept when toggling | yes | yes |
| Page jump from a `[[doc:N#pP]]` link | yes | yes |

A quote that crosses paragraphs becomes one anchor per block in **both**
views, each carrying its block ID and offsets. A search paragraph that spans
two reflowed blocks highlights and selects both, just as the PDF view's one
selection overlay covers the whole span. Toggling Liquid keeps the reading
place in both directions.

Pinning a multi-block selection is one batch: one note save and one editor
update, not one per paragraph.

The PDF view cannot select across pages (QPdfSelection is page-local); use
Liquid when a quote crosses a page break.

## Embeddings

Semantic search keeps one vector per block, keyed by `block_id` alone, in
`semantic.sqlite`; `indexed_sources` maps (note, file) to a document hash.
Search joins against the document's active blocks only. The same paper in
two notes is embedded once; a recipe bump adds vectors for the new blocks.

## Performance

Liquid layout is virtualised: blocks near the viewport are laid out exactly,
the rest are estimated and refined in idle slices with the reading position
held. Benchmarked (1000 blocks): load 3 ms, resize 2 ms, scroll+paint 1.5 ms,
drag selection 0.6 ms per frame; extraction ~10 ms per page.

Pinned-quote marks in the PDF view store offsets only; QPdfSelection geometry
is resolved lazily for visible pages. Setting 1000 marks costs 0.1 ms (budget
2 ms), instead of reparsing a page per mark up front. The performance
benchmark covers this, the cross-block marks, and drag selection.
