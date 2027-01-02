<div align="center">

# Myelin

**Make and publish serious work without flattening it.**

A drawing becomes a PNG. A figure becomes a screenshot. A quote becomes a footnote nobody checks.<br>
Myelin keeps the work whole: the sources, the layout, the drawing and the path through it.

[![CI](https://github.com/Thebored1/myelin-qt/actions/workflows/ci.yml/badge.svg?branch=master)](https://github.com/Thebored1/myelin-qt/actions/workflows/ci.yml)
[![License: GPL v3](https://img.shields.io/badge/license-GPLv3-blue.svg)](LICENSE)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)
![Qt 6.8 LTS](https://img.shields.io/badge/Qt-6.8%20LTS-41CD52.svg)

<img src="docs/images/canvas-route.webp" alt="Reading a canvas: the view starts on a whole poster of nine blue line drawings, then moves in to one drawing after another" width="100%">

<sub>One canvas in Read mode. Scrolling moves through the real sheet, along the path its author set.</sub>

</div>

Myelin is a fast, private desktop app with three parts: **canvases**, **sources** and **notes**.
Use one alone, or connect all three. It works fully offline.

## Canvas

One sheet, 1080 units wide and as tall as the work needs. Put text, drawings, shapes, images and
PDF pages anywhere on it.

<img src="docs/images/canvas-edit.webp" alt="An architecture board open for editing, with its title selected and controls for font, size, colour, rotation and opacity" width="100%">

- **Everything stays editable.** Text is text, a pen stroke is a pen stroke, and a crop is a live
  window onto the original file.
- **You direct the reading.** Frame the views you want in order, and readers scroll from one to the
  next. They can stop, look around, then pick up where they left off.
- **Sources open in place.** Open an image or PDF from the canvas, inspect the whole thing, and go
  back to the exact spot you left.
- **Show how it was made.** Keep earlier stages and rejected versions, with your reasons, and
  choose which ones readers see.

A storyboard, a research board, an editorial spread and a scrapbook are all the same canvas:

<table>
<tr>
<td width="50%"><img src="docs/images/board-storyboard.webp" alt="A hand-drawn film storyboard with numbered shots"></td>
<td width="50%"><img src="docs/images/board-tea.webp" alt="A research board with text, a timeline, maps, diagrams and a photo collage"></td>
</tr>
<tr>
<td width="50%"><img src="docs/images/board-proverbs.webp" alt="A Korean editorial spread about Bruegel's Netherlandish Proverbs, with numbered details of the painting"></td>
<td width="50%"><img src="docs/images/board-nautical-log.webp" alt="A layered nautical scrapbook on a black sheet"></td>
</tr>
</table>

## Sources

**Liquid** turns a PDF into one clean column that fits the pane. Columns, headings, footnotes and
figures come from the page's real geometry, and formulas are set as type. If a formula's reading is
in doubt, you see the original piece of the page instead. Scanned pages work too, through built-in OCR.

<img src="docs/images/liquid.webp" alt="A statistics paper reflowed into one column with typeset equations and highlighted quotes, beside a note that links to them" width="100%">

Highlight, draw, box and label on any PDF. The file itself is never changed.

## Notes

Select a sentence and pin it. The note gets a link, and the exact words light up in the source when
your cursor is on it.

<img src="docs/images/quotes.webp" alt="The light theme: three rules highlighted in a paper, and the note that quotes each of them" width="100%">

**Every quote is checked against the file, character by character.** If the file changes, Myelin
tells you whether the quote moved, became ambiguous or is gone. It never guesses.

Notes are Markdown, formatted as you type: only the line you're on shows its source.

## And also

- **Search everything:** notes, canvases and sources, including text inside scans and images.
  Ctrl+K can also search by meaning, with an optional local model.
- **History that survives restarts:** undo, redo and restore for notes, canvases and PDF marks.
- **Publish a folder, not a screenshot:** exported pages carry their sources and a script that lets
  readers check each quote.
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

Myelin is Copyright (C) 2026 Thebored1, under the
[GNU General Public License, version 3 only](LICENSE).

**What you export is yours.** An [additional permission](LICENSE-EXPORT-EXCEPTION) keeps your
exported pages, and the reader code inside them, outside the GPL.

Qt is used under the LGPLv3 and linked dynamically. All other components, models and fonts are
listed with their licences in [LICENSE-THIRD-PARTY](LICENSE-THIRD-PARTY).

<sub>**About the screenshots.** The canvases are existing boards rebuilt in Myelin to show what it can
do. Their artwork, photographs and text belong to their original authors and are not covered by this
repository's licence. The papers are "Fitting Linear Mixed-Effects Models Using lme4" (Bates,
Mächler, Bolker and Walker, [2015](https://doi.org/10.18637/jss.v067.i01)) and "Tidy Data" (Wickham,
[2014](https://doi.org/10.18637/jss.v059.i10)), Journal of Statistical Software,
[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/).</sub>
