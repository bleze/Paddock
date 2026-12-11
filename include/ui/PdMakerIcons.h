#pragma once

#include "core/PdMakers.h"

#include <QHash>
#include <QObject>
#include <QPixmap>

class QIcon;

// Makers' logos (Qwen, OpenAI, ...), built into Paddock from their Hugging Face avatars
// (resources/makers, one PNG per organisation, lower case). A maker without one gets a coloured tile
// with its first letter.
class PdMakerIcons : public QObject {
	Q_OBJECT
  public:
	explicit PdMakerIcons(QObject* parent = nullptr);

	// a rounded square of size px (logical pixels, sharp on high-DPI screens)
	[[nodiscard]] QPixmap pixmap(const PdMaker& maker, int px);
	[[nodiscard]] QIcon icon(const PdMaker& maker, int px = 16);
	// a coding tool's logo (Claude Code, OpenCode, Codex, ...); its first letter when there is none
	[[nodiscard]] static QPixmap toolPixmap(const QString& toolId, int px);
	[[nodiscard]] static QIcon toolIcon(const QString& toolId, int px = 16);

  private:
	[[nodiscard]] static QPixmap tile(const QImage& img, const QString& letter, const QColor& tint, int px, qreal dpr);

	QHash<QString, QPixmap> m_cache; // org|letter|px|dpr → finished tile
};
