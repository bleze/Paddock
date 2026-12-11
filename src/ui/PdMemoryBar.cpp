#include "ui/PdMemoryBar.h"

#include "core/PdFormat.h"
#include "ui/PdTheme.h"

#include <QPainter>
#include <QPainterPath>

PdMemoryBar::PdMemoryBar(QWidget* parent) : QWidget(parent) {
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

QSize PdMemoryBar::sizeHint() const {
	return {360, m_height};
}

QSize PdMemoryBar::minimumSizeHint() const {
	return {200, m_height};
}

int PdMemoryBar::legendRows(int width) const {
	const QFontMetrics fm = fontMetrics();
	int rows = 1, x = 0;
	for (const auto& s : m_segments) {
		if (s.value <= 0)
			continue;
		const int w = 28 + fm.horizontalAdvance(QStringLiteral("%1 %2").arg(s.label, PdFormat::bytes(s.value)));
		if (x + w > width && x > 0) {
			++rows;
			x = 0;
		}
		x += w;
	}
	return rows;
}

void PdMemoryBar::relayout() {
	const QFontMetrics fm = fontMetrics();
	const int head = fm.height() + 6;
	const int h = head + 16 + (m_legend ? 8 + legendRows(std::max(200, width())) * (fm.height() + 2) : 0);
	if (h != m_height) {
		m_height = h;
		setFixedHeight(h);
		updateGeometry();
	}
}

void PdMemoryBar::paintEvent(QPaintEvent*) {
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing);
	const QRect r = rect();
	const QFontMetrics fm = fontMetrics();

	// header: title left, caption right
	int y = 0;
	if (!m_title.isEmpty() || !m_caption.isEmpty()) {
		QFont bold = font();
		bold.setBold(true);
		p.setFont(bold);
		p.setPen(PdTheme::kText);
		p.drawText(QRect(0, 0, r.width(), fm.height()), Qt::AlignLeft | Qt::AlignVCenter, m_title);
		p.setFont(font());
		p.setPen(PdTheme::kDim);
		p.drawText(QRect(0, 0, r.width(), fm.height()), Qt::AlignRight | Qt::AlignVCenter, m_caption);
		y = fm.height() + 6;
	}

	const QRectF bar(0.5, y + 0.5, r.width() - 1.0, 14.0);
	QPainterPath clip;
	clip.addRoundedRect(bar, 5, 5);
	p.fillPath(clip, PdTheme::kFree);

	double total = 0;
	for (const auto& s : m_segments)
		total += std::max(0.0, s.value);
	const double cap = std::max(m_capacity, total);
	if (cap > 0) {
		p.save();
		p.setClipPath(clip);
		double x = bar.left();
		for (const auto& s : m_segments) {
			if (s.value <= 0)
				continue;
			const double w = bar.width() * s.value / cap;
			p.fillRect(QRectF(x, bar.top(), w, bar.height()), s.color);
			x += w;
		}
		// overflow beyond capacity: hatch it red
		if (m_capacity > 0 && total > m_capacity) {
			const double cx = bar.left() + bar.width() * m_capacity / cap;
			p.fillRect(QRectF(cx, bar.top(), bar.right() - cx, bar.height()),
					   QBrush(PdTheme::kError, Qt::BDiagPattern));
			p.setPen(QPen(PdTheme::kError, 2));
			p.drawLine(QPointF(cx, bar.top() - 2), QPointF(cx, bar.bottom() + 2));
		}
		p.restore();
		if (m_marker >= 0) {
			const double mx = bar.left() + bar.width() * std::min(1.0, m_marker / cap);
			p.setPen(QPen(PdTheme::kWarn, 2));
			p.drawLine(QPointF(mx, bar.top() - 3), QPointF(mx, bar.bottom() + 3));
		}
	}

	if (!m_legend)
		return;
	// legend
	int lx = 0;
	int ly = int(bar.bottom()) + 8;
	p.setFont(font());
	for (const auto& s : m_segments) {
		if (s.value <= 0)
			continue;
		const QString text = QStringLiteral("%1 %2").arg(s.label, PdFormat::bytes(s.value));
		const int w = 14 + fm.horizontalAdvance(text) + 14;
		if (lx + w > r.width() && lx > 0) {
			lx = 0;
			ly += fm.height() + 2;
		}
		p.setPen(Qt::NoPen);
		p.setBrush(s.color);
		// centred on the letters (between x-height and cap height above the baseline), not on the line
		// box, whose room for descenders puts the swatch visibly low
		const QFontMetricsF fmf(font());
		const qreal mid = ly + fm.ascent() - (fmf.xHeight() + fmf.capHeight()) / 4.0;
		p.drawRoundedRect(QRectF(lx, mid - 4.5, 9, 9), 2, 2);
		p.setPen(PdTheme::kDim);
		p.drawText(QRect(lx + 14, ly, w, fm.height()), Qt::AlignLeft | Qt::AlignVCenter, text);
		lx += w;
	}
	if (!m_markerLabel.isEmpty() && m_marker >= 0) {
		p.setPen(PdTheme::kWarn);
		p.drawText(QRect(lx, ly, r.width() - lx, fm.height()), Qt::AlignLeft | Qt::AlignVCenter,
				   QStringLiteral("│ ") + m_markerLabel);
	}
}
