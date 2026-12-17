#pragma once

#include <QtGlobal>

// Shared constants for the MarkdownEditor implementation units. Keeping them
// in one place preserves identical layout metrics across rendering, scrolling
// and editing.
namespace MarkdownDetail {
inline constexpr int kUndoLimit = 200;
// Note text is 90% of the UI font; headings scale from it.
inline constexpr qreal kBodyScale = 0.9;
inline constexpr qreal kCodePadding = 8; // inside code bands
inline constexpr qreal kMaxCellWidth = 340; // table columns wrap beyond this
inline constexpr qreal kHeadingScale[] = {1.0, 1.6, 1.35, 1.18, 1.08, 1.0, 1.0};
// Line height as a percentage of the font's natural height, for every line.
inline constexpr int kLineHeightPercent = 135;
inline constexpr int kHtmlCacheLimit = 1000;
} // namespace MarkdownDetail
