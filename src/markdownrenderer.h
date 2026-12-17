#pragma once

#include <QString>

// Converts Markdown to HTML with md4c (MIT licensed), linked as an external
// library. No GPL-only or commercial Qt module is involved.
class MarkdownRenderer
{
public:
    static QString toHtml(const QString &markdown);
    // Export variant: raw HTML in the note is rendered as text (never as
    // markup), so a shared exported page cannot carry scripts or embeds.
    static QString toExportHtml(const QString &markdown);
    // Same, adapted to what Qt's rich-text importer understands: <del> as
    // <s>, images as their alt text (the editor doesn't load files).
    static QString toQtHtml(const QString &markdown);
};