#pragma once

#include "anchor.h"

#include <QByteArray>
#include <QString>
#include <QVector>

// Domain policy for binding a Canvas private Source copy to the existing
// Source-library identity. No widgets/dialogs/MainWindow here; callers gather
// known Note/Document SourceInfo inputs and display failures.
namespace SourceIdentityBinder {

struct KnownSource
{
    QString path;      // a known private copy path
    SourceInfo info;   // SourceInfo recorded for that copy
};

struct Binding
{
    SourceInfo info;   // resolved SourceInfo (known binding or detected identity)
    QByteArray sha256; // actual bytes of the private copy (never metadata cache)
    QString revision;  // immutable revision id (sha256 hex)
};

// Bind `privateCopy` to a known SourceIdentity by path or actual bytes, or
// detect an arXiv/DOI identity from the original file name / first page.
Binding bindSource(const QString &privateCopy, const QVector<KnownSource> &knownSources,
                   const QString &originalPathHint = {});

} // namespace SourceIdentityBinder
