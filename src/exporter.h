#pragma once

#include <QString>

struct Note;

// Publishes a note as a self-contained folder:
//   note.html     the note, its anchors (same struct as the app) and a viewer
//   anchors.json  the anchors alone
//   verify.py     the resolution ladder, offline
//   sources/      only files whose licence allows redistribution
//
// Papers are linked by DOI / arXiv ID, not bundled, unless marked open
// licence. Every anchor's hash is described as what it is: a hash of the
// copy the author used.
bool exportNote(const Note &note, const QString &directory, QString *error = nullptr);
