#pragma once

#include <QString>

// Converts Markdown to HTML with md4c (MIT licensed), linked as an external
// library. No GPL-only or commercial Qt module is involved.
class MarkdownRenderer
{
public:
    static QString toHtml(const QString &markdown);
};