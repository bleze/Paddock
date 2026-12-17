#include "ui/PdModelsPage.h"

#include <QApplication>

#include "core/PdFormat.h"
#include "core/PdPlanner.h"
#include "core/PdServerProcess.h"
#include "core/PdSettings.h"
#include "core/PdToolCheck.h"
#include "ui/PdAppContext.h"
#include "ui/PdMakerIcons.h"
#include "ui/PdMemoryBar.h"
#include "ui/PdTheme.h"

#include <QButtonGroup>
#include <QScrollArea>
#include <QFrame>
#include <QRegularExpression>
#include <QFile>
#include <QTimer>
#include <QGridLayout>
#include <QComboBox>
#include <QCursor>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QLocale>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <functional>

using PdFormat::bytes;

namespace {

constexpr int kCardMinWidth = 390;
constexpr int kCardHeight = 206;
constexpr int kGap = 12; // between cards
constexpr int kPad = 16; // inside a card

enum class CardAction { StartStop, Configure, Benchmark, Alias, Open };

// the sidebar's marks for the pages these buttons open
QString benchText() {
	return QObject::tr("⏱  Benchmark");
}
QString configureText() {
	return QObject::tr("🎛  Configure");
}
QString cardStartText(bool running) {
	return running ? QObject::tr("Stop model") : PdAppContext::startText();
}
constexpr int kCardIcon = 14; // the play / stop mark on a card's button

QFont sized(qreal pt, bool bold = false) {
	QFont f = QApplication::font();
	f.setPointSizeF(pt);
	f.setBold(bold);
	return f;
}

// Paints a model card and answers clicks on its buttons and alias chip.
class CardDelegate : public QStyledItemDelegate {
  public:
	CardDelegate(PdMakerIcons* icons, std::function<const PdModelCard*(const QString&)> card,
				 std::function<void(const QString&, CardAction)> action,
				 std::function<void(const QString&, const QString&)> alias, QObject* parent)
		: QStyledItemDelegate(parent), m_icons(icons), m_card(std::move(card)), m_action(std::move(action)),
		  m_alias(std::move(alias)) {}

	struct Geo {
		QRect card, icon, name, sub, chip, facts, speed, badges, start, configure, bench;
	};

	static Geo geo(const QRect& cell, const PdModelCard& c) {
		Geo g;
		g.card = cell.adjusted(kGap / 2, kGap / 2, -kGap / 2, -kGap / 2);
		const QRect in = g.card.adjusted(kPad, kPad, -kPad, -kPad);
		g.icon = QRect(in.left(), in.top(), 44, 44);
		const QFontMetrics chipFm(sized(9, true));
		const int chipW = chipFm.horizontalAdvance(c.alias.isEmpty() ? QStringLiteral("alias") : c.alias) + 22;
		g.chip = QRect(in.right() - chipW + 1, in.top() + 1, chipW, 22);
		const int textLeft = g.icon.right() + 13;
		g.name = QRect(textLeft, in.top() - 1, g.chip.left() - 10 - textLeft, 24);
		g.sub = QRect(textLeft, in.top() + 25, in.right() - textLeft, 18);
		g.facts = QRect(in.left(), in.top() + 58, in.width(), 20);
		g.speed = QRect(in.left(), in.top() + 80, in.width(), 20);
		const QFontMetrics bfm(sized(9));
		g.badges = QRect(in.left(), in.top() + 106, in.width(), 20);
		// as wide as the longer text, so the buttons stay put when the model starts
		const int startW =
			std::max(bfm.horizontalAdvance(cardStartText(false)), bfm.horizontalAdvance(cardStartText(true))) +
			kCardIcon + 6 + 24;
		const int confW = bfm.horizontalAdvance(configureText()) + 24;
		const int benchW = bfm.horizontalAdvance(benchText()) + 24;
		g.start = QRect(in.right() - startW + 1, in.bottom() - 27, startW, 28);
		g.configure = QRect(g.start.left() - 8 - confW, g.start.top(), confW, 28);
		g.bench = QRect(g.configure.left() - 8 - benchW, g.start.top(), benchW, 28);
		return g;
	}

	QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override { return {m_width, kCardHeight}; }
	void setWidth(int w) { m_width = w; }

	void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override {
		const PdModelCard* c = m_card(idx.data(Qt::UserRole).toString());
		if (!c)
			return;
		const Geo g = geo(opt.rect, *c);
		const auto* view = qobject_cast<const QAbstractItemView*>(opt.widget);
		const QPoint mouse = view ? view->viewport()->mapFromGlobal(QCursor::pos()) : QPoint(-1, -1);
		const bool selected = opt.state & QStyle::State_Selected;
		const bool hover = g.card.contains(mouse);

		p->save();
		p->setRenderHint(QPainter::Antialiasing);
		const QRectF box = QRectF(g.card).adjusted(0.5, 0.5, -0.5, -0.5);
		p->setPen(QPen(selected ? PdTheme::kAccent : hover ? PdTheme::kBorder.lighter(150) : PdTheme::kBorder,
					   selected ? 1.6 : 1.0));
		p->setBrush(selected ? PdTheme::kCard.lighter(118) : hover ? PdTheme::kCard.lighter(108) : PdTheme::kCard);
		p->drawRoundedRect(box, 10, 10);

		p->drawPixmap(g.icon, m_icons->pixmap(c->maker, g.icon.width()));

		// name and who made it
		p->setPen(PdTheme::kText);
		p->setFont(sized(12, true));
		p->drawText(g.name, Qt::AlignLeft | Qt::AlignVCenter,
					QFontMetrics(p->font()).elidedText(c->name, Qt::ElideRight, g.name.width()));
		p->setPen(PdTheme::kDim);
		p->setFont(sized(9));
		p->drawText(g.sub, Qt::AlignLeft | Qt::AlignVCenter,
					QFontMetrics(p->font()).elidedText(c->sub, Qt::ElideRight, g.sub.width()));

		// alias chip: what tools ask for
		p->setFont(sized(9, true));
		QColor chipFill = PdTheme::kAccent;
		chipFill.setAlphaF(g.chip.contains(mouse) ? 0.32 : 0.18);
		p->setPen(Qt::NoPen);
		p->setBrush(chipFill);
		p->drawRoundedRect(QRectF(g.chip), 5, 5);
		p->setPen(PdTheme::kAccent.lighter(125));
		p->drawText(g.chip, Qt::AlignCenter, c->alias);

		p->setFont(sized(9.5));
		p->setPen(PdTheme::kText);
		p->drawText(g.facts, Qt::AlignLeft | Qt::AlignVCenter,
					QFontMetrics(p->font()).elidedText(c->facts, Qt::ElideRight, g.facts.width()));
		p->setPen(c->measured ? PdTheme::kOk : PdTheme::kDim);
		p->drawText(g.speed, Qt::AlignLeft | Qt::AlignVCenter, c->speed);

		// badges, as many as fit
		p->setFont(sized(8.5, true));
		const QFontMetrics bfm(p->font());
		int x = g.card.left() + kPad;
		for (const auto& [text, color] : c->badges) {
			const int w = bfm.horizontalAdvance(text) + 14;
			if (x + w > g.badges.right() + 1)
				break;
			const QRect r(x, g.badges.top(), w, 20);
			QColor fill = color;
			fill.setAlphaF(0.18f);
			p->setPen(Qt::NoPen);
			p->setBrush(fill);
			p->drawRoundedRect(QRectF(r), 4, 4);
			p->setPen(color);
			p->drawText(r, Qt::AlignCenter, text);
			x += w + 6;
		}

		// buttons
		p->setFont(sized(9));
		const auto button = [&](const QRect& r, const QString& text, bool primary) {
			const bool over = r.contains(mouse);
			p->setPen(primary ? Qt::NoPen : QPen(over ? PdTheme::kDim : PdTheme::kBorder.lighter(130)));
			p->setBrush(primary ? (over ? PdTheme::kAccent.lighter(112) : PdTheme::kAccent)
								: (over ? PdTheme::kBorder : PdTheme::kCard.lighter(125)));
			p->drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 7, 7);
			p->setPen(primary ? QColor(Qt::white) : PdTheme::kText);
			p->drawText(r, Qt::AlignCenter, text);
		};
		button(g.bench, benchText(), false);
		button(g.configure, configureText(), false);
		// Start / Stop in the colours of the other pages' buttons
		const bool overStart = g.start.contains(mouse);
		if (c->running) {
			p->setPen(QColor(0x6b, 0x2f, 0x37));
			p->setBrush(overStart ? QColor(0x5c, 0x2a, 0x31) : QColor(0x4a, 0x22, 0x28));
		} else {
			p->setPen(Qt::NoPen);
			p->setBrush(!c->canStart ? QColor(0x39, 0x45, 0x6a)
									 : overStart ? PdTheme::kAccent.lighter(112) : PdTheme::kAccent);
		}
		p->drawRoundedRect(QRectF(g.start).adjusted(0.5, 0.5, -0.5, -0.5), 7, 7);
		const QString text = cardStartText(c->running);
		const int textW = p->fontMetrics().horizontalAdvance(text);
		const int left = g.start.left() + (g.start.width() - textW - kCardIcon - 6) / 2;
		if (!c->canStart && !c->running)
			p->setOpacity(0.5);
		QIcon(c->running ? QStringLiteral(":/icons/stop.svg") : QStringLiteral(":/icons/play.svg"))
			.paint(p, QRect(left, g.start.center().y() - kCardIcon / 2 + 1, kCardIcon, kCardIcon));
		p->setPen(c->running ? QColor(0xff, 0xd6, 0xd6) : QColor(Qt::white));
		p->drawText(QRect(left + kCardIcon + 6, g.start.top(), textW + 2, g.start.height()),
					Qt::AlignLeft | Qt::AlignVCenter, text);
		p->restore();
	}

	bool editorEvent(QEvent* e, QAbstractItemModel*, const QStyleOptionViewItem& opt, const QModelIndex& idx) override {
		const QString id = idx.data(Qt::UserRole).toString();
		const PdModelCard* c = m_card(id);
		if (!c)
			return false;
		const auto* me = dynamic_cast<QMouseEvent*>(e);
		if (!me || me->button() != Qt::LeftButton)
			return false;
		const Geo g = geo(opt.rect, *c);
		const QPoint pos = me->position().toPoint();
		if (e->type() == QEvent::MouseButtonPress) {
			m_skipRelease = false;
		} else if (e->type() == QEvent::MouseButtonRelease) {
			// the second click of a double click: the first one already started the model, don't stop it
			if (std::exchange(m_skipRelease, false))
				return true;
			if (g.start.contains(pos)) {
				if (c->running || c->canStart)
					m_action(id, CardAction::StartStop);
				return true;
			}
			if (g.configure.contains(pos)) {
				m_action(id, CardAction::Configure);
				return true;
			}
			if (g.bench.contains(pos)) {
				m_action(id, CardAction::Benchmark);
				return true;
			}
		} else if (e->type() == QEvent::MouseButtonDblClick) {
			if (g.start.contains(pos) || g.configure.contains(pos) || g.bench.contains(pos)) {
				m_skipRelease = true;
				return true;
			}
			m_action(id, g.chip.contains(pos) ? CardAction::Alias : CardAction::Open);
			return true;
		}
		return false;
	}

	// F2 / double-click on the chip: edit the alias in place
	QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem&, const QModelIndex&) const override {
		auto* e = new QLineEdit(parent);
		e->setFont(sized(9, true));
		e->setMaxLength(40);
		return e;
	}
	void setEditorData(QWidget* editor, const QModelIndex& idx) const override {
		if (const PdModelCard* c = m_card(idx.data(Qt::UserRole).toString())) {
			static_cast<QLineEdit*>(editor)->setText(c->alias);
			static_cast<QLineEdit*>(editor)->selectAll();
		}
	}
	void setModelData(QWidget* editor, QAbstractItemModel*, const QModelIndex& idx) const override {
		m_alias(idx.data(Qt::UserRole).toString(), static_cast<QLineEdit*>(editor)->text());
	}
	void updateEditorGeometry(QWidget* editor, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override {
		const PdModelCard* c = m_card(idx.data(Qt::UserRole).toString());
		if (!c)
			return;
		QRect r = geo(opt.rect, *c).chip.adjusted(0, -3, 0, 3);
		if (r.width() < 150)
			r.setLeft(r.right() - 150);
		editor->setGeometry(r);
	}

  private:
	PdMakerIcons* m_icons;
	std::function<const PdModelCard*(const QString&)> m_card;
	std::function<void(const QString&, CardAction)> m_action;
	std::function<void(const QString&, const QString&)> m_alias;
	int m_width = kCardMinWidth;
	bool m_skipRelease = false;
};

// Cards in as many columns as fit, each as wide as the columns allow.
class CardList : public QListWidget {
  public:
	explicit CardList(QWidget* parent = nullptr) : QListWidget(parent) {
		setViewMode(QListView::IconMode);
		setMovement(QListView::Static);
		setResizeMode(QListView::Adjust);
		setFlow(QListView::LeftToRight);
		setWrapping(true);
		setUniformItemSizes(true);
		setSpacing(0);
		setSelectionMode(QAbstractItemView::SingleSelection);
		setEditTriggers(QAbstractItemView::NoEditTriggers);
		setFrameShape(QFrame::NoFrame);
		setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
		setMouseTracking(true);
		setStyleSheet(QStringLiteral("QListWidget { background: transparent; border: none; }"));
		viewport()->installEventFilter(this);
	}
	CardDelegate* cards = nullptr;

  protected:
	void resizeEvent(QResizeEvent* e) override {
		QListWidget::resizeEvent(e);
		relayout();
	}
	bool eventFilter(QObject* o, QEvent* e) override {
		if (o == viewport() && (e->type() == QEvent::MouseMove || e->type() == QEvent::Leave))
			viewport()->update(); // hover on buttons and the chip
		return QListWidget::eventFilter(o, e);
	}

  private:
	void relayout() {
		if (!cards)
			return;
		const int w = viewport()->width();
		// a little short of the exact share: the view lays out against a width that leaves room for a
		// scroll bar, and a cell too wide wraps the last card onto the next row
		const int room = w - style()->pixelMetric(QStyle::PM_ScrollBarExtent) - 4;
		const int cols = std::max(1, room / kCardMinWidth);
		const int cell = std::max(kCardMinWidth / 2, room / cols);
		if (gridSize().width() == cell)
			return;
		cards->setWidth(cell);
		setGridSize(QSize(cell, kCardHeight));
		doItemsLayout();
	}
};

} // namespace

PdModelsPage::PdModelsPage(PdAppContext* ctx, QWidget* parent) : QWidget(parent), m_ctx(ctx) {
	auto* page = new QVBoxLayout(this);
	page->setContentsMargins(24, 20, 24, 24);
	page->setSpacing(12);
	auto* head = new QHBoxLayout;
	head->addWidget(PdTheme::heading(tr("Local models")));
	head->addStretch();
	// Cards / List
	m_cardsBtn = new QPushButton(tr("Cards"));
	m_listBtn = new QPushButton(tr("List"));
	auto* group = new QButtonGroup(this);
	for (QPushButton* b : {m_cardsBtn, m_listBtn}) {
		b->setCheckable(true);
		b->setObjectName("segment");
		group->addButton(b);
	}
	m_cardsBtn->setToolTip(tr("Show the models as cards"));
	m_listBtn->setToolTip(tr("Show the models as a table, to compare and sort many files"));
	auto* seg = new QHBoxLayout;
	seg->setSpacing(0);
	seg->addWidget(m_cardsBtn);
	seg->addWidget(m_listBtn);
	head->addLayout(seg);
	head->addSpacing(12);
	m_rescan = new QPushButton(tr("Rescan"));
	auto* addDir = new QPushButton(tr("Add folder…"));
	auto* openDir = new QPushButton(tr("Open folder"));
	head->addWidget(addDir);
	head->addWidget(openDir);
	head->addWidget(m_rescan);
	page->addLayout(head);
	m_status = PdTheme::dim({});
	page->addWidget(m_status);

	auto* split = new QSplitter(Qt::Vertical);
	page->addWidget(split, 1);
	m_views = new QStackedWidget;
	split->addWidget(m_views);

	auto* cards = new CardList;
	m_cards = cards;
	auto* delegate = new CardDelegate(
		ctx->icons, [this](const QString& id) { return m_cardData.contains(id) ? &m_cardData[id] : nullptr; },
		[this](const QString& id, CardAction a) {
			switch (a) {
			case CardAction::StartStop:
				startOrStop(id);
				break;
			case CardAction::Configure:
			case CardAction::Open:
				emit m_ctx->configureModel(id);
				break;
			case CardAction::Benchmark:
				emit m_ctx->benchmarkModel(id);
				break;
			case CardAction::Alias:
				for (int i = 0; i < m_cards->count(); ++i)
					if (m_cards->item(i)->data(Qt::UserRole).toString() == id)
						m_cards->editItem(m_cards->item(i));
				break;
			}
		},
		[this](const QString& id, const QString& alias) {
			QString err;
			if (!m_ctx->setAlias(id, alias, &err) && !err.isEmpty())
				QMessageBox::warning(this, tr("Alias"), err);
			refreshAliases();
			showDetails();
		},
		cards);
	cards->cards = delegate;
	cards->setItemDelegate(delegate);
	m_views->addWidget(cards);

	m_tree = new QTreeWidget;
	m_tree->setHeaderLabels({tr("Model"), tr("Alias"), tr("Quant"), tr("Size"), tr("Architecture"), tr("Layers"),
							 tr("Experts"), tr("Max context"), tr("Status")});
	m_tree->setRootIsDecorated(false);
	m_tree->setAlternatingRowColors(true);
	m_tree->setUniformRowHeights(true);
	m_tree->setIconSize(QSize(16, 16));
	PdTheme::autoColumns(m_tree); // Status
	m_views->addWidget(m_tree);

	QVBoxLayout* b = nullptr;
	auto* detailsCard = PdTheme::card(tr("Details"), nullptr, &b);
	auto* detailRow = new QHBoxLayout;
	detailRow->setSpacing(14);
	m_detailIcon = new QLabel;
	m_detailIcon->setFixedSize(40, 40);
	detailRow->addWidget(m_detailIcon, 0, Qt::AlignTop);
	m_details = new QLabel;
	m_details->setTextFormat(Qt::RichText);
	m_details->setWordWrap(true);
	m_details->setTextInteractionFlags(Qt::TextSelectableByMouse);
	detailRow->addWidget(m_details, 1);
	b->addLayout(detailRow);
	m_composition = new PdMemoryBar;
	m_composition->setTitle(tr("What the file is made of"));
	b->addWidget(m_composition);
	auto* partsTitle = new QLabel(tr("<b>Parts</b>"));
	partsTitle->setObjectName(QStringLiteral("partsTitle"));
	partsTitle->setTextFormat(Qt::RichText);
	b->addWidget(partsTitle);
	m_parts = new QWidget;
	b->addWidget(m_parts);
	m_partsNote = PdTheme::dim({});
	m_partsNote->setWordWrap(true);
	m_partsNote->hide();
	b->addWidget(m_partsNote);
	auto* row = new QHBoxLayout;
	m_bench = new QPushButton(benchText());
	m_toolBtn = new QPushButton(tr("Check tool calls"));
	m_toolStatus = PdTheme::dim({});
	m_toolStatus->setWordWrap(true);
	m_configure = new QPushButton(configureText());
	m_startBtn = new QPushButton(PdAppContext::startText());
	m_startBtn->setIconSize(QSize(16, 16));
	connect(m_startBtn, &QPushButton::clicked, this, [this] { startOrStop(selectedId()); });
	row->addWidget(m_toolStatus, 1);
	row->addWidget(m_toolBtn);
	row->addWidget(m_bench);
	row->addWidget(m_configure);
	row->addWidget(m_startBtn);
	b->addLayout(row);
	b->addStretch();
	auto* detailsScroll = new QScrollArea; // the details grew past what a short window shows
	detailsScroll->setWidget(detailsCard);
	detailsScroll->setWidgetResizable(true);
	detailsScroll->setFrameShape(QFrame::NoFrame);
	split->addWidget(detailsScroll);
	split->setStretchFactor(0, 2);
	split->setStretchFactor(1, 3);
	split->setSizes({280, 530}); // the cards scroll; the details are long

	connect(m_rescan, &QPushButton::clicked, ctx, &PdAppContext::rescanModels);
	connect(addDir, &QPushButton::clicked, this, [this] {
		const QString d = QFileDialog::getExistingDirectory(this, tr("Folder with GGUF models"));
		if (d.isEmpty())
			return;
		QStringList dirs = m_ctx->effectiveModelDirs();
		if (!dirs.contains(d, Qt::CaseInsensitive))
			dirs << QDir::fromNativeSeparators(d);
		PdSettings::setModelDirs(dirs);
		m_ctx->rescanModels();
	});
	connect(openDir, &QPushButton::clicked, this, [this] {
		const QString id = selectedId();
		const QString dir = id.isEmpty() ? m_ctx->effectiveModelDirs().value(0) : QFileInfo(id).absolutePath();
		if (!dir.isEmpty())
			QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
	});
	connect(m_cardsBtn, &QPushButton::clicked, this, [this] { setView(QStringLiteral("cards")); });
	connect(m_listBtn, &QPushButton::clicked, this, [this] { setView(QStringLiteral("list")); });

	// cards
	// a click on empty space or Ctrl+click would leave nothing selected: keep the last model instead
	const auto keepSelection = [this] {
		const QString id = selectedId();
		if (id.isEmpty() && !m_lastSelected.isEmpty() && m_cardData.contains(m_lastSelected)) {
			select(m_lastSelected);
			return;
		}
		if (!id.isEmpty())
			m_lastSelected = id;
		showDetails();
	};
	connect(m_cards, &QListWidget::itemSelectionChanged, this, keepSelection);
	auto* f2cards = new QShortcut(QKeySequence(Qt::Key_F2), m_cards, nullptr, nullptr, Qt::WidgetShortcut);
	connect(f2cards, &QShortcut::activated, this, [this] {
		if (QListWidgetItem* it = m_cards->currentItem())
			m_cards->editItem(it);
	});
	for (auto key : {Qt::Key_Return, Qt::Key_Enter}) {
		auto* open = new QShortcut(QKeySequence(key), m_cards, nullptr, nullptr, Qt::WidgetShortcut);
		connect(open, &QShortcut::activated, this, [this] {
			if (!selectedId().isEmpty())
				emit m_ctx->configureModel(selectedId());
		});
	}

	// list: only the alias can be edited: double-click on it, or F2 anywhere on the row
	connect(m_tree, &QTreeWidget::itemSelectionChanged, this, keepSelection);
	m_tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
	auto* f2 = new QShortcut(QKeySequence(Qt::Key_F2), m_tree, nullptr, nullptr, Qt::WidgetShortcut);
	connect(f2, &QShortcut::activated, this, [this] {
		if (QTreeWidgetItem* it = m_tree->currentItem())
			m_tree->editItem(it, 1);
	});
	connect(m_tree, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* it, int col) {
		if (col == 1) {
			m_tree->editItem(it, 1);
			return;
		}
		if (!selectedId().isEmpty())
			emit m_ctx->configureModel(selectedId());
	});
	connect(m_tree, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* it, int col) {
		if (m_filling || col != 1)
			return;
		const QString id = it->data(0, Qt::UserRole).toString();
		QString err;
		if (!m_ctx->setAlias(id, it->text(1), &err) && !err.isEmpty())
			QMessageBox::warning(this, tr("Alias"), err);
		refreshAliases();
		showDetails();
	});

	connect(ctx, &PdAppContext::modelSettingsChanged, this, &PdModelsPage::refreshAliases);
	connect(ctx, &PdAppContext::activeConfigChanged, this, &PdModelsPage::refreshAliases);
	connect(ctx->server, &PdServerProcess::stateChanged, this, &PdModelsPage::refreshCards);
	connect(ctx, &PdAppContext::gatewayChanged, this, &PdModelsPage::refreshCards); // models loading next to others
	connect(m_configure, &QPushButton::clicked, this, [this] {
		if (!selectedId().isEmpty())
			emit m_ctx->configureModel(selectedId());
	});
	connect(m_bench, &QPushButton::clicked, this, [this] {
		if (!selectedId().isEmpty())
			emit m_ctx->benchmarkModel(selectedId());
	});
	m_toolCheck = new PdToolCheck(this);
	connect(m_toolBtn, &QPushButton::clicked, this, &PdModelsPage::checkTools);
	connect(m_toolCheck, &PdToolCheck::progress, m_toolStatus, &QLabel::setText);
	connect(m_toolCheck, &PdToolCheck::finished, this, [this](const QJsonObject& r) {
		const QString id = m_toolCheckId;
		m_toolCheckId.clear();
		if (r.contains("error")) {
			m_toolStatus->setText(QStringLiteral("<span style='color:%1'>%2</span>")
									  .arg(PdTheme::colorHex(PdTheme::kError), r.value("error").toString().toHtmlEscaped()));
		} else {
			m_toolStatus->clear();
			PdSettings::setToolCheck(id, r);
		}
		refreshCards();
		showDetails();
	});
	connect(ctx->server, &PdServerProcess::stateChanged, this, &PdModelsPage::showDetails); // can it be checked now
	connect(ctx, &PdAppContext::gatewayChanged, this, &PdModelsPage::showDetails);
	connect(ctx, &PdAppContext::modelsChanged, this, &PdModelsPage::rebuild);
	// the speed estimate needs the hardware; the first sample arrives after the first scan
	connect(ctx->hw, &PdHardwareMonitor::sampled, this, [this] {
		static bool once = false;
		if (once || m_cardData.isEmpty())
			return;
		once = true;
		rebuild();
	});
	setView(PdSettings::modelsView());
	rebuild();
}

void PdModelsPage::setView(const QString& view) {
	const QString keep = selectedId();
	const bool cards = view != QLatin1String("list");
	m_cardsBtn->setChecked(cards);
	m_listBtn->setChecked(!cards);
	m_views->setCurrentWidget(cards ? static_cast<QWidget*>(m_cards) : m_tree);
	PdSettings::setModelsView(cards ? QStringLiteral("cards") : QStringLiteral("list"));
	if (!keep.isEmpty())
		select(keep);
}

void PdModelsPage::select(const QString& id) {
	if (!id.isEmpty())
		m_lastSelected = id;
	const QSignalBlocker b1(m_cards), b2(m_tree);
	m_cards->clearSelection();
	m_tree->clearSelection();
	for (int i = 0; i < m_cards->count(); ++i)
		if (m_cards->item(i)->data(Qt::UserRole).toString() == id) {
			m_cards->setCurrentItem(m_cards->item(i));
			m_cards->item(i)->setSelected(true);
		}
	for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
		if (m_tree->topLevelItem(i)->data(0, Qt::UserRole).toString() == id) {
			m_tree->setCurrentItem(m_tree->topLevelItem(i));
			m_tree->topLevelItem(i)->setSelected(true);
		}
}

QString PdModelsPage::selectedId() const {
	if (m_views->currentWidget() == m_cards) {
		const auto items = m_cards->selectedItems();
		return items.isEmpty() ? QString() : items.first()->data(Qt::UserRole).toString();
	}
	const auto items = m_tree->selectedItems();
	return items.isEmpty() ? QString() : items.first()->data(0, Qt::UserRole).toString();
}

PdModelCard PdModelsPage::cardFor(const QString& id) const {
	PdModelCard c;
	const PdLocalModel* m = m_ctx->model(id);
	if (!m)
		return c;
	const auto& s = m->summary;
	c.id = id;
	c.name = s.name.isEmpty() ? m->displayName : s.name;
	c.maker = PdAppContext::makerOf(*m);
	c.sub = c.maker.name;
	if (!s.quantizedBy.isEmpty() && s.quantizedBy.compare(c.maker.name, Qt::CaseInsensitive) != 0)
		c.sub += tr(" · quantized by %1").arg(s.quantizedBy);
	c.alias = m_ctx->aliasOf(*m);

	QStringList facts;
	QString size = PdMakers::sizeFromName(c.name);
	if (size.isEmpty() && !s.sizeLabel.isEmpty() && !s.sizeLabel.contains('x'))
		size = s.sizeLabel;
	if (!size.isEmpty())
		facts << size;
	if (!s.quantLabel.isEmpty())
		facts << s.quantLabel;
	facts << bytes(double(m->sizeBytes));
	if (s.ctxTrain > 0)
		facts << tr("%1 context").arg(PdFormat::contextTokens(int(s.ctxTrain)));
	c.facts = facts.join(QStringLiteral(" · "));

	if (const double real = PdSettings::measuredTps(id); real > 0) {
		c.speed = tr("%1 tok/s measured on this PC").arg(real, 0, 'f', 0);
		c.measured = true;
	} else if (const auto& hw = m_ctx->hw->snapshot(); hw.mem.totalPhys > 0 && m->missingParts == 0) {
		PdPlannerInput in;
		in.model = m;
		in.cfg = m_ctx->configFor(*m);
		const PdHardwareSnapshot snap = m_ctx->planningSnapshot();
		in.hw = &snap;
		in.llamaExe = PdSettings::llamaServerExe();
		const double est = PdPlanner::plan(in).tokPerSec;
		if (est > 0)
			c.speed = tr("≈ %1 tok/s estimated (run a benchmark to measure)").arg(est, 0, 'f', 0);
	}

	const QString load = m_ctx->loadState(id);
	c.running = !load.isEmpty();
	c.canStart = m->missingParts == 0;
	if (m->missingParts > 0)
		c.badges.append({tr("%1 shard(s) missing").arg(m->missingParts), PdTheme::kError});
	else if (!load.isEmpty())
		c.badges.append({load == QLatin1String("loaded")	 ? tr("● Loaded")
						 : load == QLatin1String("sleeping") ? tr("◐ Sleeping")
															 : tr("Loading…"),
						 PdTheme::kAccent});
	else
		c.badges.append({tr("Ready"), PdTheme::kOk});
	const QString tools = PdSettings::toolCheck(id).value("verdict").toString();
	if (tools == QLatin1String("works"))
		c.badges.append({tr("Tools ✔"), PdTheme::kOk});
	else if (tools == QLatin1String("partly"))
		c.badges.append({tr("Tools ◐"), PdTheme::kWarn});
	else if (tools == QLatin1String("broken"))
		c.badges.append({tr("Tools ✘"), PdTheme::kError});
	if (s.isMoe())
		c.badges.append({tr("MoE %1/%2").arg(s.nExpertUsed).arg(s.nExpert), PdTheme::kRam});
	if (!m->projectorFiles.isEmpty())
		c.badges.append({tr("Vision"), PdTheme::kKv});
	if (!s.reasoningEfforts.isEmpty() || s.thinkingToggle)
		c.badges.append({tr("Reasoning"), PdTheme::kGpu});
	if (s.nextnLayers > 0 || !m->draftFiles.isEmpty())
		c.badges.append({tr("MTP"), PdTheme::kWarn});
	if (!m->sidecarFiles.isEmpty())
		c.badges.append({tr("Lookup table"), PdTheme::kDisk});
	return c;
}

void PdModelsPage::rebuild() {
	const QString keep = selectedId();
	m_rescan->setEnabled(!m_ctx->scanning);
	if (m_ctx->scanning) {
		m_status->setText(tr("Scanning %1…").arg(m_ctx->effectiveModelDirs().join(", ")));
		return;
	}
	m_filling = true;
	{
		const QSignalBlocker b1(m_cards), b2(m_tree);
		m_tree->clear();
		m_cards->clear();
	}
	m_cardData.clear();
	int models = 0;
	for (const auto& m : m_ctx->scan.models) {
		if (m.kind != PdModelKind::Model)
			continue;
		++models;
		const auto& s = m.summary;
		m_cardData.insert(m.id, cardFor(m.id));
		const PdModelCard& card = m_cardData[m.id];

		auto* ci = new QListWidgetItem(m_cards);
		ci->setData(Qt::UserRole, m.id);
		ci->setFlags(ci->flags() | Qt::ItemIsEditable);
		ci->setToolTip(QDir::toNativeSeparators(m.id));

		auto* it = new QTreeWidgetItem(m_tree);
		it->setData(0, Qt::UserRole, m.id);
		it->setText(0, m.displayName);
		it->setIcon(0, m_ctx->icons->icon(card.maker, 16));
		it->setToolTip(0, QDir::toNativeSeparators(m.id));
		it->setText(1, m_ctx->aliasOf(m));
		it->setFlags(it->flags() | Qt::ItemIsEditable);
		it->setToolTip(1, tr("The name programs ask for this model by. Double-click or press F2 to change it.\n"
							 "In Claude Code: /model %1").arg(m_ctx->aliasOf(m)));
		it->setText(2, s.quantLabel);
		it->setText(3, bytes(double(m.sizeBytes)));
		it->setText(4, s.arch);
		it->setText(5, s.nKvLayers != s.nLayer ? tr("%1 (%2 attention)").arg(s.nLayer).arg(s.nKvLayers)
											   : QString::number(s.nLayer));
		it->setText(6, s.nExpert > 0 ? tr("%1 of %2").arg(s.nExpertUsed).arg(s.nExpert) : tr("dense"));
		it->setText(7, s.ctxTrain > 0 ? PdFormat::contextTokens(int(s.ctxTrain)) : QString());
		if (m.missingParts > 0) {
			it->setText(8, tr("✖ %1 shard(s) missing").arg(m.missingParts));
			it->setForeground(8, PdTheme::kError);
		} else if (!m.sidecarFiles.isEmpty()) {
			it->setText(8, tr("✔ with table %1").arg(QFileInfo(m.sidecarFiles.first()).fileName()));
			it->setForeground(8, PdTheme::kOk);
		} else {
			it->setText(8, m.files.size() > 1 ? tr("✔ %1 shards").arg(m.files.size()) : tr("✔ ready"));
			it->setForeground(8, PdTheme::kOk);
		}
	}
	m_filling = false;
	QString status = tr("%1 model(s) in %2").arg(models).arg(m_ctx->effectiveModelDirs().join(", "));
	if (!m_ctx->scan.sidecars.isEmpty())
		status += tr(" · %1 lookup table file(s)").arg(m_ctx->scan.sidecars.size());
	if (!m_ctx->scan.errors.isEmpty())
		status += tr(" · %1 unreadable: %2").arg(m_ctx->scan.errors.size()).arg(m_ctx->scan.errors.join("; "));
	m_status->setText(status);
	QString pick = keep;
	if ((pick.isEmpty() || !m_cardData.contains(pick)) && m_tree->topLevelItemCount() > 0)
		pick = m_tree->topLevelItem(0)->data(0, Qt::UserRole).toString();
	select(pick);
	showDetails();
}

void PdModelsPage::refreshCards() {
	for (auto it = m_cardData.begin(); it != m_cardData.end(); ++it)
		*it = cardFor(it.key());
	m_cards->viewport()->update();
}

void PdModelsPage::refreshAliases() {
	m_filling = true;
	for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
		QTreeWidgetItem* it = m_tree->topLevelItem(i);
		if (const PdLocalModel* m = m_ctx->model(it->data(0, Qt::UserRole).toString())) {
			const QString a = m_ctx->aliasOf(*m);
			if (it->text(1) != a)
				it->setText(1, a);
			if (m_cardData.contains(m->id))
				m_cardData[m->id].alias = a;
		}
	}
	m_filling = false;
	m_cards->viewport()->update();
}

QString PdModelsPage::toolCheckBlocked(const QString& id) const {
	if (m_toolCheck->isRunning())
		return tr("A check is running.");
	const bool active = id.compare(m_ctx->activeConfig.modelPath, Qt::CaseInsensitive) == 0;
	if (m_ctx->loadsOnDemand() && (active || PdSettings::switchModels()))
		return {};
	if (active && m_ctx->server->state() == PdServerProcess::State::Running)
		return {};
	return active ? tr("Start the model first, or turn on load on demand.")
				  : tr("Start this model first, or turn on load on demand with model switching (Settings).");
}

void PdModelsPage::startOrStop(const QString& id) {
	if (id.isEmpty())
		return;
	if (!m_ctx->loadState(id).isEmpty()) {
		m_ctx->stopModel(id);
		return;
	}
	if (m_ctx->benchmarking) {
		QMessageBox::information(this, PdAppContext::startText(),
								 tr("A benchmark is running. Cancel it on the Benchmark page first."));
		return;
	}
	// the page stays: the card shows how far it is
	QString err;
	if (!m_ctx->loadModel(id, &err)) {
		QMessageBox::warning(this, PdAppContext::startText(), err);
		emit m_ctx->configureModel(id);
	}
}

void PdModelsPage::checkTools() {
	const PdLocalModel* m = m_ctx->model(selectedId());
	if (!m || !toolCheckBlocked(m->id).isEmpty())
		return;
	m_toolCheckId = m->id;
	const PdLaunchConfig& c = m_ctx->activeConfig;
	m_toolCheck->run(c.baseUrl(), c.apiKey, m_ctx->aliasOf(*m));
	if (!m_ctx->loadState(m->id).startsWith(QLatin1String("load")))
		m_toolStatus->setText(tr("Loading the model…"));
	showDetails();
}

// the last check's result, for the details
QString PdModelsPage::toolCheckHtml(const QString& id) const {
	const QJsonObject r = PdSettings::toolCheck(id);
	if (r.isEmpty())
		return tr("<p><b>Tool calls</b>: not checked yet. Coding agents need them; <i>Check tool calls</i> tries "
				  "them out.</p>");
	const QString v = r.value("verdict").toString();
	const QColor color = v == QLatin1String("works") ? PdTheme::kOk : v == QLatin1String("partly") ? PdTheme::kWarn
																								 : PdTheme::kError;
	QString html = QStringLiteral("<p><b style='color:%1'>%2</b> <span style='color:%3'>(checked %4)</span><br>")
					   .arg(PdTheme::colorHex(color), PdToolCheck::summary(r).toHtmlEscaped(),
							PdTheme::colorHex(PdTheme::kDim),
							QLocale().toString(QDateTime::fromString(r.value("when").toString(), Qt::ISODate),
											   QLocale::ShortFormat));
	if (v == QLatin1String("works")) { // all passed: one line
		QStringList times;
		for (const auto& v2 : r.value("steps").toArray())
			times << tr("%1 %2 s")
						 .arg(v2.toObject().value("name").toString().toHtmlEscaped())
						 .arg(v2.toObject().value("ms").toDouble() / 1000.0, 0, 'f', 1);
		return html + QStringLiteral("<span style='color:%1'>%2</span></p>")
						  .arg(PdTheme::colorHex(PdTheme::kDim), times.join(QStringLiteral(" · ")));
	}
	for (const auto& v2 : r.value("steps").toArray()) {
		const QJsonObject st = v2.toObject();
		const bool ok = st.value("ok").toBool(), skipped = st.value("skipped").toBool();
		html += QStringLiteral("<span style='color:%1'>%2</span> %3%4<br>")
					.arg(PdTheme::colorHex(ok ? PdTheme::kOk : skipped ? PdTheme::kDim : PdTheme::kError),
						 ok ? QStringLiteral("✔") : skipped ? QStringLiteral("–") : QStringLiteral("✘"),
						 st.value("name").toString().toHtmlEscaped(),
						 ok ? tr(" · %1 s").arg(st.value("ms").toDouble() / 1000.0, 0, 'f', 1)
							: QStringLiteral(": ") + st.value("detail").toString().toHtmlEscaped());
	}
	if (v != QLatin1String("works"))
		html += tr("<span style='color:%1'>Coding agents may stall or loop with this model. A newer GGUF of it, or a "
				   "newer llama.cpp, often fixes its chat template.</span>")
					.arg(PdTheme::colorHex(PdTheme::kDim));
	return html + QStringLiteral("</p>");
}

namespace {
// "IQ4_NL", "Q8_0"... from a file name or its main tensor type
QString precisionOf(const PdLocalModel& f) {
	static const QRegularExpression q(QStringLiteral("(BF16|F16|F32|Q8_0|Q6_K|Q5_1|Q5_K|Q4_K|IQ4_NL|IQ4_XS|Q4_0)"),
									  QRegularExpression::CaseInsensitiveOption);
	const auto m = q.match(QFileInfo(f.id).fileName());
	return m.hasMatch() ? m.captured(1).toUpper() : f.summary.mainType.toUpper();
}
// how precise a lookup table is, in words
QString tableWords(const QString& precision) {
	if (precision == QLatin1String("BF16") || precision == QLatin1String("F16") || precision == QLatin1String("F32"))
		return QObject::tr("lossless");
	if (precision.startsWith(QLatin1String("Q8")))
		return QObject::tr("high precision");
	if (precision.startsWith(QLatin1String("Q5")) || precision.startsWith(QLatin1String("Q6")))
		return QObject::tr("more precise");
	return QObject::tr("standard");
}
} // namespace

void PdModelsPage::saveParts(const QString& id, const std::function<void(PdLaunchConfig&)>& change) {
	const PdLocalModel* m = m_ctx->model(id);
	if (!m)
		return;
	PdLaunchConfig c = m_ctx->configFor(*m);
	change(c);
	PdSettings::setLaunchConfig(id, c);
	emit m_ctx->modelSettingsChanged(id);
	m_partsNoteId = id;
	m_partsNote->setText(m_ctx->loadState(id).isEmpty()
							 ? tr("Saved. The model uses it from its next start.")
							 : tr("Saved. The model is running now: stop it and start it again to use the change."));
	m_partsNote->show();
	QTimer::singleShot(0, this, &PdModelsPage::showDetails);
}

void PdModelsPage::fillParts(const PdLocalModel& m) {
	delete m_parts->layout();
	qDeleteAll(m_parts->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly));
	auto* g = new QGridLayout(m_parts);
	g->setContentsMargins(0, 0, 0, 0);
	g->setHorizontalSpacing(12);
	g->setVerticalSpacing(6);
	g->setColumnStretch(2, 1);
	if (m.id.compare(m_partsNoteId, Qt::CaseInsensitive) != 0)
		m_partsNote->hide();
	m_parts->parentWidget()->findChild<QLabel*>(QStringLiteral("partsTitle"))->setVisible(!m.id.isEmpty());
	if (m.id.isEmpty())
		return;
	const PdLaunchConfig cfg = m_ctx->configFor(m);
	int row = 0;
	auto label = [](const QString& t) {
		auto* l = new QLabel(t);
		l->setStyleSheet(QStringLiteral("color:%1").arg(PdTheme::colorHex(PdTheme::kDim)));
		return l;
	};
	auto note = [](const QString& html) {
		auto* l = new QLabel(html);
		l->setTextFormat(Qt::RichText);
		l->setWordWrap(true);
		return l;
	};
	auto addRow = [&](const QString& role, QWidget* choice, const QString& html) {
		QLabel* l = label(role);
		QLabel* n = note(html);
		if (choice) {
			// the first line of text level with the text in the combo box
			const int pad = std::max(0, (choice->sizeHint().height() - l->fontMetrics().height()) / 2);
			l->setContentsMargins(0, pad, 0, 0);
			n->setContentsMargins(0, pad, 0, 0);
			g->addWidget(choice, row, 1, Qt::AlignTop);
		}
		g->addWidget(l, row, 0, Qt::AlignTop);
		g->addWidget(n, row, choice ? 2 : 1, 1, choice ? 1 : 2, Qt::AlignTop);
		++row;
	};
	const QString dim = PdTheme::colorHex(PdTheme::kDim), warn = PdTheme::colorHex(PdTheme::kWarn),
				  ok = PdTheme::colorHex(PdTheme::kOk), err = PdTheme::colorHex(PdTheme::kError);
	struct Unused {
		QString path, why;
	};
	QList<Unused> unused;

	// the model itself
	{
		QString html = QStringLiteral("%1 · %2").arg(m.summary.quantLabel.toHtmlEscaped(), bytes(double(m.sizeBytes)));
		if (m.splitCount > 1)
			html += tr(" · %1 of %2 parts").arg(m.files.size()).arg(m.splitCount);
		if (m.missingParts > 0)
			html += tr("<br><span style='color:%1'>Part %2 of %3 is missing. Download it on the Hugging Face page "
					   "(Paddock finds it in any model folder).</span>")
						.arg(err)
						.arg(m.splitCount)
						.arg(m.splitCount);
		addRow(tr("Model"), nullptr, html);
	}

	// lookup tables (Unsloth engram): the set's own last part, or a table file passed with --ple
	QList<const PdLocalModel*> tables;
	for (const auto& t : m_ctx->scan.sidecars)
		if (PdAppContext::tableFits(m, t))
			tables << &t;
	if (!tables.isEmpty() || m.summary.perLayerTableBytes > 0) {
		// the set's own table part: the last one, when it holds only the table
		QString ownPart;
		if (m.splitCount > 1 && m.files.size() == m.splitCount && m.summary.perLayerTableBytes > 0)
			ownPart = m.files.last();
		auto* combo = new QComboBox;
		if (!ownPart.isEmpty())
			combo->addItem(tr("Included with the model · %1").arg(bytes(double(QFileInfo(ownPart).size()))), QString());
		for (const auto* t : tables)
			combo->addItem(tr("%1 (%2) · %3").arg(tableWords(precisionOf(*t)), precisionOf(*t), bytes(double(t->sizeBytes))),
						   t->id);
		const QString chosen = cfg.pleFiles.value(0);
		combo->setCurrentIndex(std::max(0, combo->findData(chosen, Qt::UserRole, Qt::MatchFixedString)));
		// what the chosen one costs here: whatever doesn't fit in RAM is read from the SSD for every token
		PdPlannerInput in;
		in.model = &m;
		in.hw = &m_ctx->hw->snapshot();
		in.cfg = cfg;
		in.llamaExe = QStringLiteral("x");
		const PdPlan p = PdPlanner::plan(in);
		QString html = tr("Tables the model looks words up in, kept in system RAM. A more precise table is slightly "
						  "closer to the original model (a small difference in practice) but needs more RAM, and "
						  "whatever doesn't fit is read from the SSD for every word, which slows replies.");
		qint64 chosenSize = chosen.isEmpty() ? QFileInfo(ownPart).size() : QFileInfo(chosen).size();
		bool smaller = false;
		for (const auto* t : tables)
			smaller = smaller || t->sizeBytes < chosenSize;
		if (!chosen.isEmpty() && !ownPart.isEmpty())
			smaller = smaller || QFileInfo(ownPart).size() < chosenSize;
		if (p.tableOverflow > 0)
			html += tr("<br><span style='color:%1'>Doesn't fully fit in RAM next to the rest: ≈ %2 is read from the "
					   "SSD, +%3 ms per token. %4</span>")
						.arg(warn, bytes(double(p.tableOverflow)))
						.arg(p.tableMsPerTok, 0, 'f', 1)
						.arg(smaller ? tr("A smaller table is faster.")
									 : tr("This is the smallest table; more free RAM (fewer programs open) helps."));
		else if (p.valid)
			html += tr("<br><span style='color:%1'>Fits in RAM here.</span>").arg(ok);
		if (combo->count() == 1)
			combo->setEnabled(false);
		const QString id = m.id;
		connect(combo, &QComboBox::currentIndexChanged, this, [this, combo, id] {
			const QString t = combo->currentData().toString();
			saveParts(id, [t](PdLaunchConfig& c) { c.pleFiles = t.isEmpty() ? QStringList() : QStringList{t}; });
		});
		addRow(tr("Lookup tables"), combo, html);
		for (const auto* t : tables)
			if (t->id.compare(chosen, Qt::CaseInsensitive) != 0)
				unused.append({t->id, tr("lookup table not chosen")});
		if (!ownPart.isEmpty() && !chosen.isEmpty())
			unused.append({ownPart, tr("the model's own table, replaced by the one chosen above")});
	}

	// vision
	if (!m.projectorFiles.isEmpty()) {
		auto* combo = new QComboBox;
		combo->addItem(tr("Off"), QString());
		for (const auto& f : m.projectorFiles)
			if (const PdLocalModel* pm = m_ctx->model(f))
				combo->addItem(QStringLiteral("%1 · %2").arg(precisionOf(*pm), bytes(double(pm->sizeBytes))), f);
		combo->setCurrentIndex(std::max(0, combo->findData(cfg.mmprojPath, Qt::UserRole, Qt::MatchFixedString)));
		const QString id = m.id;
		connect(combo, &QComboBox::currentIndexChanged, this, [this, combo, id] {
			const QString f = combo->currentData().toString();
			saveParts(id, [f](PdLaunchConfig& c) { c.mmprojPath = f; });
		});
		addRow(tr("Vision"), combo,
			   tr("Lets the model read images (screenshots, photos). Costs its size in VRAM, plus a little while "
				  "an image is read."));
		for (const auto& f : m.projectorFiles)
			if (f.compare(cfg.mmprojPath, Qt::CaseInsensitive) != 0)
				unused.append({f, cfg.mmprojPath.isEmpty() ? tr("vision is off") : tr("another projector is chosen")});
	}

	// speed-up: multi-token prediction, built into the model or a separate head file
	if (m.summary.nextnLayers > 0 || !m.draftFiles.isEmpty()) {
		auto* combo = new QComboBox;
		combo->addItem(tr("Off"), QStringLiteral("off"));
		if (m.summary.nextnLayers > 0)
			combo->addItem(tr("Built into the model"), QStringLiteral("builtin"));
		for (const auto& f : m.draftFiles)
			combo->addItem(tr("Separate head %1 · %2").arg(QFileInfo(f).completeBaseName(), bytes(double(QFileInfo(f).size()))),
						   f);
		QString current;
		if (cfg.specType == QLatin1String("none"))
			current = QStringLiteral("off");
		else if (cfg.specType == QLatin1String("draft-mtp"))
			current = cfg.draftModel.isEmpty() ? QStringLiteral("builtin") : cfg.draftModel;
		int idx = combo->findData(current, Qt::UserRole, Qt::MatchFixedString);
		if (idx < 0) {
			combo->addItem(tr("Other (%1, set on the Configure page)").arg(cfg.specType), QStringLiteral("other"));
			idx = combo->count() - 1;
		}
		combo->setCurrentIndex(idx);
		const QString id = m.id;
		connect(combo, &QComboBox::currentIndexChanged, this, [this, combo, id] {
			const QString v = combo->currentData().toString();
			if (v == QLatin1String("other"))
				return;
			saveParts(id, [v](PdLaunchConfig& c) {
				if (v == QLatin1String("off")) {
					c.specType = QStringLiteral("none");
					c.draftModel.clear();
				} else {
					c.specType = QStringLiteral("draft-mtp");
					c.draftModel = v == QLatin1String("builtin") ? QString() : v;
				}
			});
		});
		addRow(tr("Speed-up"), combo,
			   tr("Guesses a few words ahead and checks them in one go: same answers, usually faster. A separate "
				  "head costs its size in VRAM (on a full GPU that moves part of the model to RAM) and only helps if "
				  "it guesses better than the built-in one: benchmark both."));
		for (const auto& f : m.draftFiles)
			if (cfg.specType != QLatin1String("draft-mtp") || f.compare(cfg.draftModel, Qt::CaseInsensitive) != 0)
				unused.append({f, tr("speed-up head not chosen")});
	}

	// files of this model nothing uses
	if (!unused.isEmpty()) {
		qint64 total = 0;
		for (const auto& u : unused)
			total += QFileInfo(u.path).size();
		auto* box = new QWidget;
		auto* v = new QVBoxLayout(box);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(4);
		for (const auto& u : unused) {
			auto* line = new QHBoxLayout;
			auto* l = note(QStringLiteral("%1 · %2 <span style='color:%3'>(%4)</span>")
							   .arg(QFileInfo(u.path).fileName().toHtmlEscaped(), bytes(double(QFileInfo(u.path).size())),
									dim, u.why.toHtmlEscaped()));
			l->setToolTip(QDir::toNativeSeparators(u.path));
			auto* del = new QPushButton(tr("Move to Recycle Bin"));
			const QString path = u.path;
			connect(del, &QPushButton::clicked, this, [this, path] {
				if (QMessageBox::question(this, tr("Move to Recycle Bin"),
										  tr("Move %1 (%2) to the Recycle Bin?")
											  .arg(QFileInfo(path).fileName(), bytes(double(QFileInfo(path).size())))) !=
					QMessageBox::Yes)
					return;
				if (!QFile::moveToTrash(path)) {
					QMessageBox::warning(this, tr("Move to Recycle Bin"),
										 tr("Could not move %1. Is it in use by a running server?")
											 .arg(QDir::toNativeSeparators(path)));
					return;
				}
				m_ctx->rescanModels();
			});
			line->addWidget(l, 1);
			line->addWidget(del);
			v->addLayout(line);
		}
		addRow(tr("Not used"), nullptr,
			   tr("<span style='color:%1'>%2 on disk that this model doesn't load with these choices:</span>")
				   .arg(warn, bytes(double(total))));
		g->addWidget(box, row++, 1, 1, 2);
	}
}

void PdModelsPage::showDetails() {
	const PdLocalModel* m = m_ctx->model(selectedId());
	m_configure->setEnabled(m != nullptr);
	const bool running = m && !m_ctx->loadState(m->id).isEmpty();
	m_startBtn->setText(running ? tr("Stop model") : PdAppContext::startText());
	m_startBtn->setIcon(QIcon(running ? QStringLiteral(":/icons/stop.svg") : QStringLiteral(":/icons/play.svg")));
	m_startBtn->setEnabled(running || (m && m->missingParts == 0));
	m_startBtn->setObjectName(running ? "danger" : "primary");
	m_startBtn->style()->unpolish(m_startBtn);
	m_startBtn->style()->polish(m_startBtn);
	m_bench->setEnabled(m != nullptr && m->missingParts == 0);
	const QString blocked = m ? toolCheckBlocked(m->id) : QString();
	m_toolBtn->setEnabled(m != nullptr && m->missingParts == 0 && blocked.isEmpty());
	m_toolBtn->setText(m_toolCheck->isRunning() ? tr("Checking…") : tr("Check tool calls"));
	m_toolBtn->setToolTip(!blocked.isEmpty() ? blocked
											 : tr("Sends three short requests with a made-up tool and checks that the "
												  "model calls it properly and uses its result, through both the "
												  "OpenAI and the Anthropic API. Takes a few seconds once loaded."));
	if (!m) {
		m_detailIcon->clear();
		m_details->setText(m_ctx->scan.models.isEmpty()
							   ? tr("No models found yet. Add a folder, or download one from the Hugging Face page.")
							   : QString());
		m_composition->setSegments({});
		fillParts(PdLocalModel{});
		return;
	}
	const auto& s = m->summary;
	const PdMaker maker = PdAppContext::makerOf(*m);
	m_detailIcon->setPixmap(m_ctx->icons->pixmap(maker, 40));
	m_detailIcon->setToolTip(tr("Made by %1").arg(maker.name));
	const double kv = PdPlanner::kvBytesPerToken(s, "q8_0", "q8_0");
	QStringList files;
	for (const auto& f : m->files)
		files << QFileInfo(f).fileName().toHtmlEscaped();
	for (const auto& f : m->sidecarFiles)
		files << QFileInfo(f).fileName().toHtmlEscaped() + tr(" <i>(via --ple)</i>");
	const auto titleFont = [] { // the 12pt bold name the pill sits next to
		QFont f = QApplication::font();
		f.setPointSizeF(12);
		f.setBold(true);
		return f;
	};
	QString html = QStringLiteral("<b style='font-size:12pt'>%1</b>&nbsp;&nbsp;%2<br>")
					   .arg(s.name.toHtmlEscaped(), s.quantizedBy.isEmpty()
														? QString()
														: PdTheme::badge(tr("by %1").arg(s.quantizedBy),
																		 PdTheme::kAccent, titleFont()));
	html += tr("<table cellspacing=4>"
			   "<tr><td style='color:#8b93a7'>Made by</td><td>%10</td></tr>"
			   "<tr><td style='color:#8b93a7'>Files</td><td>%1</td></tr>"
			   "<tr><td style='color:#8b93a7'>Architecture</td><td>%2 · %3 layers%4%5</td></tr>"
			   "<tr><td style='color:#8b93a7'>Experts</td><td>%6</td></tr>"
			   "<tr><td style='color:#8b93a7'>KV cache</td><td>%7 per 1k tokens (q8_0) · trained for %8</td></tr>"
			   "<tr><td style='color:#8b93a7'>Extras</td><td>%9</td></tr>"
			   "</table>")
				.arg(files.join("<br>"))
				.arg(s.arch.toHtmlEscaped())
				.arg(s.nLayer)
				.arg(s.nKvLayers != s.nLayer ? tr(" (%1 with attention, %2 recurrent)")
												   .arg(s.nKvLayers)
												   .arg(s.nRecurrentLayers)
											 : QString())
				.arg(s.sizeLabel.isEmpty() ? QString() : " · " + s.sizeLabel.toHtmlEscaped())
				.arg(s.nExpert > 0 ? tr("%1 routed experts, %2 active per token → only ~%3 of expert weights are "
										"read per token")
										 .arg(s.nExpert)
										 .arg(s.nExpertUsed)
										 .arg(bytes(double(s.expertBytes) * s.nExpertUsed / std::max(1, s.nExpert)))
								   : tr("dense model (every weight is read for every token)"))
				.arg(bytes(kv * 1024))
				.arg(s.ctxTrain > 0 ? PdFormat::contextTokens(int(s.ctxTrain)) + tr(" tokens") : tr("?"))
				.arg(QStringList{s.nextnLayers > 0 ? tr("built-in MTP head (speculative decoding)") : QString(),
								 s.hasChatTemplate ? tr("chat template") : QString(),
								 s.hasSampling ? tr("sampling defaults") : QString()}
						 .filter(QRegularExpression(".+"))
						 .join(" · "))
				.arg(maker.name.toHtmlEscaped());
	html += tr("<p>Alias <b>%1</b> · switch to it from Claude Code with <code>/model %1</code>, or with any part of "
			   "its name only this model has. Double-click the alias or press F2 to change it.</p>")
				.arg(m_ctx->aliasOf(*m).toHtmlEscaped());
	html += toolCheckHtml(m->id);
	if (!m->note.isEmpty())
		html += QStringLiteral("<p style='color:%1'>%2</p>")
					.arg(PdTheme::colorHex(m->missingParts > 0 ? PdTheme::kError : PdTheme::kDim),
						 m->note.toHtmlEscaped());
	m_details->setText(html);
	fillParts(*m);

	m_composition->setCapacity(double(s.totalBytes));
	m_composition->setSegments({{tr("attention & shared"), double(s.layerDenseBytes), PdTheme::kGpu},
								{tr("routed experts"), double(s.expertBytes), PdTheme::kRam},
								{tr("lookup tables"), double(s.lookupBytes), PdTheme::kDisk},
								{tr("output head"), double(s.outputBytes), PdTheme::kKv}});
}
