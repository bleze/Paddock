#pragma once

#include "core/PdPlanner.h"

#include <QFont>
#include <QColor>
#include <QString>

class QApplication;
class QFrame;
class QLabel;
class QPixmap;
class QVBoxLayout;
class QWidget;

class QTreeView;

namespace PdTheme {

inline const QColor kBg{0x0f, 0x11, 0x17};
inline const QColor kBase{0x15, 0x18, 0x20};
inline const QColor kCard{0x18, 0x1c, 0x26};
inline const QColor kBorder{0x2a, 0x30, 0x3d};
inline const QColor kText{0xe6, 0xe9, 0xef};
inline const QColor kDim{0x8b, 0x93, 0xa7};
inline const QColor kAccent{0x7c, 0x9c, 0xff};
inline const QColor kOk{0x4c, 0xc3, 0x8a};
inline const QColor kWarn{0xf0, 0xb4, 0x29};
inline const QColor kError{0xef, 0x5d, 0x5d};
inline const QColor kGpu{0x7c, 0x9c, 0xff};
inline const QColor kRam{0x46, 0xc2, 0xb8};
inline const QColor kDisk{0xe2, 0x8c, 0x4b};
inline const QColor kKv{0xb4, 0x8c, 0xf2};
inline const QColor kCompute{0x5f, 0x6b, 0x85};
inline const QColor kOther{0x4a, 0x52, 0x63};
inline const QColor kFree{0x25, 0x2b, 0x37};

void apply(QApplication& app);

// A rounded "card" with a title; returns the body layout through `body`.
QFrame* card(const QString& title, QWidget* parent, QVBoxLayout** body, const QString& subtitle = {});
QLabel* dim(const QString& text, QWidget* parent = nullptr);
// a small picture before a card's title (a maker's logo, or an icon); a null pixmap hides it
void setCardIcon(QFrame* card, const QPixmap& icon);
// Columns fit their content and follow it as rows change; the user doesn't drag them. One column
// (default: the last) takes the rest of the width and elides, with the full text as a tooltip.
void autoColumns(QTreeView* view, int stretchColumn = -1);
QLabel* heading(const QString& text, QWidget* parent = nullptr);
[[nodiscard]] QFont headingFont(); // what the style sheet gives QLabel#heading

QColor levelColor(PdCheck::Level l);
QString levelGlyph(PdCheck::Level l);
QString badge(const QString& text, const QColor& color); // rich-text pill
// the same, lined up with text in lineFont (a heading, say) instead of the app font
QString badge(const QString& text, const QColor& color, const QFont& lineFont);
// the pill as a label's picture, beside a top-aligned label in font `alignTo`; put both in the row
// with Qt::AlignTop and the pill is lowered so the two baselines meet
void setBadge(QLabel* label, const QString& text, const QColor& color, const QFont& alignTo);
QString colorHex(const QColor& c);

} // namespace PdTheme
