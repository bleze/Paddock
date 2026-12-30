#include "ui/PdHubPage.h"

#include "core/PdFormat.h"
#include "core/PdPlanner.h"
#include "core/PdSettings.h"
#include "ui/PdAppContext.h"
#include "ui/PdMakerIcons.h"
#include "ui/PdTheme.h"

#include <QIcon>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QFrame>
#include <QSplitter>
#include <QSignalBlocker>
#include <QStorageInfo>
#include <QStackedWidget>
#include <QTabBar>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

using PdFormat::bytes;
using PdFormat::GiB;

namespace {
constexpr int kScanLimit = 30;
enum Role { RepoRole = Qt::UserRole, PathRole, SizeRole, RankRole, SortRole, LacksRole };
enum Col { ColRepo, ColLocal, ColBest, ColDownloads, ColLikes, ColCreated };

// Sorts by a per-column key (SortRole) instead of the displayed text ("9.1k" vs "12M").
class SortItem : public QTreeWidgetItem {
  public:
	using QTreeWidgetItem::QTreeWidgetItem;
	bool operator<(const QTreeWidgetItem& other) const override {
		const int col = treeWidget() ? treeWidget()->sortColumn() : 0;
		const QVariant a = data(col, SortRole), b = other.data(col, SortRole);
		if (a.isValid() && b.isValid())
			return a.toDouble() < b.toDouble();
		return text(col).compare(other.text(col), Qt::CaseInsensitive) < 0;
	}
};
} // namespace

PdHubPage::PdHubPage(PdAppContext* ctx, QWidget* parent) : QWidget(parent), m_ctx(ctx) {
	auto* page = new QVBoxLayout(this);
	page->setContentsMargins(24, 20, 24, 16);
	page->setSpacing(10);
	page->addWidget(PdTheme::heading(tr("Hugging Face models")));

	auto* bar = new QHBoxLayout;
	m_author = new QLineEdit(QStringLiteral("unsloth"));
	m_author->setPlaceholderText(tr("author"));
	m_author->setMaximumWidth(140);
	m_query = new QLineEdit(QStringLiteral("Qwen"));
	m_query->setPlaceholderText(tr("model, version or file name, e.g. Qwen UD-Q6_K_XL"));
	m_query->setToolTip(tr("Any of these, also combined:\n"
						   "• a model: Qwen, Gemma, coder\n"
						   "• a version: UD-Q6_K_XL (lists the models that have it)\n"
						   "• a file name, or a link from huggingface.co"));
	m_query->setClearButtonEnabled(true);
	m_sort = new QComboBox;
	m_sort->addItem(tr("Most downloaded"), "downloads");
	m_sort->addItem(tr("Most liked"), "likes");
	m_sort->addItem(tr("Newest"), "createdAt");
	m_sort->addItem(tr("Recently updated"), "lastModified");
	m_searchBtn = new QPushButton(tr("Search"));
	m_searchBtn->setObjectName("primary");
	m_scanBtn = new QPushButton(tr("Re-check fit"));
	m_scanBtn->setToolTip(tr("Checks every quant of the top %1 results against your VRAM, RAM and page file. "
							 "Runs by itself after each search.").arg(kScanLimit));
	m_onlySafe = new QCheckBox(tr("Only what runs well here"));
	bar->addWidget(new QLabel(tr("Author")));
	bar->addWidget(m_author);
	bar->addWidget(m_query, 1);
	bar->addWidget(m_sort);
	bar->addWidget(m_searchBtn);
	bar->addWidget(m_scanBtn);
	bar->addWidget(m_onlySafe);
	page->addLayout(bar);

	auto* vsplit = new QSplitter(Qt::Vertical);
	auto* hsplit = new QSplitter(Qt::Horizontal);
	vsplit->addWidget(hsplit);
	page->addWidget(vsplit, 1);

	m_repos = new QTreeWidget;
	m_repos->setIconSize(QSize(16, 16));
	m_repos->setHeaderLabels(
		{tr("Repository"), tr("On this PC"), tr("Best for this PC"), tr("Downloads"), tr("Likes"), tr("Created")});
	m_repos->headerItem()->setToolTip(ColBest, tr("The largest (best quality) quant that runs well with your VRAM, "
												  "RAM and page file"));
	m_repos->setRootIsDecorated(false);
	m_repos->setAlternatingRowColors(true);
	m_repos->header()->setSortIndicator(-1, Qt::DescendingOrder); // keep the API's order until a header is clicked
	m_repos->setSortingEnabled(true);
	m_repos->header()->setSortIndicatorShown(true);
	m_repos->header()->setSectionsClickable(true);
	PdTheme::autoColumns(m_repos, ColRepo);
	m_repos->setColumnHidden(ColLikes, true); // "Most liked" in the sort box covers it

	// The search status sits above the repository list and the Files / Model card tabs above the
	// right side, in one row, so both lists start (and end) at the same height.
	auto* tabs = new QTabBar;
	tabs->setDrawBase(false);
	tabs->setExpanding(false);
	tabs->addTab(tr("Get it"));
	tabs->addTab(tr("All files"));
	tabs->addTab(tr("Model card"));
	const int rowH = tabs->sizeHint().height();

	auto* left = new QWidget;
	auto* lv = new QVBoxLayout(left);
	lv->setContentsMargins(0, 0, 0, 0);
	lv->setSpacing(4);
	m_status = PdTheme::dim({});
	m_status->setFixedHeight(rowH);
	m_status->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
	lv->addWidget(m_status);
	lv->addWidget(m_repos, 1);
	hsplit->addWidget(left);

	auto* right = new QWidget;
	auto* rv = new QVBoxLayout(right);
	rv->setContentsMargins(0, 0, 0, 0);
	rv->setSpacing(4);
	rv->addWidget(tabs);
	auto* pages = new QStackedWidget;
	rv->addWidget(pages, 1);
	connect(tabs, &QTabBar::currentChanged, pages, &QStackedWidget::setCurrentIndex);
	// "Get it": pick a version and features, Paddock works out the files
	{
		m_plan = new QWidget;
		auto* pv = new QVBoxLayout(m_plan);
		pv->setContentsMargins(8, 4, 0, 0);
		pv->setSpacing(8);
		m_planIntro = new QLabel;
		m_planIntro->setTextFormat(Qt::RichText);
		m_planIntro->setWordWrap(true);
		pv->addWidget(m_planIntro);
		auto* form = new QGridLayout;
		form->setHorizontalSpacing(10);
		form->setVerticalSpacing(4);
		form->setColumnStretch(1, 1);
		auto dimLabel = [](const QString& t) {
			auto* l = PdTheme::dim(t);
			l->setWordWrap(true);
			return l;
		};
		m_planVersionLabel = new QLabel(tr("<b>Version</b>"));
		m_planVersionLabel->setMinimumWidth(105);
		form->addWidget(m_planVersionLabel, 0, 0);
		m_planQuant = new QComboBox;
		form->addWidget(m_planQuant, 0, 1);
		m_planQuantNote = dimLabel({});
		form->addWidget(m_planQuantNote, 1, 1);
		m_planTableRow = new QWidget;
		auto* tg = new QGridLayout(m_planTableRow);
		tg->setContentsMargins(0, 0, 0, 0);
		tg->setHorizontalSpacing(10);
		tg->setColumnStretch(1, 1);
		auto* tl = new QLabel(tr("<b>Lookup tables</b>"));
		tl->setMinimumWidth(105);
		tg->addWidget(tl, 0, 0);
		m_planTable = new QComboBox;
		tg->addWidget(m_planTable, 0, 1);
		m_planTableNote = dimLabel({});
		tg->addWidget(m_planTableNote, 1, 1);
		pv->addLayout(form);
		pv->addWidget(m_planTableRow);
		m_planFeatures = new QLabel(tr("<b>Features</b>"));
		pv->addWidget(m_planFeatures);
		m_planVision = new QCheckBox;
		m_planMtp = new QCheckBox;
		m_planVisionNote = dimLabel({});
		m_planMtpNote = dimLabel({});
		for (QLabel* l : {m_planVisionNote, m_planMtpNote})
			l->setContentsMargins(26, 0, 0, 4); // under the checkbox text
		pv->addWidget(m_planVision);
		pv->addWidget(m_planVisionNote);
		pv->addWidget(m_planMtp);
		pv->addWidget(m_planMtpNote);
		pv->addStretch();
		m_planSummary = new QLabel;
		m_planSummary->setTextFormat(Qt::RichText);
		m_planSummary->setWordWrap(true);
		pv->addWidget(m_planSummary);
		auto* brow = new QHBoxLayout;
		brow->addStretch();
		m_planDownload = new QPushButton(tr("Download"));
		m_planDownload->setIcon(QIcon(QStringLiteral(":/icons/download.svg")));
		m_planDownload->setIconSize(QSize(16, 16));
		m_planDownload->setObjectName("primary");
		m_planDownload->setMinimumWidth(170);
		brow->addWidget(m_planDownload);
		pv->addLayout(brow);
		connect(m_planQuant, &QComboBox::currentIndexChanged, this, &PdHubPage::updatePlan);
		connect(m_planTable, &QComboBox::currentIndexChanged, this, &PdHubPage::updatePlan);
		connect(m_planVision, &QCheckBox::toggled, this, &PdHubPage::updatePlan);
		connect(m_planMtp, &QCheckBox::toggled, this, &PdHubPage::updatePlan);
		connect(m_planDownload, &QPushButton::clicked, this, &PdHubPage::downloadPlan);
		auto* planScroll = new QScrollArea; // long notes in a narrow panel scroll instead of being cut off
		planScroll->setWidget(m_plan);
		planScroll->setWidgetResizable(true);
		planScroll->setFrameShape(QFrame::NoFrame);
		pages->addWidget(planScroll);
		fillPlan(QString()); // nothing picked yet: only the hint, no empty choices
	}
	auto* filesTab = new QWidget;
	auto* fv = new QVBoxLayout(filesTab);
	fv->setContentsMargins(0, 0, 0, 0);
	m_best = new QLabel;
	m_best->setTextFormat(Qt::RichText);
	m_best->setWordWrap(true);
	m_best->setObjectName("bestBanner");
	m_best->setStyleSheet(QStringLiteral("#bestBanner { background: #1d2a24; border: 1px solid #2f5a45; "
										 "border-radius: 6px; padding: 8px 10px; }"));
	m_best->hide();
	fv->addWidget(m_best);
	m_files = new QTreeWidget;
	m_files->setHeaderLabels({tr("Quant / file"), tr("Size"), tr("On this PC")});
	m_files->setStyleSheet(QStringLiteral("QTreeView::item { min-height: 22px; }"));
	// names (file names lower down) and "On this PC" notes share what Size leaves; both elide, with tooltips
	PdTheme::autoColumns(m_files, 2);
	m_files->header()->setSectionResizeMode(0, QHeaderView::Stretch);
	fv->addWidget(m_files, 1);
	pages->addWidget(filesTab);
	m_readme = new QTextBrowser;
	m_readme->setOpenExternalLinks(true);
	pages->addWidget(m_readme);
	hsplit->addWidget(right);
	hsplit->setSizes({640, 440});

	// queue
	auto* qw = new QWidget;
	auto* qv = new QVBoxLayout(qw);
	qv->setContentsMargins(0, 6, 0, 0);
	auto* qhead = new QHBoxLayout;
	qhead->addWidget(new QLabel(tr("<b>Downloads</b>")));
	auto* dest = PdTheme::dim({});
	qhead->addWidget(dest, 1);
	auto* cancel = new QPushButton(tr("Cancel"));
	auto* retry = new QPushButton(tr("Retry"));
	auto* clear = new QPushButton(tr("Clear finished"));
	auto* openDir = new QPushButton(tr("Open folder"));
	// what is ticked on the Files side, and the button that queues it here
	m_selection = PdTheme::dim({});
	qhead->addWidget(m_selection);
	m_download = new QPushButton(tr("Download selected"));
	m_download->setIcon(QIcon(QStringLiteral(":/icons/download.svg")));
	m_download->setIconSize(QSize(16, 16));
	m_download->setObjectName("primary");
	m_download->setEnabled(false);
	qhead->addWidget(m_download);
	qhead->addSpacing(16);
	qhead->addWidget(cancel);
	qhead->addWidget(retry);
	qhead->addWidget(clear);
	qhead->addWidget(openDir);
	qv->addLayout(qhead);
	m_queue = new QTreeWidget;
	m_queue->setHeaderLabels({tr("File"), tr("Progress"), tr("Speed"), tr("Remaining"), tr("Status")});
	m_queue->setRootIsDecorated(false);
	PdTheme::autoColumns(m_queue, 0); // file name
	m_queue->header()->setSectionResizeMode(1, QHeaderView::Fixed); // the progress bar
	m_queue->header()->resizeSection(1, 220);
	qv->addWidget(m_queue);
	vsplit->addWidget(qw);
	vsplit->setSizes({480, 170});

	auto updateDest = [dest] {
		dest->setText(tr("Saves to %1").arg(QDir::toNativeSeparators(PdSettings::downloadDir())));
	};
	updateDest();
	connect(ctx, &PdAppContext::modelsChanged, this, updateDest);
	connect(ctx, &PdAppContext::modelsChanged, this, [this] {
		// new local files: refresh the "On this PC" marks
		for (const auto& r : m_results)
			updateRepoRow(r.id);
		if (!currentRepo().isEmpty() && m_fileCache.contains(currentRepo()))
			fillFiles(currentRepo());
	});

	connect(m_searchBtn, &QPushButton::clicked, this, &PdHubPage::search);
	connect(m_query, &QLineEdit::returnPressed, this, &PdHubPage::search);
	connect(m_author, &QLineEdit::returnPressed, this, &PdHubPage::search);
	connect(m_scanBtn, &QPushButton::clicked, this, &PdHubPage::scanForPc);
	connect(m_onlySafe, &QCheckBox::toggled, this, &PdHubPage::applyFilter);
	connect(ctx->hf, &PdHfClient::searchDone, this, &PdHubPage::onSearchDone);
	connect(ctx->hf, &PdHfClient::filesDone, this, &PdHubPage::onFilesDone);
	connect(ctx->hf, &PdHfClient::readmeDone, this, [this](const QString& repo, const QString& md) {
		if (repo == currentRepo())
			m_readme->setMarkdown(md.isEmpty() ? tr("*No model card.*") : md);
	});
	connect(m_repos, &QTreeWidget::itemSelectionChanged, this, [this] { showRepo(currentRepo()); });
	connect(m_files, &QTreeWidget::itemChanged, this, [this] {
		qint64 total = 0;
		int n = 0;
		for (QTreeWidgetItemIterator it(m_files); *it; ++it)
			if ((*it)->childCount() == 0 && (*it)->checkState(0) == Qt::Checked) {
				total += (*it)->data(0, SizeRole).toLongLong();
				++n;
			}
		m_selection->setText(n ? tr("%1 file(s), %2").arg(n).arg(bytes(double(total))) : QString());
		m_download->setEnabled(n > 0);
	});
	connect(m_download, &QPushButton::clicked, this, &PdHubPage::downloadSelected);
	connect(ctx->downloads, &PdDownloadManager::itemsChanged, this, &PdHubPage::rebuildQueue);
	connect(ctx->downloads, &PdDownloadManager::itemProgress, this, &PdHubPage::updateQueueRow);
	connect(ctx->downloads, &PdDownloadManager::fileCompleted, this, [this](const QString& path) {
		if (path.endsWith(".gguf", Qt::CaseInsensitive) || path.endsWith(".gguf_file", Qt::CaseInsensitive))
			m_ctx->rescanModels();
	});
	auto selectedQueue = [this] {
		const auto items = m_queue->selectedItems();
		return items.isEmpty() ? -1 : m_queue->indexOfTopLevelItem(items.first());
	};
	connect(cancel, &QPushButton::clicked, this, [=, this] { m_ctx->downloads->cancel(selectedQueue()); });
	connect(retry, &QPushButton::clicked, this, [=, this] { m_ctx->downloads->retry(selectedQueue()); });
	connect(clear, &QPushButton::clicked, ctx->downloads, &PdDownloadManager::clearFinished);
	connect(openDir, &QPushButton::clicked, this, [] {
		QDir().mkpath(PdSettings::downloadDir());
		QDesktopServices::openUrl(QUrl::fromLocalFile(PdSettings::downloadDir()));
	});
}

void PdHubPage::showEvent(QShowEvent* e) {
	QWidget::showEvent(e);
	if (!m_searchedOnce) {
		m_searchedOnce = true;
		search();
	}
}

QString PdHubPage::currentRepo() const {
	const auto items = m_repos->selectedItems();
	return items.isEmpty() ? QString() : items.first()->data(0, RepoRole).toString();
}

bool PdHubPage::isMoe(const QString& repo) const {
	for (const auto& r : m_results)
		if (r.id == repo)
			return PdFit::isMoe(repo, r.tags);
	return PdFit::isMoe(repo, {});
}

PdHubPage::Fit PdHubPage::evaluate(qint64 size, bool moe) const {
	return PdFit::evaluate(m_ctx->hw->snapshot(), size, moe);
}

void PdHubPage::search() {
	m_scanning = false;
	m_scanQueue.clear();
	m_status->setText(tr("Searching…"));
	const PdHfQuery q = PdHfClient::parseQuery(m_query->text());
	if (!q.author.isEmpty())
		m_author->setText(q.author);
	m_wantedQuant = q.quant;
	m_wantedRepo = q.author.isEmpty() ? QString() : q.author + '/' + q.text;
	m_repos->headerItem()->setText(ColBest, q.quant.isEmpty() ? tr("Best for this PC") : q.quant);
	m_repos->headerItem()->setToolTip(ColBest, q.quant.isEmpty()
												   ? tr("The largest (best quality) quant that runs well with your VRAM, "
														"RAM and page file")
												   : tr("The version you searched for, and how it runs on this PC"));
	m_ctx->hf->search(q.text, m_author->text(), m_sort->currentData().toString());
}

void PdHubPage::scanForPc() {
	m_scanning = true;
	if (m_results.isEmpty()) {
		search();
		return;
	}
	m_scanQueue.clear();
	// a version can be in any of them: look in all
	const qsizetype limit = m_wantedQuant.isEmpty() ? kScanLimit : m_results.size();
	for (int i = 0; i < m_results.size() && i < limit; ++i)
		if (!m_fileCache.contains(m_results[i].id))
			m_scanQueue << m_results[i].id;
	for (const auto& r : m_results)
		updateRepoRow(r.id);
	scanNext();
}

void PdHubPage::scanNext() {
	if (m_scanQueue.isEmpty()) {
		if (m_scanning && !m_wantedQuant.isEmpty()) {
			if (!m_pending.isEmpty()) {
				m_status->setText(tr("Looking for %1… %2 left").arg(m_wantedQuant).arg(m_pending.size()));
				return; // the last answers decide whether it was found
			}
			QTreeWidgetItem* first = nullptr;
			int found = 0;
			applyFilter();
			for (int i = 0; i < m_repos->topLevelItemCount(); ++i) {
				auto* it = m_repos->topLevelItem(i);
				if (!m_fileCache.contains(it->data(0, RepoRole).toString()) || it->data(0, LacksRole).toBool())
					continue;
				++found;
				if (!first && !it->isHidden())
					first = it;
			}
			m_status->setText(found ? tr("%1 found in %2 of %3 repositories").arg(m_wantedQuant).arg(found).arg(m_results.size())
									: tr("%1 not found in %2 repositories").arg(m_wantedQuant).arg(m_results.size()));
			if (first && currentRepo().isEmpty())
				m_repos->setCurrentItem(first);
		} else if (m_scanning)
			m_status->setText(tr("%1 GGUF repositories · top %2 checked against this PC (VRAM %3, RAM %4)")
								  .arg(m_results.size())
								  .arg(std::min<qsizetype>(m_results.size(), kScanLimit))
								  .arg(bytes(double(m_ctx->hw->snapshot().vramTotal())),
									   bytes(double(m_ctx->hw->snapshot().mem.totalPhys))));
		m_scanning = false;
		applyFilter();
		return;
	}
	// few requests in flight keeps it quick without hammering the API
	while (!m_scanQueue.isEmpty() && m_pending.size() < (m_wantedQuant.isEmpty() ? 2 : 4)) {
		const QString repo = m_scanQueue.takeFirst();
		m_pending.insert(repo);
		m_ctx->hf->listFiles(repo);
	}
	const qsizetype left = m_scanQueue.size() + m_pending.size();
	m_status->setText(m_wantedQuant.isEmpty() ? tr("Checking quants against this PC… %1 left").arg(left)
											  : tr("Looking for %1… %2 left").arg(m_wantedQuant).arg(left));
}

void PdHubPage::onSearchDone(const QList<PdHfRepo>& repos, const QString& error) {
	if (!error.isEmpty()) {
		m_status->setText(tr("Search failed: %1").arg(error));
		return;
	}
	m_results = repos;
	m_repos->clear();
	// a new search shows the order chosen in the sort box; clicking a header re-sorts
	m_repos->setSortingEnabled(false);
	m_repos->header()->setSortIndicator(-1, Qt::DescendingOrder);
	for (const auto& r : repos) {
		auto* it = new SortItem(m_repos);
		it->setData(0, RepoRole, r.id);
		const QString author = m_author->text().trimmed();
		// every result is a GGUF repository: the suffix only costs width (the tooltip has the full id)
		QString shown = !author.isEmpty() && r.id.startsWith(author + '/', Qt::CaseInsensitive)
							? r.id.mid(author.size() + 1)
							: r.id;
		shown.remove(QRegularExpression(QStringLiteral("[-_.]GGUF$"), QRegularExpression::CaseInsensitiveOption));
		it->setText(ColRepo, shown);
		it->setToolTip(ColRepo, r.id + QChar(0x0A) + r.tags.join(", "));
		it->setIcon(ColRepo, m_ctx->icons->icon(PdMakers::forRepo(r.id)));
		it->setText(ColDownloads, PdFormat::count(r.downloads));
		it->setData(ColDownloads, SortRole, double(r.downloads));
		it->setText(ColLikes, QString::number(r.likes));
		it->setData(ColLikes, SortRole, double(r.likes));
		it->setText(ColCreated, r.createdAt.left(10));
		it->setData(ColCreated, SortRole,
					double(QDateTime::fromString(r.createdAt, Qt::ISODateWithMs).toSecsSinceEpoch()));
		it->setData(ColBest, SortRole, -1.0);
		for (int c : {ColDownloads, ColLikes})
			it->setTextAlignment(c, Qt::AlignRight | Qt::AlignVCenter);
		updateRepoRow(r.id);
	}
	m_repos->setSortingEnabled(true);
	if (repos.isEmpty()) {
		m_scanning = false;
		m_status->setText(m_author->text().trimmed().isEmpty()
							  ? tr("No GGUF repository matches")
							  : tr("Nothing by %1 matches. Empty the Author box to search everyone.")
									.arg(m_author->text().trimmed()));
		return;
	}
	m_status->setText(tr("%1 GGUF repositories").arg(repos.size()));
	if (!m_wantedRepo.isEmpty())
		for (int i = 0; i < m_repos->topLevelItemCount(); ++i)
			if (auto* it = m_repos->topLevelItem(i);
				it->data(0, RepoRole).toString().compare(m_wantedRepo, Qt::CaseInsensitive) == 0) {
				m_repos->setCurrentItem(it);
				m_repos->scrollToItem(it);
				break;
			}
	scanForPc(); // always check what fits this PC
}

void PdHubPage::onFilesDone(const QString& repo, const QList<PdHfFile>& files, const QString& error) {
	m_pending.remove(repo);
	if (error.isEmpty())
		m_fileCache.insert(repo, files);
	updateRepoRow(repo);
	if (repo == currentRepo())
		fillFiles(repo);
	if (m_scanning || !m_scanQueue.isEmpty())
		scanNext();
}

void PdHubPage::updateRepoRow(const QString& repo) {
	QTreeWidgetItem* row = nullptr;
	for (int i = 0; i < m_repos->topLevelItemCount(); ++i)
		if (m_repos->topLevelItem(i)->data(0, RepoRole).toString() == repo)
			row = m_repos->topLevelItem(i);
	if (!row)
		return;

	// what is already here
	const QStringList have = localQuants(repo);
	row->setText(ColLocal, have.isEmpty() ? QString() : QStringLiteral("✔ ") + have.join(", "));
	row->setForeground(ColLocal, PdTheme::kOk);
	row->setData(ColLocal, SortRole, double(have.size()));
	QFont f = row->font(ColRepo);
	f.setBold(!have.isEmpty());
	row->setFont(ColRepo, f);

	if (!m_fileCache.contains(repo)) {
		row->setText(ColBest, m_pending.contains(repo) || m_scanQueue.contains(repo) ? tr("checking…") : QString());
		row->setForeground(ColBest, PdTheme::kDim);
		row->setData(0, RankRole, -1);
		row->setData(ColBest, SortRole, -1.0);
		return;
	}
	const auto groups = PdHfClient::groupFiles(m_fileCache.value(repo));
	Fit fit;
	const bool moe = isMoe(repo);
	int best = -1; // the version searched for, else the one that suits this PC
	if (m_wantedQuant.isEmpty()) {
		best = bestGroup(groups, moe, &fit);
	} else if (best = wantedGroup(groups, moe); best >= 0) {
		fit = evaluate(groups[best].totalBytes, moe);
	}
	row->setData(0, LacksRole, !m_wantedQuant.isEmpty() && best < 0);
	if (best >= 0) {
		const auto& g = groups[best];
		row->setText(ColBest, QStringLiteral("%1 · %2 · %3").arg(g.name, bytes(double(g.totalBytes), 0), fit.brief));
		row->setToolTip(ColBest, QStringLiteral("%1 · %2 · %3").arg(g.name, bytes(double(g.totalBytes)), fit.text));
		row->setForeground(ColBest, fit.color);
		row->setData(0, RankRole, fit.rank);
		// better verdict first, then the bigger (higher quality) quant
		row->setData(ColBest, SortRole, fit.rank * 1e13 + double(g.totalBytes));
	} else {
		row->setText(ColBest, tr("no GGUF quants"));
		row->setForeground(ColBest, PdTheme::kDim);
		row->setData(0, RankRole, 0);
		row->setData(ColBest, SortRole, 0.0);
	}
	// created after the installed llama.cpp build: architecture may be unknown to it
	const QDateTime local = m_ctx->updater->localBuildDate();
	for (const auto& r : m_results)
		if (r.id == repo && local.isValid() && QDateTime::fromString(r.createdAt, Qt::ISODateWithMs) > local) {
			row->setText(ColBest, QStringLiteral("⚠ ") + row->text(ColBest));
			row->setToolTip(ColBest, tr("This repository was created after your llama.cpp build. If the architecture "
										"is new, update llama.cpp first (Settings → Updates)."));
		}
	applyFilter();
}

int PdHubPage::wantedGroup(const QList<PdHfGroup>& groups, bool moe) const {
	if (m_wantedQuant.isEmpty())
		return -1;
	for (int match = 2; match > 0; --match) {
		// "Q6" can mean several: the one that suits this PC best
		QList<PdHfGroup> hits;
		QList<int> index;
		for (int i = 0; i < groups.size(); ++i)
			if (groups[i].kind == PdHfGroup::Kind::Quant && PdHfClient::quantMatch(groups[i].name, m_wantedQuant) == match) {
				hits << groups[i];
				index << i;
			}
		if (!hits.isEmpty())
			return index[std::max(0, bestGroup(hits, moe, nullptr))];
	}
	return -1;
}

int PdHubPage::bestGroup(const QList<PdHfGroup>& groups, bool moe, Fit* fit) const {
	return PdFit::bestGroup(m_ctx->hw->snapshot(), groups, moe, fit);
}

QHash<QString, qint64> PdHubPage::localFiles() const {
	QHash<QString, qint64> out;
	auto add = [&](const QString& path) { out.insert(QFileInfo(path).fileName().toLower(), QFileInfo(path).size()); };
	for (const auto& m : m_ctx->scan.models) {
		for (const auto& f : m.files)
			add(f);
		for (const auto& f : m.sidecarFiles)
			add(f);
	}
	return out;
}

bool PdHubPage::groupLocal(const PdHfGroup& g, const QHash<QString, qint64>& local, QString* note) const {
	if (g.files.isEmpty())
		return false;
	auto have = [&](const PdHfFile& f) {
		const auto it = local.constFind(f.path.section('/', -1).toLower());
		return it != local.constEnd() && (f.size <= 0 || it.value() == f.size);
	};
	bool all = true;
	for (const auto& f : g.files)
		all = all && have(f);
	if (all)
		return true;
	// Unsloth splits: the last part is the default lookup table; a local model may use another table via --ple
	const QString first = g.files.first().path.section('/', -1);
	for (const auto& m : m_ctx->scan.models) {
		if (m.kind != PdModelKind::Model || m.missingParts > 0 || m.sidecarFiles.isEmpty())
			continue;
		for (const auto& f : m.files)
			if (QFileInfo(f).fileName().compare(first, Qt::CaseInsensitive) == 0) {
				if (note)
					*note = tr("with %1 as the last part").arg(QFileInfo(m.sidecarFiles.first()).fileName());
				return true;
			}
	}
	return false;
}

QStringList PdHubPage::localQuants(const QString& repo) const {
	QStringList out;
	if (m_fileCache.contains(repo)) {
		const auto local = localFiles();
		for (const auto& g : PdHfClient::groupFiles(m_fileCache.value(repo))) {
			if (g.kind != PdHfGroup::Kind::Quant)
				continue;
			if (groupLocal(g, local, nullptr))
				out << g.name;
		}
		return out;
	}
	// before the file list is loaded: "<repo name without -GGUF>-<quant>" file names
	QString base = repo.section('/', -1);
	base.remove(QRegularExpression(QStringLiteral("-GGUF$"), QRegularExpression::CaseInsensitiveOption));
	for (const auto& m : m_ctx->scan.models) {
		if (m.kind != PdModelKind::Model || !m.displayName.startsWith(base + '-', Qt::CaseInsensitive))
			continue;
		const QString rest = m.displayName.mid(base.size() + 1);
		if (!m.summary.quantLabel.isEmpty() && rest.compare(m.summary.quantLabel, Qt::CaseInsensitive) == 0)
			out << m.summary.quantLabel;
	}
	return out;
}

void PdHubPage::applyFilter() {
	const bool only = m_onlySafe->isChecked();
	for (int i = 0; i < m_repos->topLevelItemCount(); ++i) {
		auto* it = m_repos->topLevelItem(i);
		const int rank = it->data(0, RankRole).isValid() ? it->data(0, RankRole).toInt() : -1;
		it->setHidden(it->data(0, LacksRole).toBool() || (only && rank >= 0 && rank < 90));
	}
}

void PdHubPage::showRepo(const QString& repo) {
	m_files->clear();
	fillPlan(QString());
	m_best->hide();
	m_readme->clear();
	if (repo.isEmpty())
		return;
	m_readme->setMarkdown(tr("*Loading model card…*"));
	m_ctx->hf->fetchReadme(repo);
	if (m_fileCache.contains(repo)) {
		fillFiles(repo);
	} else {
		auto* loading = new QTreeWidgetItem(m_files);
		loading->setText(0, tr("Loading file list…"));
		if (!m_pending.contains(repo)) {
			m_pending.insert(repo);
			m_ctx->hf->listFiles(repo);
		}
	}
}

void PdHubPage::fillFiles(const QString& repo) {
	const QSignalBlocker block(m_files);
	m_files->clear();
	const bool moe = isMoe(repo);
	const auto groups = PdHfClient::groupFiles(m_fileCache.value(repo));
	const QString destRoot = PdSettings::downloadDir();
	const auto local = localFiles();
	Fit bestFit;
	const int best = bestGroup(groups, moe, &bestFit);
	// Lookup tables (engram): if this repo's model is on this PC, plan it the way the Configure page would and
	// see how much RAM is left for the table; each table file is then labelled with what it costs here
	qint64 tableRoom = -1;		 // bytes of table that stay in RAM
	double tableMsPerGiB = 0;	 // extra ms per token per GiB read from the SSD
	QString tableInUse;			 // file name of the table the local model uses
	qint64 tableInUseOverflow = 0;
	double tableInUseMs = 0;
	for (const auto& g : groups) {
		if (g.kind != PdHfGroup::Kind::Quant || g.files.isEmpty() || tableRoom >= 0)
			continue;
		const QString first = g.files.first().path.section('/', -1);
		for (const auto& m : m_ctx->scan.models) {
			if (m.kind != PdModelKind::Model || m.missingParts > 0 || m.summary.perLayerTableBytes <= 0)
				continue;
			bool match = false;
			for (const auto& f : m.files)
				match = match || QFileInfo(f).fileName().compare(first, Qt::CaseInsensitive) == 0;
			if (!match)
				continue;
			PdPlannerInput in;
			in.model = &m;
			in.hw = &m_ctx->hw->snapshot();
			in.cfg = PdPlanner::recommend(m, m_ctx->hw->snapshot(), PdSettings::serverDefaults(), nullptr);
			in.llamaExe = QStringLiteral("x");
			const PdPlan p = PdPlanner::plan(in);
			tableRoom = std::max<qint64>(0, p.lookupBytes - p.tableOverflow);
			if (p.tableOverflow > 0)
				tableMsPerGiB = p.tableMsPerTok / (double(p.tableOverflow) / double(GiB));
			tableInUse = m.sidecarFiles.isEmpty() ? QString() : QFileInfo(m.sidecarFiles.first()).fileName();
			m_localTps = PdSettings::measuredTps(m.id);
			tableInUseOverflow = p.tableOverflow;
			tableInUseMs = p.tableMsPerTok;
			break;
		}
	}
	m_tableRoom = tableRoom;
	if (tableRoom < 0)
		m_localTps = 0;
	m_tableMsPerGiB = tableMsPerGiB;
	auto tableCost = [&](qint64 size) -> QPair<QString, QColor> {
		if (tableRoom < 0)
			return {tr("system RAM (via --ple)"), PdTheme::kDim};
		const qint64 over = std::max<qint64>(0, size - tableRoom);
		if (over == 0)
			return {tr("fits in RAM · fastest"), PdTheme::kOk};
		return {tableMsPerGiB > 0 ? tr("≈ %1 read from SSD · +%2 ms/token")
										.arg(bytes(double(over)))
										.arg(tableMsPerGiB * double(over) / double(GiB), 0, 'f', 1)
								  : tr("≈ %1 read from SSD").arg(bytes(double(over))),
				PdTheme::kWarn};
	};

	PdHfGroup::Kind lastKind = PdHfGroup::Kind::Other;
	QTreeWidgetItem* section = nullptr;
	QTreeWidgetItem* bestItem = nullptr;
	const int wanted = wantedGroup(groups, moe);
	QTreeWidgetItem* wantedItem = nullptr;
	bool bestLocal = false;
	for (int gIndex = 0; gIndex < groups.size(); ++gIndex) {
		const auto& g = groups[gIndex];
		if (!section || g.kind != lastKind) {
			section = new QTreeWidgetItem(m_files);
			section->setText(0, g.kind == PdHfGroup::Kind::Quant ? tr("Models") : PdHfClient::kindName(g.kind));
			section->setFirstColumnSpanned(true);
			QFont f = section->font(0);
			f.setBold(true);
			section->setFont(0, f);
			section->setForeground(0, PdTheme::kDim);
			section->setFlags(Qt::ItemIsEnabled);
			lastKind = g.kind;
		}
		auto* gi = new QTreeWidgetItem(section);
		gi->setText(0, g.name);
		gi->setText(1, bytes(double(g.totalBytes)));
		gi->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable | Qt::ItemIsAutoTristate);
		gi->setCheckState(0, Qt::Unchecked);
		if (g.kind == PdHfGroup::Kind::Quant) {
			const Fit f = evaluate(g.totalBytes, moe);
			gi->setText(2, f.text);
			gi->setForeground(2, f.color);
		} else if (g.kind == PdHfGroup::Kind::Table) {
			const auto [text, color] = tableCost(g.totalBytes);
			bool inUse = false;
			for (const auto& f : g.files)
				inUse = inUse || (!tableInUse.isEmpty() &&
								  f.path.section('/', -1).compare(tableInUse, Qt::CaseInsensitive) == 0);
			gi->setText(2, inUse ? tr("in use · %1").arg(text) : text);
			gi->setForeground(2, color);
			gi->setToolTip(2, tr("Bigger tables are more precise; whatever doesn't fit in RAM next to the model is "
								 "read from the SSD for every token."));
		} else if (g.kind == PdHfGroup::Kind::Projector) {
			const bool rec = g.name.contains(QLatin1String("F16"), Qt::CaseInsensitive) &&
							 !g.name.contains(QLatin1String("BF16"), Qt::CaseInsensitive);
			gi->setText(2, rec ? tr("recommended · + %1 VRAM").arg(bytes(double(g.totalBytes) + 256.0 * 1024 * 1024))
							   : tr("+ %1 VRAM").arg(bytes(double(g.totalBytes) + 256.0 * 1024 * 1024)));
			gi->setForeground(2, rec ? PdTheme::kOk : PdTheme::kDim);
			gi->setToolTip(2, tr("Download one. F16 is full quality at half the size of F32; turn vision on under "
								 "Settings → Models or on the Configure page."));
		} else if (g.kind == PdHfGroup::Kind::Mtp) {
			const bool rec = g.name.contains(QLatin1String("Q8_0"), Qt::CaseInsensitive);
			gi->setText(2, rec ? tr("recommended · + %1 VRAM").arg(bytes(double(g.totalBytes)))
							   : tr("+ %1 VRAM").arg(bytes(double(g.totalBytes))));
			gi->setForeground(2, rec ? PdTheme::kOk : PdTheme::kDim);
			gi->setToolTip(2, tr("Download one. Paddock uses it for speculative decoding instead of the head built "
								 "into the model (Settings → Models)."));
		} else if (g.kind == PdHfGroup::Kind::Other) {
			const bool imatrix = g.name.contains(QLatin1String("imatrix"), Qt::CaseInsensitive);
			gi->setText(2, imatrix ? tr("calibration data for making quants") : tr("not used by Paddock"));
			gi->setForeground(2, PdTheme::kDim);
		}
		bool allLocal = true;
		for (const auto& file : g.files) {
			auto* fi = new QTreeWidgetItem(gi);
			fi->setText(0, file.path.section('/', -1));
			fi->setToolTip(0, file.path);
			fi->setText(1, bytes(double(file.size)));
			fi->setData(0, RepoRole, repo);
			fi->setData(0, PathRole, file.path);
			fi->setData(0, SizeRole, file.size);
			const QString dest = PdDownloadManager::destinationFor(repo, file.path, destRoot);
			const auto lf = local.constFind(file.path.section('/', -1).toLower());
			const bool have = QFileInfo(dest).size() == file.size ||
							  (lf != local.constEnd() && (file.size <= 0 || lf.value() == file.size));
			allLocal = allLocal && have;
			fi->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
			fi->setCheckState(0, Qt::Unchecked);
			if (have) {
				fi->setText(2, tr("✔ on this PC"));
				fi->setForeground(2, PdTheme::kOk);
				fi->setFlags(Qt::ItemIsEnabled);
				fi->setData(0, Qt::CheckStateRole, QVariant());
			}
		}
		QString localNote;
		if (!allLocal && g.kind == PdHfGroup::Kind::Quant)
			allLocal = groupLocal(g, local, &localNote);
		if (allLocal) {
			gi->setText(2, localNote.isEmpty() ? tr("✔ on this PC") : tr("✔ on this PC, ") + localNote);
			gi->setForeground(2, PdTheme::kOk);
			gi->setFlags(Qt::ItemIsEnabled);
			gi->setData(0, Qt::CheckStateRole, QVariant());
		}
		if (gIndex == wanted)
			wantedItem = gi;
		if (gIndex == best) {
			bestItem = gi;
			bestLocal = allLocal;
			QFont bf = gi->font(0);
			bf.setBold(true);
			for (int c = 0; c < 3; ++c)
				gi->setFont(c, bf);
			gi->setText(0, QStringLiteral("★ ") + g.name);
			if (!allLocal)
				gi->setText(2, tr("Best pick · ") + bestFit.text);
		}
	}
	if (bestItem) {
		const auto& g = groups[best];
		m_best->setText(
			tr("<b style='color:%1'>★ Best for this PC: %2</b> · %3 · %4<br><span style='color:%5'>%6</span>")
				.arg(PdTheme::colorHex(PdTheme::kOk), g.name.toHtmlEscaped(), bytes(double(g.totalBytes)),
					 bestFit.text.toHtmlEscaped(), PdTheme::colorHex(PdTheme::kDim),
					 bestLocal ? (tableInUseOverflow > 0
									  ? tr("You already have it. Its lookup table %1 doesn't fit in RAM: ≈ %2 is read "
										   "from the SSD (+%3 ms/token). The table list below shows what each size "
										   "costs here.")
											.arg(tableInUse.toHtmlEscaped(), bytes(double(tableInUseOverflow)))
											.arg(tableInUseMs, 0, 'f', 1)
									  : tr("You already have it."))
							   : tr("The largest quant that runs well with %1 VRAM and %2 RAM. Bigger = closer to the "
									"original model; smaller = faster and leaves more room for context.")
									 .arg(bytes(double(m_ctx->hw->snapshot().vramTotal())),
										  bytes(double(m_ctx->hw->snapshot().mem.totalPhys)))));
		m_best->show();
		m_files->scrollToItem(bestItem);
	} else {
		m_best->hide();
	}
	m_files->expandToDepth(0);
	if (wantedItem) {
		m_files->setCurrentItem(wantedItem);
		m_files->scrollToItem(wantedItem, QAbstractItemView::PositionAtCenter);
	}
	m_selection->clear();
	m_download->setEnabled(false);
	fillPlan(repo);
}

void PdHubPage::downloadSelected() {
	const QString root = PdSettings::downloadDir();
	if (root.isEmpty()) {
		QMessageBox::warning(this, tr("No download folder"), tr("Choose a download folder in Settings first."));
		return;
	}
	struct Pick {
		QString repo, path;
		qint64 size;
	};
	QList<Pick> picks;
	qint64 total = 0;
	for (QTreeWidgetItemIterator it(m_files); *it; ++it) {
		auto* i = *it;
		if (i->childCount() == 0 && i->checkState(0) == Qt::Checked && !i->data(0, PathRole).toString().isEmpty()) {
			picks.append({i->data(0, RepoRole).toString(), i->data(0, PathRole).toString(),
						  i->data(0, SizeRole).toLongLong()});
			total += i->data(0, SizeRole).toLongLong();
		}
	}
	if (picks.isEmpty())
		return;
	QDir().mkpath(root);
	const QStorageInfo vol(root);
	if (vol.isValid() && vol.bytesAvailable() < total + GiB) {
		QMessageBox::warning(this, tr("Not enough space"),
							 tr("%1 needed but only %2 free on %3.")
								 .arg(bytes(double(total)), bytes(double(vol.bytesAvailable())), vol.rootPath()));
		return;
	}
	// make sure the download folder is scanned for models
	QStringList dirs = PdSettings::modelDirs();
	if (!dirs.isEmpty() && !dirs.contains(root, Qt::CaseInsensitive)) {
		dirs << root;
		PdSettings::setModelDirs(dirs);
	}
	for (const auto& p : picks)
		m_ctx->downloads->enqueue(p.repo, p.path, p.size, root);
	fillFiles(currentRepo());
}

bool PdHubPage::haveFile(const QString& repo, const PdHfFile& f, const QHash<QString, qint64>& local) const {
	if (QFileInfo(PdDownloadManager::destinationFor(repo, f.path, PdSettings::downloadDir())).size() == f.size)
		return true;
	const auto it = local.constFind(f.path.section('/', -1).toLower());
	return it != local.constEnd() && (f.size <= 0 || it.value() == f.size);
}

namespace {
// the recommended one of several add-on files: the name containing pref (and not avoid), else the first
int pickFile(const QList<PdHfGroup>& groups, PdHfGroup::Kind kind, const QString& pref, const QString& avoid) {
	int first = -1;
	for (int i = 0; i < groups.size(); ++i) {
		if (groups[i].kind != kind)
			continue;
		if (first < 0)
			first = i;
		if (groups[i].name.contains(pref, Qt::CaseInsensitive) &&
			(avoid.isEmpty() || !groups[i].name.contains(avoid, Qt::CaseInsensitive)))
			return i;
	}
	return first;
}
QString tablePrecision(const QString& name) {
	static const QRegularExpression q(QStringLiteral("(BF16|F16|F32|Q8_0|Q6_K|Q5_1|Q5_K|Q4_K|IQ4_NL|IQ4_XS|Q4_0)"),
									  QRegularExpression::CaseInsensitiveOption);
	const auto m = q.match(name);
	return m.hasMatch() ? m.captured(1).toUpper() : QString();
}
QString tableWords(const QString& precision) {
	if (precision == QLatin1String("BF16") || precision == QLatin1String("F16") || precision == QLatin1String("F32"))
		return QObject::tr("Lossless");
	if (precision.startsWith(QLatin1String("Q8")))
		return QObject::tr("High precision");
	if (precision.startsWith(QLatin1String("Q5")) || precision.startsWith(QLatin1String("Q6")))
		return QObject::tr("More precise");
	return QObject::tr("Standard");
}
} // namespace

void PdHubPage::fillPlan(const QString& repo) {
	const QSignalBlocker b1(m_planQuant), b2(m_planTable), b3(m_planVision), b4(m_planMtp);
	m_planRepo = repo;
	m_planGroups = repo.isEmpty() ? QList<PdHfGroup>() : PdHfClient::groupFiles(m_fileCache.value(repo));
	m_planQuant->clear();
	m_planTable->clear();
	bool anyQuant = false;
	for (const auto& g : m_planGroups)
		anyQuant = anyQuant || g.kind == PdHfGroup::Kind::Quant;
	for (QWidget* w : std::initializer_list<QWidget*>{m_planVersionLabel, m_planQuant, m_planQuantNote, m_planTableRow,
													  m_planFeatures, m_planVision, m_planVisionNote, m_planMtp,
													  m_planMtpNote, m_planSummary, m_planDownload})
		w->setVisible(anyQuant);
	if (!anyQuant) {
		m_planIntro->setText(repo.isEmpty() ? tr("Pick a model on the left.")
						: m_fileCache.contains(repo) ? tr("This repository has no model files Paddock can run.")
													 : tr("Loading the file list…"));
		return;
	}
	const bool moe = isMoe(repo);
	Fit bestFit;
	const int best = bestGroup(m_planGroups, moe, &bestFit);
	const auto local = localFiles();
	int pick = -1;
	for (int i = 0; i < m_planGroups.size(); ++i) {
		const auto& g = m_planGroups[i];
		if (g.kind != PdHfGroup::Kind::Quant)
			continue;
		const Fit f = evaluate(g.totalBytes, moe);
		const bool here = groupLocal(g, local, nullptr);
		m_planQuant->addItem(QStringLiteral("%1%2 · %3 · %4%5")
								 .arg(i == best ? QStringLiteral("★ ") : QString(), g.name, bytes(double(g.totalBytes)),
									  f.brief.isEmpty() ? f.text : f.text, here ? tr(" · ✔ on this PC") : QString()),
							 i);
		m_planQuant->setItemData(m_planQuant->count() - 1, f.color, Qt::ForegroundRole);
		if (here && pick < 0)
			pick = m_planQuant->count() - 1; // the version already here: add features to it
		if (i == best && pick < 0 && !here)
			pick = -2 - (m_planQuant->count() - 1); // best, unless one is already here
	}
	int idx = pick >= 0 ? pick : pick <= -2 ? -2 - pick : 0;
	for (int k = 0; k < m_planQuant->count(); ++k) // a local one wins over the best pick
		if (m_planQuant->itemText(k).contains(tr("✔ on this PC"))) {
			idx = k;
			break;
		}
	if (const int wanted = wantedGroup(m_planGroups, moe); wanted >= 0) // the version searched for wins
		idx = m_planQuant->findData(wanted);
	m_planQuant->setCurrentIndex(idx);

	m_planIntro->setText(
		best >= 0 ? tr("<b style='color:%1'>★ %2 is the best version for this PC</b> (%3 VRAM, %4 RAM). Choose what "
					   "you want below; Paddock works out the files.")
						.arg(PdTheme::colorHex(PdTheme::kOk), m_planGroups[best].name.toHtmlEscaped(),
							 bytes(double(m_ctx->hw->snapshot().vramTotal())),
							 bytes(double(m_ctx->hw->snapshot().mem.totalPhys)))
				  : tr("None of the versions runs well on this PC. Choose what you want below; Paddock works out the "
					   "files."));

	// lookup tables: offered when the repo has table files (the quant's own last part is the standard one)
	const bool tables = pickFile(m_planGroups, PdHfGroup::Kind::Table, QString(), QString()) >= 0;
	m_planTableRow->setVisible(tables);
	if (tables) {
		m_planTable->addItem(tr("Standard (included with the version)"), -1);
		for (int i = 0; i < m_planGroups.size(); ++i) {
			const auto& g = m_planGroups[i];
			if (g.kind != PdHfGroup::Kind::Table)
				continue;
			const QString prec = tablePrecision(g.name);
			if (prec == QLatin1String("IQ4_NL"))
				continue; // the same as the standard one in the quants that need it
			m_planTable->addItem(tr("%1 (%2) · %3").arg(tableWords(prec), prec, bytes(double(g.totalBytes))), i);
		}
	}

	const int vis = pickFile(m_planGroups, PdHfGroup::Kind::Projector, QStringLiteral("F16"), QStringLiteral("BF16"));
	m_planVision->setVisible(vis >= 0);
	m_planVisionNote->setVisible(vis >= 0);
	if (vis >= 0) {
		m_planVision->setText(tr("Read images (screenshots, photos) · + %1").arg(bytes(double(m_planGroups[vis].totalBytes))));
		m_planVision->setChecked(groupLocal(m_planGroups[vis], local, nullptr));
	}
	int mtp = -1; // an MTP head (mtp-*.gguf); other draft models (dflash-*) need other settings
	for (int i = 0; i < m_planGroups.size(); ++i) {
		const auto& g = m_planGroups[i];
		if (g.kind != PdHfGroup::Kind::Mtp || !g.name.startsWith(QLatin1String("mtp-"), Qt::CaseInsensitive))
			continue;
		if (mtp < 0 || g.name.contains(QLatin1String("Q8_0"), Qt::CaseInsensitive))
			mtp = i;
	}
	m_planMtp->setVisible(mtp >= 0);
	m_planMtpNote->setVisible(mtp >= 0);
	if (mtp >= 0) {
		m_planMtp->setText(tr("A separate speed-up head · + %1").arg(bytes(double(m_planGroups[mtp].totalBytes))));
		m_planMtp->setChecked(groupLocal(m_planGroups[mtp], local, nullptr));
	}
	m_planFeatures->setVisible(vis >= 0 || mtp >= 0); // no add-ons in this repository: no heading
	m_planVision->setProperty("group", vis);
	m_planMtp->setProperty("group", mtp);
	updatePlan();
}

QList<PdHubPage::PlanFile> PdHubPage::planFiles() const {
	QList<PlanFile> out;
	if (m_planQuant->currentIndex() < 0)
		return out;
	const auto local = localFiles();
	const PdHfGroup& q = m_planGroups[m_planQuant->currentData().toInt()];
	const int table = m_planTableRow->isVisible() ? m_planTable->currentData().toInt() : -1;
	auto add = [&](const PdHfFile& f) { out.append({f.path, f.size, haveFile(m_planRepo, f, local)}); };
	const bool quantHere = groupLocal(q, local, nullptr);
	for (int i = 0; i < q.files.size(); ++i) {
		// another table replaces the quant's last part, which then isn't needed
		if (table >= 0 && q.files.size() > 1 && i == q.files.size() - 1)
			continue;
		if (quantHere && !haveFile(m_planRepo, q.files[i], local))
			continue; // here with another table (--ple): nothing missing
		add(q.files[i]);
	}
	if (table >= 0)
		for (const auto& f : m_planGroups[table].files)
			add(f);
	for (QCheckBox* c : {m_planVision, m_planMtp})
		if (c->isVisible() && c->isChecked() && c->property("group").toInt() >= 0)
			for (const auto& f : m_planGroups[c->property("group").toInt()].files)
				add(f);
	return out;
}

void PdHubPage::updatePlan() {
	if (m_planQuant->currentIndex() < 0)
		return;
	const bool moe = isMoe(m_planRepo);
	const PdHfGroup& q = m_planGroups[m_planQuant->currentData().toInt()];
	const Fit f = evaluate(q.totalBytes, moe);
	m_planQuantNote->setText(tr("%1. Bigger versions are closer to the original model; smaller ones are faster and "
								"leave more room for context.")
								 .arg(f.text));
	// tables: an estimate of the RAM left for one next to the rest of the model
	if (m_planTableRow->isVisible()) {
		const int table = m_planTable->currentData().toInt();
		const qint64 ownTable = q.files.size() > 1 ? q.files.last().size : 0;
		const auto& hw = m_ctx->hw->snapshot();
		// the model's plan when it is on this PC; otherwise an estimate: what doesn't fit in VRAM goes to RAM
		const bool planned = m_tableRoom >= 0;
		qint64 room = m_tableRoom;
		if (!planned) {
			const qint64 inRam = std::max<qint64>(0, q.totalBytes - ownTable - qint64(double(hw.vramTotal()) * 0.85));
			room = std::max<qint64>(0, hw.mem.totalPhys - inRam - 6 * GiB); // Windows and other programs
		}
		const qint64 size = table >= 0 ? m_planGroups[table].totalBytes : ownTable;
		const qint64 over = std::max<qint64>(0, size - room);
		const qint64 overStd = std::max<qint64>(0, ownTable - room);
		QString text = table < 0 ? tr("The table the model looks words up in, kept in system RAM.")
								 : tr("Slightly more accurate, a small difference in practice. Costs %1 more RAM "
									  "(and disk) than the standard table.")
									   .arg(bytes(double(std::max<qint64>(0, size - ownTable))));
		if (over == 0) {
			text += ' ' + (planned ? tr("Fits in RAM here: no speed cost.") : tr("Fits in RAM here (estimate)."));
		} else {
			const double ms = planned && m_tableMsPerGiB > 0 ? m_tableMsPerGiB * double(over) / double(GiB) : 0;
			QString slower;
			if (ms > 0 && m_localTps > 0) {
				const double base = 1000.0 / m_localTps;
				slower = tr(" (about %1% slower replies)").arg(qRound(100.0 * ms / (base + ms)));
			}
			text += ' ' + (ms > 0 ? tr("Here ≈ %1 doesn't fit in RAM and is read from the SSD: +%2 ms per token%3.")
										.arg(bytes(double(over)))
										.arg(ms, 0, 'f', 1)
										.arg(slower)
								  : tr("Here ≈ %1 doesn't fit in RAM and is read from the SSD: slower%2.")
										.arg(bytes(double(over)), planned ? QString() : tr(" (estimate)")));
			if (table >= 0 && over > overStd)
				text += ' ' + tr("The standard table is faster here.");
		}
		m_planTableNote->setText(text);
	}
	// what the features cost here: VRAM is the scarce part when the version already fills the GPU
	const bool gpuFull = f.verdict != Verdict::Vram;
	if (m_planVision->isVisible()) {
		const qint64 sz = m_planGroups[m_planVision->property("group").toInt()].totalBytes;
		m_planVisionNote->setText(
			gpuFull ? tr("Costs ≈ %1 VRAM while on. The GPU is already full with this version, so a little slower. "
						 "Switch it off any time (Models → Parts).")
						  .arg(bytes(double(sz) + 256.0 * 1024 * 1024))
					: tr("Costs ≈ %1 VRAM while on; this PC has room for it. Switch it off any time (Models → Parts).")
						  .arg(bytes(double(sz) + 256.0 * 1024 * 1024)));
	}
	if (m_planMtp->isVisible()) {
		const qint64 sz = m_planGroups[m_planMtp->property("group").toInt()].totalBytes;
		m_planMtpNote->setText(
			tr("Faster replies, same answers. The model has a head built in; this one only helps if it guesses "
			   "better (often a newer version). ") +
			(gpuFull ? tr("Costs ≈ %1 VRAM, and the GPU is already full here, which can cancel the gain: benchmark "
						  "with and without (Models → Parts).")
						   .arg(bytes(double(sz)))
					 : tr("Costs ≈ %1 VRAM; this PC has room for it.").arg(bytes(double(sz)))));
	}
	const auto files = planFiles();
	qint64 get = 0, have = 0;
	int n = 0, h = 0;
	for (const auto& pf : files) {
		if (pf.have) {
			have += pf.size;
			++h;
		} else {
			get += pf.size;
			++n;
		}
	}
	const QStorageInfo vol(PdSettings::downloadDir());
	QString text;
	if (n == 0)
		text = tr("<span style='color:%1'>✔ Everything chosen is on this PC.</span>").arg(PdTheme::colorHex(PdTheme::kOk));
	else
		text = tr("Downloads <b>%1 file(s), %2</b> into %3%4.")
				   .arg(n)
				   .arg(bytes(double(get)))
				   .arg(QDir::toNativeSeparators(PdDownloadManager::destinationFor(m_planRepo, QString(),
																				   PdSettings::downloadDir())))
				   .arg(vol.isValid() ? tr(" (%1 free)").arg(bytes(double(vol.bytesAvailable()))) : QString());
	if (h > 0 && n > 0)
		text += tr(" %1 file(s) are already here.").arg(h);
	QStringList names;
	for (const auto& pf : files)
		if (!pf.have)
			names << pf.path;
	m_planSummary->setText(text);
	m_planSummary->setToolTip(names.join('\n'));
	m_planDownload->setEnabled(n > 0);
}

void PdHubPage::downloadPlan() {
	const QString root = PdSettings::downloadDir();
	if (root.isEmpty()) {
		QMessageBox::warning(this, tr("No download folder"), tr("Choose a download folder in Settings first."));
		return;
	}
	qint64 total = 0;
	const auto files = planFiles();
	for (const auto& pf : files)
		if (!pf.have)
			total += pf.size;
	QDir().mkpath(root);
	const QStorageInfo vol(root);
	if (vol.isValid() && vol.bytesAvailable() < total + GiB) {
		QMessageBox::warning(this, tr("Not enough space"),
							 tr("%1 needed but only %2 free on %3.")
								 .arg(bytes(double(total)), bytes(double(vol.bytesAvailable())), vol.rootPath()));
		return;
	}
	QStringList dirs = PdSettings::modelDirs();
	if (!dirs.isEmpty() && !dirs.contains(root, Qt::CaseInsensitive)) {
		dirs << root;
		PdSettings::setModelDirs(dirs);
	}
	for (const auto& pf : files)
		if (!pf.have)
			m_ctx->downloads->enqueue(m_planRepo, pf.path, pf.size, root);
	fillFiles(currentRepo());
}

void PdHubPage::rebuildQueue() {
	m_queue->clear();
	const auto& items = m_ctx->downloads->items();
	for (int i = 0; i < items.size(); ++i) {
		auto* it = new QTreeWidgetItem(m_queue);
		it->setText(0, items[i].path);
		it->setToolTip(0, items[i].repo + "/" + items[i].path);
		auto* bar = new QProgressBar;
		bar->setRange(0, 1000);
		m_queue->setItemWidget(it, 1, bar);
		updateQueueRow(i);
	}
}

void PdHubPage::updateQueueRow(int index) {
	const auto& items = m_ctx->downloads->items();
	if (index < 0 || index >= items.size() || index >= m_queue->topLevelItemCount())
		return;
	const auto& d = items[index];
	auto* it = m_queue->topLevelItem(index);
	if (auto* bar = qobject_cast<QProgressBar*>(m_queue->itemWidget(it, 1))) {
		bar->setValue(d.total > 0 ? int(1000.0 * double(d.received) / double(d.total)) : 0);
		bar->setFormat(QStringLiteral("%1 / %2").arg(bytes(double(d.received)), bytes(double(d.total))));
	}
	const bool running = d.state == PdDownloadItem::State::Running;
	it->setText(2, running && d.bytesPerSec > 0 ? bytes(d.bytesPerSec) + "/s" : QString());
	it->setText(3, running && d.bytesPerSec > 0 && d.total > 0
					   ? PdFormat::duration(qint64(double(d.total - d.received) / d.bytesPerSec))
					   : QString());
	it->setText(4, d.error.isEmpty() ? PdDownloadManager::stateName(d.state)
									 : PdDownloadManager::stateName(d.state) + ": " + d.error);
	it->setForeground(4, d.state == PdDownloadItem::State::Failed ? PdTheme::kError
						 : d.state == PdDownloadItem::State::Done ? PdTheme::kOk
																  : PdTheme::kText);
}
