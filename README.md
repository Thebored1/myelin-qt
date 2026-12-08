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

**Ctrl+Shift+E** exports the note with the same Anchor objects into a folder:
`note.html` (with the anchor JSON embedded), `anchors.json`, copies of the
bound sources, and `verify.py`. Run `python3 verify.py` in that folder to
run the full resolution ladder against the bundled bytes (PDFs need
`pip install pypdfium2`, the same pdfium engine the app uses, so offsets line
up). In `note.html` each `[n]` checks its source hash in the browser (serve the
folder over HTTP) and runs the ladder for text sources. The reader gets the
same struct, not a rendered quote string.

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