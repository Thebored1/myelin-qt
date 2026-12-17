#pragma once

// Shared timing/preview constants for the MainWindow implementation units.
namespace MainWindowDetail {
inline constexpr int kAutoSaveDelayMs = 500;
inline constexpr int kPreviewLength = 200;
inline constexpr int kFilterDelayMs = 80;
inline constexpr int kAnchorWindowMargin = 64; // max "](anchor:" + 32-char id + ")"
} // namespace MainWindowDetail
