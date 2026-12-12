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

Blocks live in `sourceblocks.sqlite` under the app data directory. A document
row holds the active text/visual recipe versions; old blocks are retained and
remain readable. A version bump inserts the new blocks and updates the
document row in one transaction, so readers never see two active sets.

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
  disagree on visible characters falls back to text-only paragraphs.
- **Figures and tables:** image objects, included graphics (form XObjects),
  clusters of vector paths, ruled tables (3+ stacked rules), shaded panels
  holding table cells, and spatial clusters of short side-by-side text become
  visual blocks; any short text lying on one (labels, tick marks, plot
  markers drawn as glyphs) belongs to it. Liquid shows them as crops of the original
  page, rendered off the GUI thread. A scanned page is one visual block.
- **Kinds:** heading (larger or bold, or a numbered section line), caption,
  note (smaller type: footnotes, affiliations), margin (running headers and
  page numbers, hidden in liquid), list, paragraph.
- **TXT / Markdown / HTML / EPUB:** paragraph blocks from the same text the
  source view shows (one shared loader, so offsets agree); long paragraphs
  are cut at a sentence end.
- Parse once on a worker thread, then served from the store. Measured on the
  attached papers: 4–48 pages in 0.05–0.5 s (about 10 ms per page).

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
