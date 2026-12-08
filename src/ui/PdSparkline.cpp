#include "ui/PdSparkline.h"

#include "core/PdHardwareMonitor.h"
#include "ui/PdTheme.h"

#include <QPainter>
#include <QPainterPath>

PdSparkline::PdSparkline(const QString& title, const QColor& color, QWidget* parent)
	: QWidget(parent), m_title(title), m_color(color) {
	setMinimumHeight(80);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void PdSparkline::paintEvent(QPaintEvent*) {
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing);
	const QRect r = rect().adjusted(0, 0, -1, -1);
	QPainterPath bg;
	bg.addRoundedRect(r, 8, 8);
	p.fillPath(bg, PdTheme::kCard);
	p.setPen(PdTheme::kBorder);
	p.drawPath(bg);

	const QFontMetrics fm = fontMetrics();
	p.setPen(PdTheme::kDim);
	p.drawText(r.adjusted(10, 6, -10, 0), Qt::AlignLeft | Qt::AlignTop, m_title);
	QFont bold = font();
	bold.setBold(true);
	p.setFont(bold);
	p.setPen(PdTheme::kText);
	p.drawText(r.adjusted(10, 6, -10, 0), Qt::AlignRight | Qt::AlignTop, m_value);
	p.setFont(font());

	const QRectF plot(r.left() + 8, r.top() + fm.height() + 12, r.width() - 16, r.height() - fm.height() - 18);
	if (m_series.size() < 2)
		return;
	double max = m_max;
	if (max <= 0)
		for (double v : m_series)
			max = std::max(max, v);
	if (max <= 0)
		max = 1;
	const int n = PdHardwareMonitor::kHistory;
	const double dx = plot.width() / (n - 1);
	const double x0 = plot.right() - dx * (m_series.size() - 1);
	QPainterPath line;
	for (int i = 0; i < m_series.size(); ++i) {
		const double x = x0 + dx * i;
		const double y = plot.bottom() - plot.height() * std::clamp(m_series[i] / max, 0.0, 1.0);
		i == 0 ? line.moveTo(x, y) : line.lineTo(x, y);
	}
	QPainterPath area = line;
	area.lineTo(plot.right(), plot.bottom());
	area.lineTo(x0, plot.bottom());
	area.closeSubpath();
	QColor fill = m_color;
	fill.setAlpha(45);
	p.fillPath(area, fill);
	p.setPen(QPen(m_color, 1.6));
	p.drawPath(line);

	if (m_limit > 0 && m_limit <= max) {
		const double y = plot.bottom() - plot.height() * (m_limit / max);
		p.setPen(QPen(PdTheme::kError, 1, Qt::DashLine));
		p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
	}
}
