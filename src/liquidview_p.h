#pragma once

#include <QString>
#include <QtGlobal>

namespace LiquidDetail {
inline constexpr qreal kMarginX = 28;
inline constexpr qreal kMarginY = 20;
inline constexpr qreal kBlockGap = 10;
inline constexpr int kMaxLayouts = 400;
inline constexpr int kRefineBudgetMs = 6; // per idle slice

QString displayText(const QString &text, bool code = false, bool ocr = false);
bool blank(const QString &text);
bool wordChar(QChar c);
} // namespace LiquidDetail
