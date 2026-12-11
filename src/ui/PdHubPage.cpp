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
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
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
enum Role { RepoRole = Qt::UserRole, PathRole, SizeRole, RankRole, SortRole };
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
	m_query->setPlaceholderText(tr("search, e.g. Qwen, Gemma, coder…"));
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
	tabs->addTab(tr("Files"));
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
	m_ctx->hf->search(m_query->text(), m_author->text(), m_sort->currentData().toString());
}

void PdHubPage::scanForPc() {
	m_scanning = true;
	if (m_results.isEmpty()) {
		m_status->setText(tr("Searching…"));
		m_ctx->hf->search(m_query->text(), m_author->text(), m_sort->currentData().toString());
		return;
	}
	m_scanQueue.clear();
	for (int i = 0; i < m_results.size() && i < kScanLimit; ++i)
		if (!m_fileCache.contains(m_results[i].id))
			m_scanQueue << m_results[i].id;
	for (const auto& r : m_results)
		updateRepoRow(r.id);
	scanNext();
}

void PdHubPage::scanNext() {
	if (m_scanQueue.isEmpty()) {
		if (m_scanning)
			m_status->setText(tr("%1 GGUF repositories · top %2 checked against this PC (VRAM %3, RAM %4)")
								  .arg(m_results.size())
								  .arg(std::min<qsizetype>(m_results.size(), kScanLimit))
								  .arg(bytes(double(m_ctx->hw->snapshot().vramTotal())),
									   bytes(double(m_ctx->hw->snapshot().mem.totalPhys))));
		m_scanning = false;
		applyFilter();
		return;
	}
	// two requests in flight keeps it quick without hammering the API
	while (!m_scanQueue.isEmpty() && m_pending.size() < 2) {
		const QString repo = m_scanQueue.takeFirst();
		m_pending.insert(repo);
		m_ctx->hf->listFiles(repo);
	}
	m_status->setText(tr("Checking quants against this PC… %1 left").arg(m_scanQueue.size() + m_pending.size()));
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
	m_status->setText(tr("%1 GGUF repositories").arg(repos.size()));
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
	const int best = bestGroup(groups, isMoe(repo), &fit);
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
		it->setHidden(only && rank >= 0 && rank < 90);
	}
}

void PdHubPage::showRepo(const QString& repo) {
	m_files->clear();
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
	// Lookup tables (engram): if this repo's model is on this PC, plan it the way the Launch page would and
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
			tableInUseOverflow = p.tableOverflow;
			tableInUseMs = p.tableMsPerTok;
			break;
		}
	}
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
								 "Settings → Models or on the Launch page."));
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
	m_selection->clear();
	m_download->setEnabled(false);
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
