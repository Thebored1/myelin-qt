<div align="center">

# Myelin Notes

**Read papers, pin exact quotes, and write beside them.**

A fast, private desktop workspace for notes and the documents behind them.<br>
Built with C++20 and Qt 6. No account, no cloud.

[![CI](https://github.com/Thebored1/myelin-qt/actions/workflows/ci.yml/badge.svg?branch=master)](https://github.com/Thebored1/myelin-qt/actions/workflows/ci.yml)
[![License: GPL v3](https://img.shields.io/badge/license-GPLv3-blue.svg)](LICENSE)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)
![Qt 6.8 LTS](https://img.shields.io/badge/Qt-6.8%20LTS-41CD52.svg)

<img src="docs/images/liquid.png" alt="A two-column paper reflowed into one readable column with typeset formulas, beside a note that quotes it" width="100%">

</div>

## What it does

### Papers that fit your window

**Liquid** turns a PDF into one clean column that follows the width of the pane.
Columns, headings, footnotes and figures come from the page's real geometry.
Formulas are read on your computer and set as type; when the reading is in doubt,
you see the original piece of the page instead. Scanned pages work too, through
built-in OCR.

### Quotes that prove themselves

Select a sentence and pin it. The note gets a link, and the exact words light up in
the source whenever your cursor is on it. Every quote is checked against the file,
character by character. If the file changes, Myelin tells you whether the quote
moved, became ambiguous or is gone. It never guesses.

<img src="docs/images/quotes-light.png" alt="The light theme: the original PDF with highlighted quotes, and the note that links to them" width="100%">

### A canvas for work that isn't a page

Place text, drawings, shapes, images and live windows onto PDF pages on one sheet.
Then set a path of views, and readers scroll through your work in the order you chose.
Everything stays editable; nothing is flattened into a picture.

<img src="docs/images/canvas.png" alt="A canvas with a three-panel lighthouse storyboard drawn with pen strokes" width="100%">

### Everything in one place

Notes, canvases and every file they use are on Home, with search across all of them,
including the text inside scans and images.

<img src="docs/images/home.png" alt="The Home screen listing notes and a canvas" width="100%">

### And also

- **Markdown as you type:** the line you're on shows its source, the rest is formatted.
- **Find a half-remembered paragraph:** Ctrl+K searches your sources by meaning with an
  optional local model, or by words without it.
- **History that survives restarts:** undo, redo and restore for notes, canvases and PDF marks.
- **PDF marks:** highlight, draw, box and label. The PDF file itself is never changed.
- **Publish a folder, not a screenshot:** exported pages carry their sources and a script
  that lets readers check each quote.
- **Dark and light themes**, or whichever your system uses.

The [full guide](docs/guide.md) covers every feature in detail.

## Private by design

Your notes and files stay on your computer. Reading, OCR, formula recognition and search
all run locally. Myelin goes online only when you ask for a paper by DOI or arXiv ID, and it
sends no account, email or user identifier. Exported pages contain only what you chose
to publish, never your undo history.

## Build it

Myelin is built and tested on 64-bit Linux. On Debian 13:

```sh
sudo apt install build-essential cmake ninja-build qt6-base-dev qt6-pdf-dev libmd4c-dev \
  libmd4c-html0-dev libsqlite3-dev zlib1g-dev libtesseract-dev tesseract-ocr-eng fonts-inter
```

```sh
git clone https://github.com/Thebored1/myelin-qt.git
cd myelin-qt
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/myelin-notes
```

The clone is a few hundred megabytes, because the formula models are included. You need CMake
3.19 or newer, a C++20 compiler and Qt 6.8 or newer. On other platforms, pass your own pdfium
library with `-DPDFIUM_LIBRARY_SOURCE=/path/to/library`.

Meaning search needs one more download: see [semantic search](docs/semantic-search.md).

## Test it

```sh
cd build && ctest --output-on-failure
```

Speed is a tested feature. `perf-bench` drives the real app and fails if typing, scrolling,
switching notes or selecting text goes over its time budget. The budgets are set on the
development machine, so on a slower one set `MYELIN_PERF_SCALE=2`, or skip the benchmark with
`ctest -E '^performance$'`.

For a sanitizer build, add `-DMYELIN_SANITIZE=ON`.

## Learn more

| | |
|---|---|
| [Full guide](docs/guide.md) | Every feature, shortcut and file location |
| [Fundamentals](docs/fundamentals.md) | The rules every change must keep |
| [Liquid](docs/liquid-sources.md) | How pages become a reading column |
| [Canvas](docs/canvas-contract.md) | The canvas format and its guarantees |
| [Semantic search](docs/semantic-search.md) | Setting up the local paragraph model |
| [Qt version](docs/qt-lts.md) | Why Qt 6.8 LTS |

## License

Myelin Notes is Copyright (C) 2026 Thebored1, under the
[GNU General Public License, version 3 only](LICENSE).

**What you export is yours.** An [additional permission](LICENSE-EXPORT-EXCEPTION) keeps your
exported pages, and the reader code inside them, outside the GPL.

Qt is used under the LGPLv3 and linked dynamically. All other components, models and fonts are
listed with their licences in [LICENSE-THIRD-PARTY](LICENSE-THIRD-PARTY).

<sub>The screenshots show demo content made for this page.</sub>
