#include "ui/PdMakerIcons.h"

#include "core/PdCodingTools.h"
#include "ui/PdTheme.h"

#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QPainter>
#include <QPainterPath>

namespace {

// a steady colour per maker for the letter tiles
QColor tintFor(const QString& key) {
	static const QColor k[] = {PdTheme::kGpu, PdTheme::kRam, PdTheme::kDisk, PdTheme::kKv, PdTheme::kOk, PdTheme::kWarn};
	return k[qHash(key.toLower()) % std::size(k)];
}

} // namespace

PdMakerIcons::PdMakerIcons(QObject* parent) : QObject(parent) {}

QPixmap PdMakerIcons::pixmap(const PdMaker& maker, int px) {
	const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
	const QString org = maker.org.toLower();
	const QString letter = maker.name.isEmpty() ? QStringLiteral("?") : maker.name.left(1).toUpper();
	const QString key = QStringLiteral("%1|%2|%3|%4").arg(org, letter).arg(px).arg(dpr);
	if (auto it = m_cache.constFind(key); it != m_cache.constEnd())
		return *it;
	const QImage logo = org.isEmpty() ? QImage() : QImage(QStringLiteral(":/makers/%1.png").arg(org));
	const QPixmap p = tile(logo, letter, tintFor(maker.name), px, dpr);
	m_cache.insert(key, p);
	return p;
}

QIcon PdMakerIcons::icon(const PdMaker& maker, int px) {
	return QIcon(pixmap(maker, px));
}

QPixmap PdMakerIcons::toolPixmap(const QString& toolId, int px) {
	static QHash<QString, QPixmap> cache;
	const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
	const QString key = QStringLiteral("%1|%2|%3").arg(toolId).arg(px).arg(dpr);
	if (auto it = cache.constFind(key); it != cache.constEnd())
		return *it;
	// tools from a model maker share its logo
	static const QHash<QString, QString> files{
		{QStringLiteral("claude"), QStringLiteral(":/tools/claude.png")},
		{QStringLiteral("opencode"), QStringLiteral(":/tools/opencode.png")},
		{QStringLiteral("aider"), QStringLiteral(":/tools/aider.png")},
		{QStringLiteral("codex"), QStringLiteral(":/makers/openai.png")},
		{QStringLiteral("qwen"), QStringLiteral(":/makers/qwen.png")},
		{QStringLiteral("grok"), QStringLiteral(":/makers/xai-org.png")},
		{QStringLiteral("vscodium"), QStringLiteral(":/tools/vscodium.png")},
		{QStringLiteral("continue"), QStringLiteral(":/tools/continue.png")},
	};
	const QString name = PdCodingTools::toolName(toolId);
	const QPixmap p = tile(QImage(files.value(toolId)), name.left(1).toUpper(), tintFor(name), px, dpr);
	cache.insert(key, p);
	return p;
}

QIcon PdMakerIcons::toolIcon(const QString& toolId, int px) {
	return QIcon(toolPixmap(toolId, px));
}

QPixmap PdMakerIcons::tile(const QImage& img, const QString& letter, const QColor& tint, int px, qreal dpr) {
	const int dev = qRound(px * dpr);
	// The square is composed first and painted once as an antialiased rounded shape. Clipping to the
	// rounded rect instead leaves hard corners, and a light backdrop then shows as a fringe around a
	// dark logo.
	QImage face(dev, dev, QImage::Format_ARGB32_Premultiplied);
	{
		QPainter f(&face);
		f.setRenderHint(QPainter::Antialiasing);
		f.setRenderHint(QPainter::SmoothPixmapTransform);
		if (!img.isNull()) {
			// logos are drawn for light pages; a transparent one (black on nothing) needs the backdrop
			const QImage logo = img.scaled(dev, dev, Qt::KeepAspectRatio, Qt::SmoothTransformation);
			// a logo with its own background (some round their corners already) gets that colour behind
			// it, so no light edge shows; a transparent one gets the light backdrop
			const QColor edge = logo.pixelColor(0, logo.height() / 2);
			f.fillRect(face.rect(), edge.alpha() == 255 ? edge : QColor(0xf4, 0xf5, 0xf8));
			f.drawImage(QRectF((dev - logo.width()) / 2.0, (dev - logo.height()) / 2.0, logo.width(), logo.height()),
						logo);
		} else {
			QColor bg = tint;
			bg.setAlphaF(0.22f);
			f.fillRect(face.rect(), PdTheme::kCard);
			f.fillRect(face.rect(), bg);
			QFont font = QGuiApplication::font();
			font.setBold(true);
			font.setPixelSize(qMax(6, int(dev * 0.55)));
			// centre the glyph's own outline: centring the line box puts a "Q" (tail below the baseline) low
			QPainterPath glyph;
			glyph.addText(0, 0, font, letter);
			const QRectF b = glyph.boundingRect();
			glyph.translate(dev / 2.0 - b.center().x(), dev / 2.0 - b.center().y());
			f.setPen(Qt::NoPen);
			f.setBrush(tint.lighter(120));
			f.drawPath(glyph);
		}
	}
	QPixmap out(dev, dev);
	out.fill(Qt::transparent);
	QPainter p(&out);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(QBrush(face));
	const qreal r = dev * 0.22;
	p.drawRoundedRect(QRectF(0, 0, dev, dev), r, r);
	p.end();
	out.setDevicePixelRatio(dpr);
	return out;
}
