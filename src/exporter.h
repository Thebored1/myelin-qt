#pragma once

#include <QString>

#include <functional>

struct Note;
struct CanvasWork;
struct Anchor;

// Publishes a note as a self-contained folder:
//   note.html     the note, its anchors (same struct as the app) and a viewer
//   anchors.json  the anchors alone, each with its block row (page, box,
//                 text range) and the quote's rectangles on the page
//   verify.py     the resolution ladder, offline
//   sources/      only files whose licence allows redistribution
//   quotes/N.png  the quote highlighted on its page, for bundled PDFs
//
// No position is exported without its quote: block rows, rectangles and
// crops are written only for anchors whose characters were found, exactly,
// at their offsets in the author's copy at export time.
//
// Papers are linked by DOI / arXiv ID, not bundled, unless marked open
// licence. Every anchor's hash is described as what it is: a hash of the
// copy the author used.
// blockStorePath: the app's sourceblocks.sqlite (block rows for anchors).
bool exportNote(const Note &note, const QString &directory, const QString &blockStorePath,
                QString *error = nullptr);

// Publishes a Canvas Work as a self-contained folder: native current
// construction, only explicitly curated stages/alternatives, their native
// snapshots, and assets needed to render live source windows in the reader.
// Undo history and unpinned revisions are never exported.
bool exportCanvas(const CanvasWork &canvas, const QString &canvasDirectory,
                  const QString &curatedDirectory, const QString &directory,
                  QString *error = nullptr,
                  std::function<bool(const QString &, const QString &, Anchor *)> anchorLookup = {});
