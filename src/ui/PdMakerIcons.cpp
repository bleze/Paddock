#include "ui/PdMakerIcons.h"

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

QPixmap PdMakerIcons::tile(const QImage& img, const QString& letter, const QColor& tint, int px, qreal dpr) {
	const int dev = qRound(px * dpr);
	QPixmap out(dev, dev);
	out.fill(Qt::transparent);
	QPainter p(&out);
	p.setRenderHint(QPainter::Antialiasing);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	QPainterPath clip;
	const qreal r = dev * 0.22;
	clip.addRoundedRect(QRectF(0, 0, dev, dev), r, r);
	p.setClipPath(clip);
	if (!img.isNull()) {
		// logos are drawn for light pages; a transparent one (black on nothing) needs the backdrop
		p.fillRect(out.rect(), QColor(0xf4, 0xf5, 0xf8));
		p.drawImage(QRectF(0, 0, dev, dev), img.scaled(dev, dev, Qt::KeepAspectRatio, Qt::SmoothTransformation));
	} else {
		QColor bg = tint;
		bg.setAlphaF(0.22f);
		p.fillRect(out.rect(), PdTheme::kCard);
		p.fillRect(out.rect(), bg);
		QFont f = QGuiApplication::font();
		f.setBold(true);
		f.setPixelSize(qMax(6, int(dev * 0.55)));
		// centre the glyph's own outline: centring the line box puts a "Q" (tail below the baseline) low
		QPainterPath glyph;
		glyph.addText(0, 0, f, letter);
		const QRectF b = glyph.boundingRect();
		glyph.translate(dev / 2.0 - b.center().x(), dev / 2.0 - b.center().y());
		p.setPen(Qt::NoPen);
		p.setBrush(tint.lighter(120));
		p.drawPath(glyph);
	}
	p.end();
	out.setDevicePixelRatio(dpr);
	return out;
}
