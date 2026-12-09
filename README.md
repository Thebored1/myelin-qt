# Myelin Notes

A small desktop notes app built with Qt Widgets.

## Features

- Create, edit and delete notes
- Search across titles and note content
- Auto-save (500 ms debounce) plus `Ctrl+S`
- Typora-style Markdown editing: the line under the cursor stays raw, everything else renders inline (headings, emphasis, lists, tables, code)
- Each note is a workspace bound to a small set of source documents
- A source pane sits to the left of the note: PDF, EPUB, HTML and text files
- Cursor-driven anchors select and jump within the source pane; dots at the bottom-left show which source is active
- One JSON file per note, saved atomically

## Source documents

Use **+ Source** above the source pane to attach a PDF, EPUB, HTML, Markdown or
text file. The paths are stored on the note (not copied into the notes
folder). Use **Remove** to detach the current source.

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
`source_sha256`, and a monotonic `source_version` for that document. It does
not store a timestamp or a bounding rectangle; rectangles are a derived
rendering cache, never the identity of the anchor.

Resolution is a ladder, never a fuzzy guess:

1. Hash matches — offsets are used directly (byte-identical source).
2. Hash differs, text found — re-anchored and shown as **relocated**.
3. Several matches with no disambiguating context — **ambiguous**.
4. Text absent — **broken**, shown as a visible state.

Even on a hash match the characters at the offsets are compared. When the
hash differs, the anchor's own page is searched first, then the other pages
(so an inserted page relocates). The anchor under the cursor is highlighted
in the PDF: green for verified, amber for relocated; ambiguous and broken are
not placed. `source_version` is bumped only when a file's hash changes.
`source_uri` is a locator hint for finding the file, never its identity.

Anchors carry their own hash and page, so a note can draw on any number of
sources independently; there is no note-wide "current source" in the data
model. The viewer shows the source for the anchor under the cursor. One
anchor is one span — a multi-sentence claim is several anchors.

The image variant (`RegionAnchor`: normalised `x/y/w/h` plus `crop_phash`)
is deliberately weak: coordinates are all an image has, and a re-export or
crop breaks region anchors. An immutable copy per version is the only
reliable option.

## Publishing

**Ctrl+Shift+E** exports the note to a folder: `note.html`, `anchors.json`,
`verify.py`, and `sources/` for the files that may be redistributed.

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
- Qt 6.5+ (Core, Gui, Widgets, Pdf, PdfWidgets)
- md4c (development package: `libmd4c-dev` on Debian/Ubuntu)
- zlib (`zlib1g-dev` on Debian/Ubuntu)

## Build and run

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/myelin-notes
```

## Where notes are stored

Notes live in `QStandardPaths::AppDataLocation/notes`, e.g.
`~/.local/share/Myelin/Myelin Notes/notes` on Linux.

## Licensing

Qt modules used, all under **LGPLv3**:

- Qt Core, Qt Gui, Qt Widgets
- Qt Pdf and Qt Pdf Widgets (Debian copyright: "LGPL-3 or GPL-2"; used under LGPLv3)

No GPL-only Qt modules (such as Qt Charts, Qt Data Visualization or
Qt Virtual Keyboard) are used. Qt is linked dynamically, as required when
using it under the LGPL.

Markdown rendering uses **md4c** (MIT licensed), zlib (zlib license) is used
for EPUB extraction, and all are linked as external libraries. No
anti-tamper or license-check code is present.

## Search (Ctrl+K)

**Ctrl+K** opens a search palette over every note (title and body) and every
page of every attached source. Results are ranked with BM25 (titles weigh
more), show a snippet with the matched words in bold, and open on Enter: a
note opens in the editor, a page hit opens its note and jumps the source pane
to that page. Every word you type is a prefix match (`evid` finds
*evidence*), accents are ignored, and words are ANDed; no query syntax to
learn and none that can break. Matching starts at two characters.

The index is SQLite FTS5 in `search.sqlite` next to the notes folder. It is
built on a background thread with its own connection, so indexing never
blocks typing. Queries run on their own reader thread: each keystroke
cancels the previous query, so the palette never makes typing wait. Sources are re-extracted only when a
file's size or modification time changes.

## Performance

Performance is the key requirement. `ctest` runs `perf-bench`, which drives
the real app offscreen with generated 15 MB PDFs and fails if any hot path
(note switch, render, cursor move, keystroke, PDF drag-select) exceeds its
budget. Set `MYELIN_PERF_SCALE=2` to loosen budgets on slow machines.

```
cmake --build build && (cd build && ctest --output-on-failure)
```
