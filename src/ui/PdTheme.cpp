#include "ui/PdTheme.h"

#include <algorithm>
#include <cmath>

#include <QAbstractSpinBox>
#include <QApplication>
#include <QPixmap>
#include <QPainter>
#include <QImage>
#include <QHash>
#include <QFontMetricsF>
#include <QBuffer>
#include <QComboBox>
#include <QSlider>
#include <QWheelEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QToolTip>
#include <QTreeView>
#include <QLabel>
#include <QPalette>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QVBoxLayout>

namespace PdTheme {

QString colorHex(const QColor& c) {
	return c.name(QColor::HexRgb);
}

namespace {
// Fusion reports 0 spacing for nested layouts; give every layout a sane gap.
class PdStyle : public QProxyStyle {
  public:
	using QProxyStyle::QProxyStyle;
	int pixelMetric(PixelMetric m, const QStyleOption* o, const QWidget* w) const override {
		switch (m) {
		case PM_LayoutHorizontalSpacing:
			return 8;
		case PM_LayoutVerticalSpacing:
			return 6;
		default:
			return QProxyStyle::pixelMetric(m, o, w);
		}
	}
	int layoutSpacing(QSizePolicy::ControlType, QSizePolicy::ControlType, Qt::Orientation o, const QStyleOption*,
					  const QWidget*) const override {
		return o == Qt::Horizontal ? 8 : 6;
	}
};
} // namespace

// The mouse wheel scrolls the page; it only changes a combo box, spin box or slider that has been clicked
// (focused) first. Otherwise scrolling a long form silently changes whatever passes under the cursor.
class PdWheelGuard : public QObject {
  public:
	using QObject::QObject;

  protected:
	bool eventFilter(QObject* obj, QEvent* e) override {
		const auto t = e->type();
		if (t != QEvent::Wheel && t != QEvent::Polish)
			return false;
		auto* w = qobject_cast<QWidget*>(obj);
		if (!w || !(qobject_cast<QComboBox*>(w) || qobject_cast<QAbstractSpinBox*>(w) || qobject_cast<QSlider*>(w)))
			return false;
		if (t == QEvent::Polish) {
			if (w->focusPolicy() == Qt::WheelFocus)
				w->setFocusPolicy(Qt::StrongFocus); // the wheel must not grab focus either
			return false;
		}
		if (w->hasFocus())
			return false;
		// ignored + filtered: Qt hands the wheel event on to the parent, i.e. the scroll area
		e->ignore();
		return true;
	}
};

void apply(QApplication& app) {
	app.installEventFilter(new PdWheelGuard(&app));
	app.setStyle(new PdStyle(QStyleFactory::create(QStringLiteral("Fusion"))));
	QPalette p;
	p.setColor(QPalette::Window, kBg);
	p.setColor(QPalette::WindowText, kText);
	p.setColor(QPalette::Base, kBase);
	p.setColor(QPalette::AlternateBase, kCard);
	p.setColor(QPalette::Text, kText);
	p.setColor(QPalette::Button, kCard);
	p.setColor(QPalette::ButtonText, kText);
	p.setColor(QPalette::ToolTipBase, kCard);
	p.setColor(QPalette::ToolTipText, kText);
	p.setColor(QPalette::Highlight, kAccent.darker(140));
	p.setColor(QPalette::HighlightedText, Qt::white);
	p.setColor(QPalette::PlaceholderText, kDim);
	p.setColor(QPalette::Link, kAccent);
	p.setColor(QPalette::Disabled, QPalette::Text, kDim.darker(130));
	p.setColor(QPalette::Disabled, QPalette::ButtonText, kDim.darker(130));
	p.setColor(QPalette::Disabled, QPalette::WindowText, kDim.darker(130));
	app.setPalette(p);

	QFont f = app.font();
	f.setFamily(QStringLiteral("Segoe UI"));
	f.setPointSizeF(9.5);
	app.setFont(f);

	const QString css = QStringLiteral(R"(
		QWidget { color: %TEXT%; }
		QMainWindow, QStackedWidget, QScrollArea, QScrollArea > QWidget > QWidget { background: %BG%; }
		QFrame#card { background: %CARD%; border: 1px solid %BORDER%; border-radius: 10px; }
		QFrame#card QLabel { background: transparent; }
		QLabel#cardTitle { font-size: 11pt; font-weight: 600; }
		QLabel#cardSubtitle, QLabel#dim { color: %DIM%; }
		QLabel#heading { font-size: 16pt; font-weight: 600; }
		QLabel#bigNumber { font-size: 20pt; font-weight: 600; }
		QFrame#sidebar { background: %BASE%; border: none; border-right: 1px solid %BORDER%; }
		QFrame#sidebar QLabel { background: transparent; }
		QListWidget#nav { background: transparent; border: none; border-radius: 0; padding-top: 2px; outline: 0;
			font-size: 10.5pt; }
		QListWidget#nav::item { padding: 10px 16px; margin: 2px 8px; border-radius: 8px; color: %DIM%; }
		QListWidget#nav::item:selected { background: #232a3a; color: %TEXT%; }
		QListWidget#nav::item:hover:!selected { background: #1b2130; }
		QPushButton { background: #222836; border: 1px solid %BORDER%; border-radius: 7px; padding: 5px 14px 7px 14px; }
		QPushButton:hover { background: #2a3142; }
		QPushButton:pressed { background: #1c2230; }
		QPushButton:disabled { color: #5c6375; background: #1a1e28; }
		QPushButton#primary { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #6f86f7, stop:1 #5866e0); color: #ffffff; border: none; font-weight: 600; }
		QPushButton#primary:hover { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #8296ff, stop:1 #6a76ee); }
		QPushButton#primary:disabled { background: #39456a; color: #7d86a0; }
		QPushButton#danger { background: #4a2228; border: 1px solid #6b2f37; color: #ffd6d6; }
		QPushButton#danger:hover { background: #5c2a31; }
		QPushButton#danger:disabled { background: #1a1e28; border-color: %BORDER%; color: #5c6375; }
		QPushButton#sideLink { background: transparent; border: none; color: %DIM%; padding: 5px 8px 6px 8px; }
		QPushButton#sideLink:hover { background: #1b2130; color: %TEXT%; }
		QPushButton#segment { border-radius: 0; padding: 5px 16px 7px 16px; color: #8b93a7; }
		QPushButton#segment:first { border-top-left-radius: 7px; border-bottom-left-radius: 7px; }
		QPushButton#segment:last { border-top-right-radius: 7px; border-bottom-right-radius: 7px; border-left: none; }
		QPushButton#segment:checked { background: #2f3a5c; color: #e6e9ef; border-color: #7c9cff; }
		QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox, QPlainTextEdit, QTextEdit, QTextBrowser {
			background: %BASE%; border: 1px solid %BORDER%; border-radius: 6px; padding: 4px 6px;
			selection-background-color: #34406a; }
		QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QComboBox:focus { border-color: %ACCENT%; }
		QLineEdit:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled, QComboBox:disabled { color: #5c6375;
			background: #12151c; }
		QComboBox QAbstractItemView { background: %CARD%; border: 1px solid %BORDER%; }
		QGroupBox { border: 1px solid %BORDER%; border-radius: 10px; margin-top: 0; padding: 34px 10px 10px 10px;
			background: %CARD%; }
		QGroupBox::title { subcontrol-origin: padding; subcontrol-position: top left; left: 14px; top: 11px;
			padding: 0; color: %TEXT%; }
		QTableView, QTreeView, QListView { background: %BASE%; border: 1px solid %BORDER%; border-radius: 6px;
			gridline-color: %BORDER%; alternate-background-color: #181c25; }
		QHeaderView::section { background: %CARD%; color: %DIM%; border: none; border-bottom: 1px solid %BORDER%;
			border-right: 1px solid %BORDER%; padding: 6px; font-weight: 600; }
		QHeaderView::section:last { border-right: none; }
		QHeaderView::section:hover { color: %TEXT%; }
		QTabWidget::pane { border: 1px solid %BORDER%; border-radius: 6px; top: -1px; }
		QTabBar::tab { background: transparent; color: %DIM%; padding: 6px 14px; border: none; }
		QTabBar::tab:selected { color: %TEXT%; border-bottom: 2px solid %ACCENT%; }
		QProgressBar { background: %BASE%; border: 1px solid %BORDER%; border-radius: 5px; text-align: center;
			height: 14px; }
		QProgressBar::chunk { background: %ACCENT%; border-radius: 4px; }
		QSlider::groove:horizontal { height: 4px; background: %BORDER%; border-radius: 2px; }
		QSlider::handle:horizontal { background: %ACCENT%; width: 14px; margin: -6px 0; border-radius: 7px; }
		QSlider::sub-page:horizontal { background: %ACCENT%; border-radius: 2px; }
		QStatusBar { background: %BASE%; border-top: 1px solid %BORDER%; color: %DIM%; }
		QStatusBar QLabel { color: %DIM%; padding: 0 8px; }
		QToolTip { background: %CARD%; color: %TEXT%; border: 1px solid %BORDER%; padding: 6px; }
		QScrollBar:vertical { background: transparent; width: 10px; margin: 0; }
		QScrollBar::handle:vertical { background: #2c3343; border-radius: 5px; min-height: 30px; }
		QScrollBar::add-line, QScrollBar::sub-line { height: 0; width: 0; }
		QScrollBar:horizontal { background: transparent; height: 10px; }
		QScrollBar::handle:horizontal { background: #2c3343; border-radius: 5px; min-width: 30px; }
		QCheckBox, QRadioButton { spacing: 8px; }
		QCheckBox::indicator {
			width: 15px; height: 15px; border: 1.5px solid #6b7590; border-radius: 4px; background: %BASE%; }
		QTreeView::indicator, QListView::indicator {
			width: 12px; height: 12px; border: 1.5px solid #6b7590; border-radius: 3px; background: %BASE%; }
		QRadioButton::indicator { width: 15px; height: 15px; border: 1.5px solid #6b7590; border-radius: 9px;
			background: %BASE%; }
		QCheckBox::indicator:hover, QRadioButton::indicator:hover, QTreeView::indicator:hover {
			border-color: %ACCENT%; }
		QCheckBox::indicator:checked, QTreeView::indicator:checked, QListView::indicator:checked {
			background: %ACCENT%; border-color: %ACCENT%; image: url(:/icons/check.svg); }
		QCheckBox::indicator:indeterminate, QTreeView::indicator:indeterminate {
			background: %ACCENT%; border-color: %ACCENT%; image: url(:/icons/partial.svg); }
		QRadioButton::indicator:checked { background: %ACCENT%; border-color: %ACCENT%; image: url(:/icons/dot.svg); }
		QCheckBox::indicator:disabled, QRadioButton::indicator:disabled { border-color: #3a4152; background: #1a1e28; }
		QCheckBox::indicator:checked:disabled { background: #39456a; border-color: #39456a; }
		QCheckBox:disabled, QRadioButton:disabled { color: #5c6375; }
		QSpinBox, QDoubleSpinBox { padding-right: 22px; }
		/* buttons sit inside the border, so the border (and its focus colour) wraps them */
		QSpinBox::up-button, QDoubleSpinBox::up-button { subcontrol-origin: padding; subcontrol-position: top right;
			width: 20px; border: none; border-left: 1px solid %BORDER%; border-bottom: 1px solid %BORDER%;
			border-top-right-radius: 5px; background: #222836; }
		QSpinBox::down-button, QDoubleSpinBox::down-button { subcontrol-origin: padding;
			subcontrol-position: bottom right; width: 20px; border: none; border-left: 1px solid %BORDER%;
			border-bottom-right-radius: 5px; background: #222836; }
		QSpinBox::up-button:hover, QSpinBox::down-button:hover, QDoubleSpinBox::up-button:hover,
			QDoubleSpinBox::down-button:hover { background: #2f3850; }
		QSpinBox::up-button:pressed, QSpinBox::down-button:pressed, QDoubleSpinBox::up-button:pressed,
			QDoubleSpinBox::down-button:pressed { background: #1c2230; }
		QSpinBox::up-arrow, QDoubleSpinBox::up-arrow { image: url(:/icons/up.svg); width: 9px; height: 9px; }
		QSpinBox::down-arrow, QDoubleSpinBox::down-arrow { image: url(:/icons/down.svg); width: 9px; height: 9px; }
		QSpinBox::up-arrow:disabled, QSpinBox::down-arrow:disabled, QDoubleSpinBox::up-arrow:disabled,
			QDoubleSpinBox::down-arrow:disabled { image: none; }
		QComboBox { padding-right: 22px; }
		QComboBox::drop-down { subcontrol-origin: padding; subcontrol-position: center right; width: 20px;
			border: none; }
		QComboBox::down-arrow { image: url(:/icons/down.svg); width: 9px; height: 9px; }
		QSplitter::handle { background: transparent; }
		QSplitter::handle:horizontal { width: 10px; image: url(:/icons/grip-v.svg); }
		QSplitter::handle:vertical { height: 10px; image: url(:/icons/grip-h.svg); }
		QSplitter::handle:hover { background: #1f2533; border-radius: 4px; }
	)");
	QString s = css;
	s.replace("%TEXT%", colorHex(kText))
		.replace("%BG%", colorHex(kBg))
		.replace("%BASE%", colorHex(kBase))
		.replace("%CARD%", colorHex(kCard))
		.replace("%BORDER%", colorHex(kBorder))
		.replace("%DIM%", colorHex(kDim))
		.replace("%ACCENT%", colorHex(kAccent));
	app.setStyleSheet(s);
}

QFrame* card(const QString& title, QWidget* parent, QVBoxLayout** body, const QString& subtitle) {
	auto* f = new QFrame(parent);
	f->setObjectName(QStringLiteral("card"));
	auto* v = new QVBoxLayout(f);
	v->setContentsMargins(16, 14, 16, 14);
	v->setSpacing(8);
	if (!title.isEmpty()) {
		auto* head = new QHBoxLayout;
		head->setSpacing(10);
		auto* icon = new QLabel(f);
		icon->setObjectName(QStringLiteral("cardIcon"));
		icon->setFixedSize(22, 22);
		icon->hide();
		head->addWidget(icon);
		auto* t = new QLabel(title, f);
		t->setObjectName(QStringLiteral("cardTitle"));
		head->addWidget(t);
		head->addStretch();
		if (!subtitle.isEmpty()) {
			auto* st = new QLabel(subtitle, f);
			st->setObjectName(QStringLiteral("cardSubtitle"));
			head->addWidget(st);
		}
		v->addLayout(head);
	}
	if (body)
		*body = v;
	return f;
}

void setCardIcon(QFrame* card, const QPixmap& icon) {
	if (auto* l = card ? card->findChild<QLabel*>(QStringLiteral("cardIcon")) : nullptr) {
		l->setPixmap(icon);
		l->setVisible(!icon.isNull());
	}
}

namespace {
// hovering a cell whose text is cut off ("…") shows the whole text, unless the item has its own tooltip
class PdElideTips : public QObject {
  public:
	explicit PdElideTips(QTreeView* view) : QObject(view), m_view(view) {}

  protected:
	bool eventFilter(QObject*, QEvent* e) override {
		if (e->type() != QEvent::ToolTip)
			return false;
		const auto* he = static_cast<QHelpEvent*>(e);
		const QModelIndex idx = m_view->indexAt(he->pos());
		if (!idx.isValid() || !idx.data(Qt::ToolTipRole).toString().isEmpty())
			return false;
		const QString text = idx.data(Qt::DisplayRole).toString();
		const QRect r = m_view->visualRect(idx);
		const int need = m_view->fontMetrics().horizontalAdvance(text) + 12 +
						 (idx.data(Qt::DecorationRole).isValid() ? 20 : 0) +
						 (idx.data(Qt::CheckStateRole).isValid() ? 22 : 0);
		if (text.isEmpty() || need <= r.width()) {
			QToolTip::hideText();
			e->ignore();
			return true;
		}
		QToolTip::showText(he->globalPos(), text, m_view->viewport(), r);
		return true;
	}

  private:
	QTreeView* m_view;
};
} // namespace

void autoColumns(QTreeView* view, int stretchColumn) {
	view->viewport()->installEventFilter(new PdElideTips(view));
	QHeaderView* h = view->header();
	h->setStretchLastSection(false);
	h->setSectionsMovable(false);
	h->setMinimumSectionSize(40);
	h->setSectionResizeMode(QHeaderView::ResizeToContents);
	// the model may not have its columns yet: apply the stretch column once it does
	const auto stretch = [view, stretchColumn] {
		QHeaderView* hh = view->header();
		const int c = stretchColumn >= 0 ? stretchColumn : hh->count() - 1;
		if (c >= 0 && c < hh->count())
			hh->setSectionResizeMode(c, QHeaderView::Stretch);
	};
	stretch();
	QObject::connect(h, &QHeaderView::sectionCountChanged, view, stretch);
	view->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
	view->setTextElideMode(Qt::ElideRight);
}

QLabel* dim(const QString& text, QWidget* parent) {
	auto* l = new QLabel(text, parent);
	l->setObjectName(QStringLiteral("dim"));
	l->setWordWrap(true);
	return l;
}

QFont headingFont() {
	// keep in step with the QLabel#heading rule in the style sheet
	QFont f = QApplication::font();
	f.setPointSizeF(16);
	f.setWeight(QFont::DemiBold);
	return f;
}

QLabel* heading(const QString& text, QWidget* parent) {
	auto* l = new QLabel(text, parent);
	l->setObjectName(QStringLiteral("heading"));
	return l;
}

QColor levelColor(PdCheck::Level l) {
	switch (l) {
	case PdCheck::Level::Ok:
		return kOk;
	case PdCheck::Level::Info:
		return kAccent;
	case PdCheck::Level::Warn:
		return kWarn;
	case PdCheck::Level::Error:
		return kError;
	}
	return kDim;
}

QString levelGlyph(PdCheck::Level l) {
	switch (l) {
	case PdCheck::Level::Ok:
		return QStringLiteral("✔");
	case PdCheck::Level::Info:
		return QStringLiteral("ℹ");
	case PdCheck::Level::Warn:
		return QStringLiteral("⚠");
	case PdCheck::Level::Error:
		return QStringLiteral("✖");
	}
	return {};
}

void setBadge(QLabel* label, const QString& text, const QColor& color, const QFont& alignTo) {
	QFont f = QApplication::font();
	f.setBold(true);
	f.setPointSizeF(f.pointSizeF() * 0.85);
	const QFontMetricsF fm(f);
	const qreal pad = 4;
	const QSizeF size(std::ceil(fm.horizontalAdvance(text) + 10), std::ceil(fm.capHeight() + 2 * pad));
	const qreal baseline = pad + fm.capHeight(); // from the pill's top
	const qreal dpr = label->devicePixelRatioF();
	QPixmap pm((size * dpr).toSize());
	pm.setDevicePixelRatio(dpr);
	pm.fill(Qt::transparent);
	{
		QPainter p(&pm);
		p.setRenderHint(QPainter::Antialiasing);
		QColor bg = color;
		bg.setAlphaF(0.18f);
		p.setPen(Qt::NoPen);
		p.setBrush(bg);
		p.drawRoundedRect(QRectF(QPointF(0, 0), size), 4, 4);
		p.setPen(color);
		p.setFont(f);
		p.drawText(QPointF((size.width() - fm.horizontalAdvance(text)) / 2, baseline), text);
	}
	label->setPixmap(pm);
	label->setAlignment(Qt::AlignLeft | Qt::AlignTop);
	label->setAccessibleName(text);
	// a top-aligned label draws its first baseline `ascent` below its top
	label->setContentsMargins(0, std::max(0, qRound(QFontMetrics(alignTo).ascent() - baseline)), 0, 0);
}

QString badge(const QString& text, const QColor& color) {
	return badge(text, color, QApplication::font());
}

QString badge(const QString& text, const QColor& color, const QFont& lineFont) {
	// Rich text can't round a span's corners, so the pill is a small picture with rounded corners,
	// drawn at the screen's pixel ratio and embedded as a data URL (cached per text and colour).
	static QHash<QString, QString> cache;
	const QString key = text + QLatin1Char('|') + color.name(QColor::HexArgb) + QLatin1Char('|') + lineFont.key();
	if (const auto it = cache.constFind(key); it != cache.constEnd())
		return it.value();
	QFont f = QApplication::font();
	f.setBold(true);
	f.setPointSizeF(f.pointSizeF() * 0.85);
	const QFontMetricsF fm(f);
	const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
	// Qt centres an inline image (vertical-align: middle) on half the surrounding font's x-height
	// above the baseline, in whole pixels; the pill's text baseline goes that far below the centre.
	const QFontMetrics lineFm(lineFont);
	const qreal capH = fm.capHeight();
	const qreal pad = 4; // around the capitals, equal above and below
	const int xh2 = lineFm.xHeight() / 2;
	const int half = int(std::ceil(std::max(capH + pad - xh2, xh2 + pad)));
	const QSizeF size(std::ceil(fm.horizontalAdvance(text) + 10), 2 * half);
	const qreal baseline = half + xh2;
	const QRectF box(0, baseline - capH - pad, size.width(), capH + 2 * pad);
	QImage img((size * dpr).toSize(), QImage::Format_ARGB32_Premultiplied);
	img.setDevicePixelRatio(dpr);
	img.fill(Qt::transparent);
	{
		QPainter p(&img);
		p.setRenderHint(QPainter::Antialiasing);
		QColor bg = color;
		bg.setAlphaF(0.18f);
		p.setPen(Qt::NoPen);
		p.setBrush(bg);
		p.drawRoundedRect(box, 4, 4);
		p.setPen(color);
		p.setFont(f);
		p.drawText(QPointF((size.width() - fm.horizontalAdvance(text)) / 2, baseline), text);
	}
	QByteArray png;
	QBuffer buf(&png);
	buf.open(QIODevice::WriteOnly);
	img.save(&buf, "PNG");
	const QString html = QStringLiteral("<img src=\"data:image/png;base64,%1\" width=\"%2\" height=\"%3\" "
										"style=\"vertical-align: middle\" alt=\"%4\">")
							 .arg(QString::fromLatin1(png.toBase64()))
							 .arg(int(size.width()))
							 .arg(int(size.height()))
							 .arg(text.toHtmlEscaped());
	cache.insert(key, html);
	return html;
}

} // namespace PdTheme
