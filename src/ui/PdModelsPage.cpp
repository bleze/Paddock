#include "ui/PdModelsPage.h"

#include <QApplication>

#include "core/PdFormat.h"
#include "core/PdPlanner.h"
#include "core/PdSettings.h"
#include "ui/PdAppContext.h"
#include "ui/PdMakerIcons.h"
#include "ui/PdMemoryBar.h"
#include "ui/PdTheme.h"

#include <QButtonGroup>
#include <QCursor>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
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

constexpr int kCardMinWidth = 360;
constexpr int kCardHeight = 176;
constexpr int kGap = 12; // between cards
constexpr int kPad = 16; // inside a card

enum class CardAction { Launch, Benchmark, Alias, Open };

// the sidebar's marks for the pages these buttons open
QString benchText() {
	return QObject::tr("⏱  Benchmark");
}
QString launchText() {
	return QObject::tr("🚀  Launch");
}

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
		QRect card, icon, name, sub, chip, facts, speed, launch, bench;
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
		const int launchW = bfm.horizontalAdvance(launchText()) + 28;
		const int benchW = bfm.horizontalAdvance(benchText()) + 28;
		g.launch = QRect(in.right() - launchW + 1, in.bottom() - 27, launchW, 28);
		g.bench = QRect(g.launch.left() - 8 - benchW, g.launch.top(), benchW, 28);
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

		// badges, as many as fit left of the buttons
		p->setFont(sized(8.5, true));
		const QFontMetrics bfm(p->font());
		int x = g.card.left() + kPad;
		for (const auto& [text, color] : c->badges) {
			const int w = bfm.horizontalAdvance(text) + 14;
			if (x + w > g.bench.left() - 8)
				break;
			const QRect r(x, g.launch.center().y() - 10, w, 20);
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
		button(g.launch, launchText(), true);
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
		if (e->type() == QEvent::MouseButtonRelease) {
			if (g.launch.contains(pos)) {
				m_action(id, CardAction::Launch);
				return true;
			}
			if (g.bench.contains(pos)) {
				m_action(id, CardAction::Benchmark);
				return true;
			}
		} else if (e->type() == QEvent::MouseButtonDblClick) {
			if (g.launch.contains(pos) || g.bench.contains(pos))
				return true;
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
			case CardAction::Launch:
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
	auto* row = new QHBoxLayout;
	m_bench = new QPushButton(benchText());
	m_configure = new QPushButton(tr("🚀  Configure launch"));
	m_configure->setObjectName("primary");
	row->addStretch();
	row->addWidget(m_bench);
	row->addWidget(m_configure);
	b->addLayout(row);
	b->addStretch();
	split->addWidget(detailsCard);
	split->setStretchFactor(0, 3);
	split->setStretchFactor(1, 2);
	split->setSizes({360, 260});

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
	if (m->missingParts > 0)
		c.badges.append({tr("%1 shard(s) missing").arg(m->missingParts), PdTheme::kError});
	else if (!load.isEmpty())
		c.badges.append({load == QLatin1String("loaded")	 ? tr("● Loaded")
						 : load == QLatin1String("sleeping") ? tr("◐ Sleeping")
															 : tr("Loading…"),
						 PdTheme::kAccent});
	else
		c.badges.append({tr("Ready"), PdTheme::kOk});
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

void PdModelsPage::showDetails() {
	const PdLocalModel* m = m_ctx->model(selectedId());
	m_configure->setEnabled(m != nullptr);
	m_bench->setEnabled(m != nullptr && m->missingParts == 0);
	if (!m) {
		m_detailIcon->clear();
		m_details->setText(m_ctx->scan.models.isEmpty()
							   ? tr("No models found yet. Add a folder, or download one from the Hugging Face page.")
							   : QString());
		m_composition->setSegments({});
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
	if (!m->note.isEmpty())
		html += QStringLiteral("<p style='color:%1'>%2</p>")
					.arg(PdTheme::colorHex(m->missingParts > 0 ? PdTheme::kError : PdTheme::kDim),
						 m->note.toHtmlEscaped());
	m_details->setText(html);

	m_composition->setCapacity(double(s.totalBytes));
	m_composition->setSegments({{tr("attention & shared"), double(s.layerDenseBytes), PdTheme::kGpu},
								{tr("routed experts"), double(s.expertBytes), PdTheme::kRam},
								{tr("lookup tables"), double(s.lookupBytes), PdTheme::kDisk},
								{tr("output head"), double(s.outputBytes), PdTheme::kKv}});
}
