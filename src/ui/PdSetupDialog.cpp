#include "ui/PdSetupDialog.h"

#include "core/PdDownloadManager.h"
#include "core/PdFormat.h"
#include "core/PdHardware.h"
#include "core/PdLlamaUpdater.h"
#include "core/PdSettings.h"
#include "ui/PdAppContext.h"
#include "ui/PdMakerIcons.h"
#include "ui/PdTheme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QStorageInfo>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent>

using PdFormat::bytes;
using PdFormat::GiB;

namespace {
constexpr int kModelScanLimit = 24;

QLabel* para(const QString& text) {
	auto* l = new QLabel(text);
	l->setWordWrap(true);
	l->setTextFormat(Qt::RichText);
	l->setOpenExternalLinks(true);
	return l;
}

QString ok(const QString& t) {
	return QStringLiteral("<span style='color:%1'>✔</span> %2").arg(PdTheme::colorHex(PdTheme::kOk), t);
}
QString warn(const QString& t) {
	return QStringLiteral("<span style='color:%1'>⚠</span> %2").arg(PdTheme::colorHex(PdTheme::kWarn), t);
}
QString dimmed(const QString& t) {
	return QStringLiteral("<span style='color:%1'>%2</span>").arg(PdTheme::colorHex(PdTheme::kDim), t);
}
} // namespace

PdSetupDialog::PdSetupDialog(PdAppContext* ctx, QWidget* parent) : QDialog(parent), m_ctx(ctx) {
	setWindowTitle(tr("Set up Paddock"));
	resize(940, 640);
	m_updater = new PdLlamaUpdater(this);
	m_hf = new PdHfClient(this);
	m_hf->setToken(PdSettings::hfToken());

	auto* h = new QHBoxLayout(this);
	h->setContentsMargins(0, 0, 0, 0);
	h->setSpacing(0);

	// step list
	auto* side = new QFrame;
	side->setObjectName("sidebar");
	side->setFixedWidth(210);
	auto* sv = new QVBoxLayout(side);
	sv->setContentsMargins(0, 18, 0, 0);
	auto* brand = new QLabel(tr("<span style='font-size:13pt; font-weight:700'>Set up Paddock</span>"));
	brand->setContentsMargins(20, 0, 12, 10);
	sv->addWidget(brand);
	m_steps = new QListWidget;
	m_steps->setObjectName("nav");
	m_steps->setFrameShape(QFrame::NoFrame);
	m_steps->setAttribute(Qt::WA_TransparentForMouseEvents); // progress indicator, not navigation
	m_steps->setFocusPolicy(Qt::NoFocus);
	for (const QString& s : {tr("1  This PC"), tr("2  Folders"), tr("3  llama.cpp"), tr("4  First model"),
							 tr("5  Done")})
		m_steps->addItem(s);
	sv->addWidget(m_steps, 1);
	h->addWidget(side);

	auto* right = new QVBoxLayout;
	right->setContentsMargins(28, 22, 28, 18);
	right->setSpacing(12);
	m_pages = new QStackedWidget;
	m_pages->addWidget(buildWelcome());
	m_pages->addWidget(buildFolders());
	m_pages->addWidget(buildLlama());
	m_pages->addWidget(buildModel());
	m_pages->addWidget(buildDone());
	right->addWidget(m_pages, 1);
	auto* buttons = new QHBoxLayout;
	m_back = new QPushButton(tr("Back"));
	m_back->setIcon(QIcon(QStringLiteral(":/icons/back.svg")));
	m_back->setIconSize(QSize(16, 16));
	m_next = new QPushButton(tr("Next"));
	m_next->setIcon(QIcon(QStringLiteral(":/icons/next.svg")));
	m_next->setIconSize(QSize(16, 16));
	m_next->setLayoutDirection(Qt::RightToLeft); // keep the chevron on the right of the text
	m_next->setObjectName("primary");
	m_next->setMinimumWidth(140);
	buttons->addWidget(m_back);
	buttons->addStretch();
	buttons->addWidget(m_next);
	right->addLayout(buttons);
	h->addLayout(right, 1);

	connect(m_back, &QPushButton::clicked, this, [this] { goTo(m_step - 1); });
	connect(m_next, &QPushButton::clicked, this, [this] {
		if (m_step == Done)
			finish();
		else
			goTo(m_step + 1);
	});

	// hardware probes that the main snapshot does not cover (other GPU vendors, driver CUDA)
	auto* watcher = new QFutureWatcher<QPair<QStringList, QString>>(this);
	connect(watcher, &QFutureWatcher<QPair<QStringList, QString>>::finished, this, [this, watcher] {
		const auto r = watcher->result();
		watcher->deleteLater();
		m_adapters = r.first;
		m_driverCuda = r.second;
		m_probed = true;
		refreshWelcome();
		if (m_releasesLoaded)
			onReleases({}); // re-recommend with the full picture
	});
	watcher->setFuture(QtConcurrent::run([] {
		return qMakePair(PdHardware::queryDisplayAdapters(), PdLlamaUpdater::driverCudaVersion());
	}));

	connect(ctx->hw, &PdHardwareMonitor::staticInfoReady, this, [this] {
		refreshWelcome();
		refreshFolders();
	});
	connect(ctx, &PdAppContext::llamaChanged, this, [this] {
		refreshLlamaState();
		refreshFolders();
	});
	connect(ctx, &PdAppContext::modelsChanged, this, [this] {
		if (m_step == Model)
			showCandidates();
	});
	connect(m_updater, &PdLlamaUpdater::updatesChecked, this, &PdSetupDialog::onReleases);
	connect(m_updater, &PdLlamaUpdater::installProgress, this, [this](const QString& m) { m_llamaStatus->setText(m); });
	connect(m_updater, &PdLlamaUpdater::installFinished, this, [this](const QString& dir, const QString& err) {
		m_installing = false;
		if (!err.isEmpty()) {
			m_llamaStatus->setText(warn(tr("Install failed: %1").arg(err.toHtmlEscaped())));
			updateButtons();
			return;
		}
		// the zips are not needed any more
		QFile::remove(m_zipPath);
		if (!m_cudartPath.isEmpty())
			QFile::remove(m_cudartPath);
		PdSettings::setLlamaDir(dir);
		m_ctx->refreshLlama();
		m_ctx->hw->refreshStatic(PdSettings::llamaServerExe());
		m_llamaInstalled = true;
		m_llamaBar->setValue(m_llamaBar->maximum());
		m_llamaStatus->setText(ok(tr("Installed into %1").arg(QDir::toNativeSeparators(dir).toHtmlEscaped())));
		updateButtons();
	});
	connect(ctx->downloads, &PdDownloadManager::itemProgress, this, &PdSetupDialog::updateProgress);
	connect(ctx->downloads, &PdDownloadManager::itemsChanged, this, &PdSetupDialog::updateProgress);
	connect(ctx->downloads, &PdDownloadManager::fileCompleted, this, [this](const QString& dest) {
		if (dest == m_zipPath || dest == m_cudartPath)
			tryInstallLlama();
		if (m_modelDests.contains(dest))
			m_ctx->rescanModels();
	});
	connect(ctx, &PdAppContext::modelsChanged, this, [this] {
		if (m_ctx->scanning || m_step != Model)
			return;
		updateModelIntro();
		if (!m_candidates.isEmpty())
			showCandidates();
	});
	connect(m_hf, &PdHfClient::searchDone, this, &PdSetupDialog::onModelSearch);
	connect(m_hf, &PdHfClient::filesDone, this, &PdSetupDialog::onModelFiles);

	refreshWelcome();
	refreshFolders();
	goTo(Welcome);
}

// ── pages ───────────────────────────────────────────────────────────────────

QWidget* PdSetupDialog::buildWelcome() {
	auto* w = new QWidget;
	auto* v = new QVBoxLayout(w);
	v->setContentsMargins(0, 0, 0, 0);
	v->setSpacing(12);
	v->addWidget(PdTheme::heading(tr("Welcome to Paddock")));
	v->addWidget(para(tr("Paddock runs AI models on your own PC with <b>llama.cpp</b>. This setup takes a few "
						 "minutes: it looks at your hardware, installs llama.cpp and helps you pick a first model "
						 "that runs well here. Nothing leaves your PC except the downloads.")));
	QVBoxLayout* b = nullptr;
	v->addWidget(PdTheme::card(tr("This PC"), w, &b));
	m_hwText = para({});
	m_hwText->setOpenExternalLinks(false);
	connect(m_hwText, &QLabel::linkActivated, this, [](const QString& link) {
		if (link == QLatin1String("pd:pagefile"))
			QProcess::startDetached(QStringLiteral("SystemPropertiesPerformance.exe"), {});
	});
	b->addWidget(m_hwText);
	QVBoxLayout* mb = nullptr;
	v->addWidget(PdTheme::card(tr("Here for your photos in Mosavo?"), w, &mb));
	mb->addWidget(para(tr("Then skip all this: one button sets up what Mosavo needs.")));
	auto* mosavo = new QPushButton(tr("Set up for Mosavo"));
	auto* mrow = new QHBoxLayout;
	mrow->addWidget(mosavo);
	mrow->addStretch();
	mb->addLayout(mrow);
	connect(mosavo, &QPushButton::clicked, this, [this] {
		PdSettings::setSetupDone(true);
		emit m_ctx->showPage(QStringLiteral("mosavo"));
		accept();
	});
	v->addStretch();
	return w;
}

QWidget* PdSetupDialog::buildFolders() {
	auto* w = new QWidget;
	auto* v = new QVBoxLayout(w);
	v->setContentsMargins(0, 0, 0, 0);
	v->setSpacing(12);
	v->addWidget(PdTheme::heading(tr("Where should things go?")));

	QVBoxLayout* b = nullptr;
	v->addWidget(PdTheme::card(tr("Models"), w, &b, tr("10–40 GB each")));
	b->addWidget(PdTheme::dim(tr("Models are big and are read again whenever they don't fit in memory, so pick "
								 "your fastest drive with the most free space. Avoid hard disks.")));
	m_drives = new QTreeWidget;
	m_drives->setHeaderLabels({tr("Drive"), tr("Disk"), tr("Free"), QString()});
	m_drives->setRootIsDecorated(false);
	m_drives->setMaximumHeight(130);
	PdTheme::autoColumns(m_drives);
	b->addWidget(m_drives);
	auto* mrow = new QHBoxLayout;
	m_modelsEdit = new QLineEdit;
	auto* mBrowse = new QPushButton(tr("Browse…"));
	mrow->addWidget(new QLabel(tr("Folder")));
	mrow->addWidget(m_modelsEdit, 1);
	mrow->addWidget(mBrowse);
	b->addLayout(mrow);

	v->addWidget(PdTheme::card(tr("llama.cpp"), w, &b, tr("≈ 0.3–1 GB per build")));
	m_existingLlama = para({});
	b->addWidget(m_existingLlama);
	auto* lrow = new QHBoxLayout;
	m_llamaRootEdit = new QLineEdit(QDir::toNativeSeparators(PdSettings::defaultLlamaRoot()));
	auto* lBrowse = new QPushButton(tr("Browse…"));
	lrow->addWidget(new QLabel(tr("Install builds into")));
	lrow->addWidget(m_llamaRootEdit, 1);
	lrow->addWidget(lBrowse);
	b->addLayout(lrow);
	b->addWidget(PdTheme::dim(tr("Each build gets its own sub-folder, so updates never break a working one.")));
	m_foldersNote = para({});
	v->addWidget(m_foldersNote);
	v->addStretch();

	connect(m_drives, &QTreeWidget::itemSelectionChanged, this, [this] {
		const auto items = m_drives->selectedItems();
		if (items.isEmpty())
			return;
		m_modelsEdit->setText(QDir::toNativeSeparators(items.first()->data(0, Qt::UserRole).toString() + "LLM-Models"));
		m_modelsEdited = true;
		refreshFolders();
	});
	connect(m_modelsEdit, &QLineEdit::textEdited, this, [this] {
		m_modelsEdited = true;
		refreshFolders();
	});
	connect(mBrowse, &QPushButton::clicked, this, [this] {
		const QString d = QFileDialog::getExistingDirectory(this, tr("Models folder"), modelsDir());
		if (d.isEmpty())
			return;
		m_modelsEdit->setText(QDir::toNativeSeparators(d));
		m_modelsEdited = true;
		refreshFolders();
	});
	connect(lBrowse, &QPushButton::clicked, this, [this] {
		const QString d = QFileDialog::getExistingDirectory(this, tr("llama.cpp folder"), llamaRoot());
		if (!d.isEmpty())
			m_llamaRootEdit->setText(QDir::toNativeSeparators(d));
	});
	return w;
}

QWidget* PdSetupDialog::buildLlama() {
	auto* w = new QWidget;
	auto* v = new QVBoxLayout(w);
	v->setContentsMargins(0, 0, 0, 0);
	v->setSpacing(12);
	v->addWidget(PdTheme::heading(tr("Install llama.cpp")));
	v->addWidget(para(tr("llama.cpp is the engine that runs the models. Paddock downloads the official build from "
						 "<a href='https://github.com/ggml-org/llama.cpp/releases' style='color:%1'>GitHub</a> that "
						 "matches your graphics card, plus the CUDA runtime DLLs NVIDIA cards need.")
						  .arg(PdTheme::colorHex(PdTheme::kAccent))));
	QVBoxLayout* b = nullptr;
	v->addWidget(PdTheme::card({}, w, &b));
	m_llamaState = para({});
	b->addWidget(m_llamaState);
	m_reinstall = new QCheckBox(tr("Install the newest build anyway"));
	b->addWidget(m_reinstall);
	auto* vrow = new QHBoxLayout;
	m_variantLabel = new QLabel(tr("Build for"));
	vrow->addWidget(m_variantLabel);
	m_variant = new QComboBox;
	m_variant->setMinimumWidth(220);
	// as wide as its longest entry ("cuda-13.5  ★ recommended" and the like)
	m_variant->setSizeAdjustPolicy(QComboBox::AdjustToContents);
	m_variant->setEnabled(false);
	vrow->addWidget(m_variant);
	vrow->addStretch();
	b->addLayout(vrow);
	m_variantWhy = PdTheme::dim({});
	b->addWidget(m_variantWhy);
	m_releaseInfo = para({});
	b->addWidget(m_releaseInfo);
	auto* irow = new QHBoxLayout;
	m_install = new QPushButton(tr("Download && install"));
	m_install->setObjectName("primary");
	m_install->setEnabled(false);
	m_llamaBar = new QProgressBar;
	m_llamaBar->setRange(0, 1000);
	m_llamaBar->setValue(0);
	m_llamaBar->setTextVisible(true);
	m_llamaBar->setFormat(QString());
	irow->addWidget(m_install);
	irow->addWidget(m_llamaBar, 1);
	b->addLayout(irow);
	m_llamaStatus = para({});
	b->addWidget(m_llamaStatus);
	v->addStretch();

	connect(m_install, &QPushButton::clicked, this, &PdSetupDialog::startLlamaInstall);
	connect(m_reinstall, &QCheckBox::toggled, this, [this] { refreshLlamaState(); });
	connect(m_variant, &QComboBox::currentIndexChanged, this, [this] {
		if (!m_releasesLoaded)
			return;
		m_install->setEnabled(false);
		m_releaseInfo->setText(dimmed(tr("Looking up the build…")));
		m_checkedVariant = m_variant->currentData().toString();
		PdLlamaInstall probe;
		probe.variant = m_checkedVariant;
		m_updater->checkForUpdates(probe);
	});
	return w;
}

QWidget* PdSetupDialog::buildModel() {
	auto* w = new QWidget;
	auto* v = new QVBoxLayout(w);
	v->setContentsMargins(0, 0, 0, 0);
	v->setSpacing(12);
	v->addWidget(PdTheme::heading(tr("Pick a first model")));
	m_modelIntro = para({});
	v->addWidget(m_modelIntro);
	m_models = new QTreeWidget;
	m_models->setIconSize(QSize(16, 16));
	m_models->setHeaderLabels({tr("Model"), tr("Quant"), tr("Size"), tr("Runs as"), tr("Released")});
	m_models->setRootIsDecorated(false);
	PdTheme::autoColumns(m_models, 0); // model name
	v->addWidget(m_models, 1);
	m_wantVision = new QCheckBox;
	m_wantVision->setToolTip(tr("Lets the model read images you paste into the chat. Uses about 1 GB of VRAM; "
								"you can switch it on or off later under Settings → Models."));
	m_wantMtp = new QCheckBox;
	m_wantMtp->setToolTip(tr("A separate multi-token-prediction head for speculative decoding. Often newer than "
							 "the one built into the model, so replies come faster. Small download."));
	m_wantMtp->setChecked(true);
	v->addWidget(m_wantMtp);
	v->addWidget(m_wantVision);
	m_wantMtp->hide();
	m_wantVision->hide();
	auto* row = new QHBoxLayout;
	m_download = new QPushButton(tr("Download selected model"));
	m_download->setObjectName("primary");
	m_download->setEnabled(false);
	m_modelBar = new QProgressBar;
	m_modelBar->setRange(0, 1000);
	m_modelBar->setFormat(QString());
	row->addWidget(m_download);
	row->addWidget(m_modelBar, 1);
	v->addLayout(row);
	m_modelStatus = para({});
	v->addWidget(m_modelStatus);

	connect(m_models, &QTreeWidget::itemSelectionChanged, this, [this] {
		m_download->setEnabled(!m_models->selectedItems().isEmpty() && m_modelDests.isEmpty());
		updateExtras();
	});
	connect(m_download, &QPushButton::clicked, this, &PdSetupDialog::downloadModel);
	return w;
}

QWidget* PdSetupDialog::buildDone() {
	auto* w = new QWidget;
	auto* v = new QVBoxLayout(w);
	v->setContentsMargins(0, 0, 0, 0);
	v->setSpacing(12);
	v->addWidget(PdTheme::heading(tr("All set")));
	QVBoxLayout* b = nullptr;
	v->addWidget(PdTheme::card({}, w, &b));
	m_summary = para({});
	b->addWidget(m_summary);
	v->addWidget(para(tr("Next: the <b>Configure</b> page picks settings for your model and starts it. You can "
						 "run this setup again from <b>Settings</b>.")));
	v->addStretch();
	return w;
}

// ── navigation ──────────────────────────────────────────────────────────────

void PdSetupDialog::goTo(int step) {
	step = std::clamp(step, 0, StepCount - 1);
	if (m_step == Folders && step != Folders) {
		// apply the folder choices
		QDir().mkpath(modelsDir());
		PdSettings::setDownloadDir(modelsDir());
		QStringList dirs = PdSettings::modelDirs();
		if (!dirs.isEmpty() && !dirs.contains(modelsDir(), Qt::CaseInsensitive)) {
			dirs << modelsDir();
			PdSettings::setModelDirs(dirs);
		}
		m_ctx->rescanModels(); // what is already in the chosen folder
	}
	m_step = step;
	m_pages->setCurrentIndex(step);
	m_steps->setCurrentRow(step);
	if (step == Folders)
		refreshFolders();
	else if (step == Llama)
		enterLlama();
	else if (step == Model)
		enterModel();
	else if (step == Done)
		refreshDone();
	updateButtons();
}

void PdSetupDialog::updateButtons() {
	m_back->setVisible(m_step > Welcome);
	QString next = tr("Next");
	if (m_step == Welcome)
		next = tr("Let's go");
	else if (m_step == Llama && !llamaOk())
		next = m_installing ? tr("Continue") : tr("Skip for now");
	else if (m_step == Model && m_modelDests.isEmpty())
		next = tr("Skip for now");
	else if (m_step == Done)
		next = tr("Finish");
	m_next->setText(next);
	// a chevron says "there's more"; Finish closes the setup
	m_next->setIcon(m_step == Done ? QIcon() : QIcon(QStringLiteral(":/icons/next.svg")));
	m_install->setEnabled(m_releasesLoaded && !m_installing && !m_updater->newer().isEmpty() &&
						  (!m_ctx->llama.exists || m_reinstall->isChecked() || !llamaOk()));
}

void PdSetupDialog::finish() {
	PdSettings::setSetupDone(true);
	m_ctx->rescanModels();
	emit m_ctx->showPage(!m_modelDests.isEmpty() ? QStringLiteral("hub") : QStringLiteral("launch"));
	accept();
}

QString PdSetupDialog::llamaRoot() const {
	const QString t = m_llamaRootEdit->text().trimmed();
	return QDir::fromNativeSeparators(t.isEmpty() ? PdSettings::defaultLlamaRoot() : t);
}

QString PdSetupDialog::modelsDir() const {
	return QDir::fromNativeSeparators(m_modelsEdit->text().trimmed());
}

bool PdSetupDialog::llamaOk() const {
	const auto& l = m_ctx->llama;
	return l.exists && l.cudaOk() && !l.driverTooOld();
}

// ── welcome ─────────────────────────────────────────────────────────────────

void PdSetupDialog::refreshWelcome() {
	const auto& s = m_ctx->hw->snapshot();
	if (!s.staticReady) {
		m_hwText->setText(dimmed(tr("Looking at your hardware…")));
		return;
	}
	QStringList lines;
	lines << ok(tr("<b>%1</b> · %2 cores / %3 threads").arg(s.cpu.name.toHtmlEscaped()).arg(s.cpu.physicalCores).arg(s.cpu.logicalCores));
	if (!s.gpus.isEmpty()) {
		for (const auto& g : s.gpus)
			lines << ok(tr("<b>%1</b> · %2 VRAM%3")
							.arg(g.name.toHtmlEscaped(), bytes(double(g.vramTotal)),
								 !m_driverCuda.isEmpty() ? tr(" · driver supports CUDA %1").arg(m_driverCuda)
								 : g.luid.isEmpty()		 ? QString()
														 : tr(" · runs through Vulkan")));
	} else if (!m_adapters.isEmpty()) {
		lines << ok(tr("<b>%1</b> (runs through Vulkan)").arg(m_adapters.join(", ").toHtmlEscaped()));
	} else if (m_probed) {
		lines << warn(tr("No graphics card llama.cpp can use; models run on the CPU (fine for small ones)."));
	}
	lines << ok(tr("<b>%1</b> RAM%2")
					.arg(bytes(double(s.mem.totalPhys)))
					.arg(s.storage.ram.mtps > 0 ? tr(" · %1 MT/s").arg(s.storage.ram.mtps) : QString()));
	if (const auto pf = s.pageFileAdvice(); pf.level != PdPageFileAdvice::Level::Ok)
		lines << warn(QStringLiteral("<b>%1</b> %2 <a href='pd:pagefile' style='color:%3'>Open virtual memory "
									 "settings</a>")
						  .arg(pf.headline.toHtmlEscaped(), pf.steps.toHtmlEscaped(),
							   PdTheme::colorHex(PdTheme::kAccent)));
	else
		lines << ok(tr("Page file: %1").arg(bytes(double(s.pageFile.effectiveBytes))));
	int ssd = 0;
	for (const auto& d : s.storage.disks)
		if (d.media != QLatin1String("HDD"))
			++ssd;
	lines << ok(tr("%1 disk(s), %2 SSD").arg(s.storage.disks.size()).arg(ssd));
	m_hwText->setText(lines.join("<br>"));
}

// ── folders ─────────────────────────────────────────────────────────────────

void PdSetupDialog::refreshFolders() {
	const auto& s = m_ctx->hw->snapshot();
	// models: default from the app (roomiest SSD), unless the user picked something
	if (!m_modelsEdited) {
		if (PdSettings::downloadDir().isEmpty())
			m_ctx->ensureDefaults();
		if (!PdSettings::downloadDir().isEmpty())
			m_modelsEdit->setText(QDir::toNativeSeparators(PdSettings::downloadDir()));
	}
	if (s.staticReady && m_drives->topLevelItemCount() == 0) {
		const QSignalBlocker block(m_drives);
		for (const auto& vol : s.storage.volumes) {
			const PdDiskInfo* d = nullptr;
			for (const auto& disk : s.storage.disks)
				if (disk.number == vol.diskNumber)
					d = &disk;
			auto* it = new QTreeWidgetItem(m_drives);
			it->setData(0, Qt::UserRole, vol.root);
			it->setText(0, vol.root.left(2) + (vol.label.isEmpty() ? QString() : "  " + vol.label));
			it->setText(1, d ? QStringLiteral("%1 · %2 %3").arg(d->name, d->bus, d->media) : QString());
			it->setText(2, bytes(double(vol.freeBytes), 0));
			if (d && d->media == QLatin1String("HDD")) {
				it->setText(3, tr("slow"));
				it->setForeground(3, PdTheme::kWarn);
			}
		}
	}
	{
		// highlight the drive of the current choice
		const QSignalBlocker block(m_drives);
		for (int i = 0; i < m_drives->topLevelItemCount(); ++i) {
			auto* it = m_drives->topLevelItem(i);
			it->setSelected(modelsDir().startsWith(it->data(0, Qt::UserRole).toString(), Qt::CaseInsensitive));
		}
	}

	const auto& l = m_ctx->llama;
	m_existingLlama->setText(l.exists ? ok(tr("Found llama.cpp build %1 in %2. Paddock keeps using it; new builds go "
											  "into the folder below.")
											   .arg(l.build)
											   .arg(QDir::toNativeSeparators(l.dir).toHtmlEscaped()))
									  : dimmed(tr("No llama.cpp found on this PC yet.")));

	QStringList notes;
	const QStorageInfo vol(QFileInfo(modelsDir()).exists() ? modelsDir() : modelsDir().left(3));
	if (vol.isValid() && vol.bytesAvailable() < 40 * GiB)
		notes << warn(tr("Only %1 free on %2; most good models need 15–40 GB.")
						  .arg(bytes(double(vol.bytesAvailable())), vol.rootPath()));
	if (modelsDir().isEmpty())
		notes << warn(tr("Choose a folder for models."));
	m_foldersNote->setText(notes.join("<br>"));
}

// ── llama.cpp ───────────────────────────────────────────────────────────────

void PdSetupDialog::enterLlama() {
	refreshLlamaState();
	if (!m_releasesLoaded && !m_installing) {
		m_releaseInfo->setText(dimmed(tr("Looking up the latest llama.cpp release on GitHub…")));
		// first pass learns the variants; the CPU build exists in every release
		m_checkedVariant = QStringLiteral("cpu");
		PdLlamaInstall probe;
		probe.variant = m_checkedVariant;
		m_updater->checkForUpdates(probe);
	}
}

void PdSetupDialog::onReleases(const QString& error) {
	if (!error.isEmpty()) {
		m_releaseInfo->setText(warn(tr("Could not reach GitHub: %1").arg(error.toHtmlEscaped())));
		return;
	}
	if (!m_releasesLoaded) {
		m_releasesLoaded = true;
		const QSignalBlocker block(m_variant);
		m_variant->clear();
		const QStringList variants = m_updater->variants();
		QString why;
		const QString rec = PdLlamaUpdater::recommendVariant(variants, m_driverCuda, m_adapters, &why);
		for (const auto& v : variants) {
			QString label = v;
			if (v.startsWith(QLatin1String("cuda-")))
				label = tr("NVIDIA (CUDA %1)").arg(v.mid(5));
			else if (v == QLatin1String("vulkan"))
				label = tr("Any GPU (Vulkan)");
			else if (v == QLatin1String("cpu"))
				label = tr("CPU only");
			else if (v.startsWith(QLatin1String("rocm")))
				label = tr("AMD (ROCm %1)").arg(v.mid(5));
			if (v == rec)
				label += tr("  ★ recommended");
			m_variant->addItem(label, v);
		}
		m_variant->setCurrentIndex(std::max(0, m_variant->findData(rec)));
		m_variant->setEnabled(true);
		m_variantWhy->setText(why);
	}
	const QString wanted = m_variant->currentData().toString();
	if (!wanted.isEmpty() && wanted != m_checkedVariant) {
		m_checkedVariant = wanted;
		PdLlamaInstall probe;
		probe.variant = wanted;
		m_updater->checkForUpdates(probe);
		return;
	}
	const auto& rel = m_updater->newer();
	if (rel.isEmpty()) {
		m_releaseInfo->setText(warn(tr("No recent build for this choice; pick another one.")));
	} else {
		const auto& r = rel.first();
		const bool cuda = wanted.startsWith(QLatin1String("cuda-")) && !r.cudartUrl.isEmpty();
		m_releaseInfo->setText(tr("Latest: <b>%1</b> from %2 · download %3%4")
								   .arg(r.tag, r.published.toLocalTime().toString("yyyy-MM-dd"),
										bytes(double(r.zipSize)),
										cuda ? tr(" + CUDA runtime %1").arg(bytes(double(r.cudartSize))) : QString()));
	}
	updateButtons();
}

void PdSetupDialog::refreshLlamaState() {
	const auto& l = m_ctx->llama;
	if (l.exists) {
		QString t = ok(tr("llama.cpp build <b>%1</b> (%2) is installed in %3")
						   .arg(l.build)
						   .arg(l.variant.isEmpty() ? tr("unknown variant") : l.variant)
						   .arg(QDir::toNativeSeparators(l.dir).toHtmlEscaped()));
		if (!l.cudaOk())
			t += "<br>" + warn(tr("The CUDA runtime DLLs are missing; install again with the CUDA runtime."));
		if (l.driverTooOld())
			t += "<br>" + warn(tr("The NVIDIA driver is older than this build needs; update the driver or install "
								  "a build for an older CUDA version."));
		m_llamaState->setText(t);
		m_reinstall->setVisible(llamaOk());
	} else {
		m_llamaState->setText(dimmed(tr("Not installed yet.")));
		m_reinstall->setVisible(false);
	}
	const bool choose = !l.exists || !llamaOk() || m_reinstall->isChecked() || m_installing || m_llamaInstalled;
	for (QWidget* wdg : std::initializer_list<QWidget*>{m_variantLabel, m_variant, m_variantWhy, m_releaseInfo, m_install, m_llamaBar})
		wdg->setVisible(choose);
	updateButtons();
}

void PdSetupDialog::startLlamaInstall() {
	const auto& rel = m_updater->newer();
	if (rel.isEmpty())
		return;
	const auto r = rel.first();
	m_installRoot = llamaRoot();
	if (!QDir().mkpath(m_installRoot)) {
		m_llamaStatus->setText(warn(tr("Cannot create %1").arg(QDir::toNativeSeparators(m_installRoot))));
		return;
	}
	const QStorageInfo vol(m_installRoot);
	if (vol.isValid() && vol.bytesAvailable() < r.zipSize * 3 + r.cudartSize * 3) {
		m_llamaStatus->setText(warn(tr("Not enough free space on %1.").arg(vol.rootPath())));
		return;
	}
	m_zipPath = QDir(m_installRoot).filePath(r.zipName);
	m_cudartPath = m_checkedVariant.startsWith(QLatin1String("cuda-")) && !r.cudartUrl.isEmpty()
					   ? QDir(m_installRoot).filePath(r.cudartName)
					   : QString();
	m_installing = true;
	m_llamaInstalled = false;
	m_ctx->downloads->enqueueUrl(r.zipUrl, "llama.cpp/" + r.zipName, m_zipPath, r.zipSize);
	if (!m_cudartPath.isEmpty())
		m_ctx->downloads->enqueueUrl(r.cudartUrl, "llama.cpp/" + r.cudartName, m_cudartPath, r.cudartSize);
	m_llamaStatus->setText(dimmed(tr("Downloading…")));
	refreshLlamaState();
	tryInstallLlama(); // files may already be there
}

void PdSetupDialog::tryInstallLlama() {
	if (!m_installing || m_zipPath.isEmpty())
		return;
	if (!QFileInfo::exists(m_zipPath) || (!m_cudartPath.isEmpty() && !QFileInfo::exists(m_cudartPath)))
		return;
	m_llamaStatus->setText(dimmed(tr("Unpacking…")));
	m_updater->install(m_zipPath, m_cudartPath, PdLlamaInstall{}, m_installRoot);
}

void PdSetupDialog::updateProgress() {
	auto sum = [this](const QStringList& dests, QProgressBar* bar, QLabel* status, bool* failed) {
		qint64 got = 0, total = 0;
		double rate = 0;
		*failed = false;
		bool any = false;
		for (const auto& it : m_ctx->downloads->items()) {
			if (!dests.contains(it.dest))
				continue;
			any = true;
			got += it.state == PdDownloadItem::State::Done ? it.total : it.received;
			total += it.total;
			rate += it.bytesPerSec;
			if (it.state == PdDownloadItem::State::Failed) {
				*failed = true;
				status->setText(warn(tr("Download failed: %1 — retry it from the Hugging Face page's download list.")
										 .arg(it.error.toHtmlEscaped())));
			}
		}
		if (!any || total <= 0)
			return;
		bar->setValue(int(1000.0 * double(got) / double(total)));
		bar->setFormat(rate > 0 ? QStringLiteral("%1 / %2 · %3/s · %4 left")
									  .arg(bytes(double(got)), bytes(double(total)), bytes(rate),
										   PdFormat::duration(qint64(double(total - got) / rate)))
								: QStringLiteral("%1 / %2").arg(bytes(double(got)), bytes(double(total))));
	};
	bool failed = false;
	if (m_installing && !m_zipPath.isEmpty()) {
		QStringList dests{m_zipPath};
		if (!m_cudartPath.isEmpty())
			dests << m_cudartPath;
		sum(dests, m_llamaBar, m_llamaStatus, &failed);
		if (failed) {
			m_installing = false;
			updateButtons();
		}
	}
	if (!m_modelDests.isEmpty()) {
		sum(m_modelDests, m_modelBar, m_modelStatus, &failed);
		bool all = true;
		for (const auto& d : m_modelDests)
			all = all && QFileInfo::exists(d);
		if (all)
			m_modelStatus->setText(ok(tr("%1 is downloaded.").arg(m_modelName.toHtmlEscaped())));
	}
}

// ── first model ─────────────────────────────────────────────────────────────

void PdSetupDialog::enterModel() {
	updateModelIntro();
	if (!m_modelSearchStarted) {
		m_modelSearchStarted = true;
		m_modelStatus->setText(dimmed(tr("Finding models that fit this PC…")));
		m_hf->search({}, QStringLiteral("unsloth"), QStringLiteral("downloads"));
	}
}

void PdSetupDialog::updateModelIntro() {
	int local = 0;
	QStringList names;
	for (const auto& m : m_ctx->scan.models)
		if (m.kind == PdModelKind::Model) {
			++local;
			names << m.displayName;
		}
	const auto& s = m_ctx->hw->snapshot();
	QString intro = tr("These are popular recent models from <b>Unsloth</b> on Hugging Face, each with the largest "
					   "version that runs well with your %1 VRAM and %2 RAM. Bigger means smarter but slower.")
						.arg(bytes(double(s.vramTotal())), bytes(double(s.mem.totalPhys)));
	if (local > 0)
		intro += "<br>" + ok(tr("You already have %1 model(s): %2. Downloading another is optional.")
								 .arg(local)
								 .arg(names.mid(0, 3).join(", ").toHtmlEscaped()));
	if (m_ctx->scanning)
		intro += "<br>" + dimmed(tr("Looking for models already on this PC…"));
	m_modelIntro->setText(intro);
}

void PdSetupDialog::onModelSearch(const QList<PdHfRepo>& repos, const QString& error) {
	if (!error.isEmpty()) {
		m_modelStatus->setText(warn(tr("Could not reach Hugging Face: %1").arg(error.toHtmlEscaped())));
		m_modelSearchStarted = false;
		return;
	}
	// chat models only (no image generators); the most downloaded first
	for (const auto& r : repos) {
		const bool chat = r.pipeline.isEmpty() || r.pipeline == QLatin1String("text-generation") ||
						  r.pipeline == QLatin1String("image-text-to-text");
		if (!chat || m_repoList.size() >= kModelScanLimit)
			continue;
		m_repoList << r;
		m_scanQueue << r.id;
	}
	scanNextModel();
}

void PdSetupDialog::scanNextModel() {
	while (!m_scanQueue.isEmpty() && m_inFlight < 2) {
		++m_inFlight;
		m_hf->listFiles(m_scanQueue.takeFirst());
	}
	if (m_scanQueue.isEmpty() && m_inFlight == 0 && m_modelDests.isEmpty())
		m_modelStatus->setText(m_candidates.isEmpty()
								   ? warn(tr("No model in the top %1 runs well here; try the Hugging Face page.")
											  .arg(m_repoList.size()))
								   : dimmed(tr("Checked %1 models.").arg(m_scanned)));
}

void PdSetupDialog::onModelFiles(const QString& repo, const QList<PdHfFile>& files, const QString& error) {
	--m_inFlight;
	++m_scanned;
	if (error.isEmpty()) {
		for (const auto& r : m_repoList) {
			if (r.id != repo)
				continue;
			const auto groups = PdHfClient::groupFiles(files);
			PdFit::Fit fit;
			const int best = PdFit::bestGroup(m_ctx->hw->snapshot(), groups, PdFit::isMoe(r.id, r.tags), &fit);
			if (best >= 0 && fit.rank >= 90) {
				Candidate c{r, groups[best], fit, false, {}, {}};
				// optional extras: F16 projector (full quality, half of F32), Q8_0 MTP head
				auto rank = [](const QString& n, const QStringList& order) {
					for (int i = 0; i < order.size(); ++i)
						if (n.contains(order[i], Qt::CaseInsensitive))
							return i;
					return int(order.size());
				};
				for (const auto& g : groups) {
					if (g.kind == PdHfGroup::Kind::Projector &&
						(c.vision.files.isEmpty() || rank(g.name, {"-F16", "BF16", "Q8"}) <
														 rank(c.vision.name, {"-F16", "BF16", "Q8"})))
						c.vision = g;
					if (g.kind == PdHfGroup::Kind::Mtp &&
						(c.mtp.files.isEmpty() ||
						 rank(g.name, {"Q8_0", "Q6_K", "Q5_K", "Q4_K"}) < rank(c.mtp.name, {"Q8_0", "Q6_K", "Q5_K", "Q4_K"})))
						c.mtp = g;
				}
				m_candidates << c;
			}
		}
		showCandidates();
	}
	scanNextModel();
}

void PdSetupDialog::showCandidates() {
	// local files, to mark what is already here
	QSet<QString> local;
	for (const auto& m : m_ctx->scan.models)
		for (const auto& f : m.files)
			local.insert(QFileInfo(f).fileName().toLower());
	for (auto& c : m_candidates)
		c.local = !c.group.files.isEmpty() && local.contains(c.group.files.first().path.section('/', -1).toLower());

	// recent models first (the field moves fast), then the biggest that still runs well
	const QDateTime recent = QDateTime::currentDateTimeUtc().addDays(-365);
	auto list = m_candidates;
	std::stable_sort(list.begin(), list.end(), [&](const Candidate& a, const Candidate& b) {
		const bool ra = QDateTime::fromString(a.repo.createdAt, Qt::ISODateWithMs) > recent;
		const bool rb = QDateTime::fromString(b.repo.createdAt, Qt::ISODateWithMs) > recent;
		if (ra != rb)
			return ra;
		return a.group.totalBytes > b.group.totalBytes;
	});
	const QString keep = m_models->selectedItems().isEmpty()
							 ? QString()
							 : m_models->selectedItems().first()->data(0, Qt::UserRole).toString();
	const QSignalBlocker block(m_models);
	m_models->clear();
	for (int i = 0; i < list.size() && i < 8; ++i) {
		const auto& c = list[i];
		auto* it = new QTreeWidgetItem(m_models);
		it->setData(0, Qt::UserRole, c.repo.id);
		QString name = c.repo.id.section('/', -1);
		name.remove(QRegularExpression(QStringLiteral("-GGUF$"), QRegularExpression::CaseInsensitiveOption));
		it->setText(0, (i == 0 ? QStringLiteral("★ ") : QString()) + name + (c.local ? tr("  ✔ on this PC") : QString()));
		it->setToolTip(0, c.repo.id);
		it->setIcon(0, m_ctx->icons->icon(PdMakers::forRepo(c.repo.id)));
		it->setText(1, c.group.name);
		it->setText(2, bytes(double(c.group.totalBytes)));
		it->setText(3, c.fit.text);
		it->setForeground(3, c.fit.color);
		it->setText(4, c.repo.createdAt.left(10));
		if (i == 0) {
			QFont f = it->font(0);
			f.setBold(true);
			it->setFont(0, f);
		}
		if (c.repo.id == keep || (keep.isEmpty() && i == 0))
			it->setSelected(true);
	}
	m_download->setEnabled(!m_models->selectedItems().isEmpty() && m_modelDests.isEmpty());
	updateExtras();
}

const PdSetupDialog::Candidate* PdSetupDialog::selectedCandidate() const {
	const auto items = m_models->selectedItems();
	if (items.isEmpty())
		return nullptr;
	const QString id = items.first()->data(0, Qt::UserRole).toString();
	for (const auto& c : m_candidates)
		if (c.repo.id == id)
			return &c;
	return nullptr;
}

void PdSetupDialog::updateExtras() {
	const Candidate* c = selectedCandidate();
	const bool vision = c && !c->vision.files.isEmpty();
	const bool mtp = c && !c->mtp.files.isEmpty();
	m_wantVision->setVisible(vision);
	m_wantMtp->setVisible(mtp);
	if (vision)
		m_wantVision->setText(tr("Vision: also download the image projector (%1, %2) so the model can read images")
								  .arg(c->vision.name, bytes(double(c->vision.totalBytes))));
	if (mtp)
		m_wantMtp->setText(tr("Faster replies: also download the MTP head (%1, %2) for speculative decoding")
							   .arg(c->mtp.name, bytes(double(c->mtp.totalBytes))));
	m_wantVision->setEnabled(m_modelDests.isEmpty());
	m_wantMtp->setEnabled(m_modelDests.isEmpty());
}

void PdSetupDialog::downloadModel() {
	const auto items = m_models->selectedItems();
	if (items.isEmpty())
		return;
	const QString id = items.first()->data(0, Qt::UserRole).toString();
	const Candidate* c = nullptr;
	for (const auto& cand : m_candidates)
		if (cand.repo.id == id)
			c = &cand;
	if (!c)
		return;
	const QString root = modelsDir();
	if (root.isEmpty() || !QDir().mkpath(root)) {
		m_modelStatus->setText(warn(tr("Choose a models folder first (step 2).")));
		return;
	}
	const QStorageInfo vol(root);
	if (vol.isValid() && vol.bytesAvailable() < c->group.totalBytes + 2 * GiB) {
		m_modelStatus->setText(warn(tr("%1 needed but only %2 free on %3.")
										.arg(bytes(double(c->group.totalBytes)), bytes(double(vol.bytesAvailable())),
											 vol.rootPath())));
		return;
	}
	PdSettings::setDownloadDir(root);
	QStringList dirs = PdSettings::modelDirs();
	if (!dirs.isEmpty() && !dirs.contains(root, Qt::CaseInsensitive)) {
		dirs << root;
		PdSettings::setModelDirs(dirs);
	}
	m_modelName = c->repo.id.section('/', -1) + " " + c->group.name;
	// the answers become the defaults for Recommended settings
	if (!c->vision.files.isEmpty())
		PdSettings::setUseVision(m_wantVision->isChecked());
	if (!c->mtp.files.isEmpty())
		PdSettings::setUseMtpFile(m_wantMtp->isChecked());
	QList<PdHfFile> files = c->group.files;
	if (!c->vision.files.isEmpty() && m_wantVision->isChecked())
		files += c->vision.files;
	if (!c->mtp.files.isEmpty() && m_wantMtp->isChecked())
		files += c->mtp.files;
	for (const auto& f : files) {
		m_ctx->downloads->enqueue(c->repo.id, f.path, f.size, root);
		m_modelDests << PdDownloadManager::destinationFor(c->repo.id, f.path, root);
	}
	m_download->setEnabled(false);
	updateExtras();
	m_modelStatus->setText(dimmed(tr("Downloading %1 into %2. It keeps going if you finish setup; progress is "
									 "on the Hugging Face page.")
									  .arg(m_modelName.toHtmlEscaped(), QDir::toNativeSeparators(root).toHtmlEscaped())));
	updateProgress();
	updateButtons();
}

// ── done ────────────────────────────────────────────────────────────────────

void PdSetupDialog::refreshDone() {
	QStringList lines;
	const auto& l = m_ctx->llama;
	if (l.exists)
		lines << ok(tr("llama.cpp build %1 (%2)").arg(l.build).arg(l.variant.toHtmlEscaped()));
	else if (m_installing)
		lines << dimmed(tr("llama.cpp is still downloading; it installs itself when done."));
	else
		lines << warn(tr("llama.cpp is not installed. Choose its folder in Settings, or run this setup again."));
	lines << ok(tr("Models go to %1").arg(QDir::toNativeSeparators(modelsDir()).toHtmlEscaped()));
	if (!m_modelDests.isEmpty()) {
		bool all = true;
		for (const auto& d : m_modelDests)
			all = all && QFileInfo::exists(d);
		lines << (all ? ok(tr("%1 is ready").arg(m_modelName.toHtmlEscaped()))
					  : dimmed(tr("%1 is downloading (see the Hugging Face page)").arg(m_modelName.toHtmlEscaped())));
	} else {
		int local = 0;
		for (const auto& m : m_ctx->scan.models)
			local += m.kind == PdModelKind::Model;
		lines << (local > 0 ? ok(tr("%1 model(s) on this PC").arg(local))
							: warn(tr("No model yet; get one on the Hugging Face page.")));
	}
	if (const auto pf = m_ctx->hw->snapshot().pageFileAdvice(); pf.level != PdPageFileAdvice::Level::Ok)
		lines << warn(tr("Page file: set a fixed %1 GB on %2 and reboot before running big models (System page).")
						  .arg(pf.recommendedBytes / GiB)
						  .arg(pf.drive));
	m_summary->setText(lines.join("<br>"));
}
