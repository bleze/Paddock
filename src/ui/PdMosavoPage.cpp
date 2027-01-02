#include "ui/PdMosavoPage.h"

#include "core/PdDownloadManager.h"
#include "core/PdFormat.h"
#include "core/PdHardware.h"
#include "core/PdLlamaUpdater.h"
#include "core/PdNetwork.h"
#include "core/PdPlanner.h"
#include "core/PdSettings.h"
#include "ui/PdAppContext.h"
#include "ui/PdTheme.h"

#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QGuiApplication>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QStorageInfo>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent>

using PdFormat::bytes;

namespace {
constexpr qint64 MiB = 1024 * 1024;
constexpr qint64 GiB = 1024 * MiB;

QLabel* para(const QString& text) {
	auto* l = new QLabel(text);
	l->setWordWrap(true);
	l->setTextFormat(Qt::RichText);
	return l;
}
} // namespace

PdMosavoPage::PdMosavoPage(PdAppContext* ctx, QWidget* parent)
	: QWidget(parent), m_ctx(ctx), m_updater(new PdLlamaUpdater(this)), m_hf(new PdHfClient(this)) {
	auto* outer = new QVBoxLayout(this);
	outer->setContentsMargins(0, 0, 0, 0);
	auto* scroll = new QScrollArea(this);
	scroll->setWidgetResizable(true);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	scroll->setFrameShape(QFrame::NoFrame);
	outer->addWidget(scroll);
	auto* content = new QWidget;
	scroll->setWidget(content);
	auto* page = new QVBoxLayout(content);
	page->setContentsMargins(24, 20, 30, 24);
	page->setSpacing(14);
	page->addWidget(PdTheme::heading(tr("Photos in Mosavo")));
	m_intro = para({});
	page->addWidget(m_intro);

	QVBoxLayout* b = nullptr;
	page->addWidget(PdTheme::card(tr("Set up this PC"), content, &b));
	auto* grid = new QGridLayout;
	grid->setHorizontalSpacing(12);
	grid->setVerticalSpacing(10);
	grid->setColumnStretch(1, 1);
	for (int i = 0; i < StepCount; ++i) {
		m_marks[i] = new QLabel;
		m_marks[i]->setFixedWidth(20);
		m_marks[i]->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
		m_texts[i] = para({});
		grid->addWidget(m_marks[i], i, 0, Qt::AlignTop);
		grid->addWidget(m_texts[i], i, 1);
	}
	b->addLayout(grid);
	m_bar = new QProgressBar;
	m_bar->setRange(0, 1000);
	m_bar->hide();
	b->addWidget(m_bar);
	auto* row = new QHBoxLayout;
	m_go = new QPushButton(tr("Set it up"));
	m_go->setObjectName("primary");
	m_go->setMinimumWidth(160);
	row->addWidget(m_go);
	row->addStretch();
	b->addLayout(row);

	m_connect = PdTheme::card(tr("Connect Mosavo"), content, &b);
	page->addWidget(m_connect);
	b->addWidget(para(tr("Open Mosavo, then <b>Settings</b> → <b>Plus</b>. It finds this PC by itself. Click <b>Choose</b> "
						 "there, and <b>Allow</b> here.")));
	b->addWidget(PdTheme::dim(tr("Isn't it on the list, or is it another program? Then it needs these:")));
	auto* fields = new QGridLayout;
	fields->setHorizontalSpacing(12);
	fields->setColumnStretch(1, 1);
	auto add = [&](int at, const QString& name, QLineEdit*& edit) {
		edit = new QLineEdit;
		edit->setReadOnly(true);
		auto* copy = new QPushButton(tr("Copy"));
		fields->addWidget(new QLabel(name), at, 0);
		fields->addWidget(edit, at, 1);
		fields->addWidget(copy, at, 2);
		connect(copy, &QPushButton::clicked, this, [edit, copy] {
			QGuiApplication::clipboard()->setText(edit->text());
			copy->setText(tr("Copied"));
			QTimer::singleShot(1500, copy, [copy] { copy->setText(tr("Copy")); });
		});
	};
	add(0, tr("Address"), m_address);
	add(1, tr("Key"), m_key);
	b->addLayout(fields);
	b->addWidget(PdTheme::dim(tr("The key lets in whoever has it, so keep it to yourself. While this PC is off, Mosavo waits and goes on "
								 "when it is back.")));
	page->addStretch();

	connect(m_go, &QPushButton::clicked, this, &PdMosavoPage::start);
	connect(m_updater, &PdLlamaUpdater::updatesChecked, this, &PdMosavoPage::onReleases);
	connect(m_updater, &PdLlamaUpdater::installFinished, this, [this](const QString& dir, const QString& err) {
		m_installing = false;
		if (!err.isEmpty()) {
			fail(Engine, err);
			return;
		}
		QFile::remove(m_zip);
		if (!m_cudart.isEmpty())
			QFile::remove(m_cudart);
		PdSettings::setLlamaDir(dir);
		m_ctx->hw->refreshStatic(PdSettings::llamaServerExe());
		m_ctx->refreshLlama(); // llamaChanged goes on
	});
	connect(m_hf, &PdHfClient::filesDone, this, &PdMosavoPage::onFiles);
	connect(ctx->downloads, &PdDownloadManager::itemProgress, this, &PdMosavoPage::updateProgress);
	connect(ctx->downloads, &PdDownloadManager::itemsChanged, this, &PdMosavoPage::updateProgress);
	connect(ctx->downloads, &PdDownloadManager::fileCompleted, this, [this](const QString& dest) {
		if (dest == m_zip || dest == m_cudart)
			tryInstall();
		if (m_modelFiles.contains(dest) &&
			std::all_of(m_modelFiles.cbegin(), m_modelFiles.cend(), [](const QString& f) { return QFileInfo::exists(f); })) {
			m_waitsForScan = true;
			m_ctx->rescanModels();
		}
	});
	connect(ctx, &PdAppContext::llamaChanged, this, [this] {
		refresh();
		if (m_running && engineOk() && !m_installing && m_modelFiles.isEmpty())
			next();
	});
	connect(ctx, &PdAppContext::modelsChanged, this, [this] {
		refresh();
		if (!m_running || !m_waitsForScan || m_ctx->scanning)
			return;
		m_waitsForScan = false;
		m_modelFiles.clear();
		if (localModel())
			next();
		else
			fail(Model, tr("The model was downloaded, but can't be read."));
	});
	connect(ctx, &PdAppContext::activeConfigChanged, this, &PdMosavoPage::refresh);
	connect(ctx->hw, &PdHardwareMonitor::staticInfoReady, this, &PdMosavoPage::refresh);

	// what else the choice of a build takes, and whether the network is open already
	auto* watcher = new QFutureWatcher<QPair<QStringList, QString>>(this);
	connect(watcher, &QFutureWatcher<QPair<QStringList, QString>>::finished, this, [this, watcher] {
		m_adapters = watcher->result().first;
		m_driverCuda = watcher->result().second;
		m_probed = true;
		watcher->deleteLater();
		refresh();
	});
	const int port = PdSettings::serverDefaults().port;
	watcher->setFuture(QtConcurrent::run([this, port] {
		m_firewall = PdNetwork::firewallIsOpen(port);
		return qMakePair(PdHardware::queryDisplayAdapters(), PdLlamaUpdater::driverCudaVersion());
	}));
	refresh();
}

// ── what there is ───────────────────────────────────────────────────────────

bool PdMosavoPage::engineOk() const {
	const auto& l = m_ctx->llama;
	return l.exists && l.cudaOk() && !l.driverTooOld();
}

PdMosavoPage::Choice PdMosavoPage::choice() const {
	qint64 vram = 0; // of one card: two small ones don't make a large one quick
	for (const auto& g : m_ctx->hw->snapshot().gpus)
		vram = std::max(vram, g.vramTotal);
	// cards report a little less than what is on the box
	if (vram >= qint64(9.5 * double(GiB)))
		return {QStringLiteral("Qwen3.5 9B"), QStringLiteral("unsloth/Qwen3.5-9B-GGUF"), QStringLiteral("Qwen3.5-9B-Q4_K_M.gguf"), 6600 * 1000 * 1000LL};
	return {QStringLiteral("Qwen3.5 4B"), QStringLiteral("unsloth/Qwen3.5-4B-GGUF"), QStringLiteral("Qwen3.5-4B-Q4_K_M.gguf"), 3410 * 1000 * 1000LL};
}

const PdLocalModel* PdMosavoPage::localModel() const {
	// any version of it will do, as someone may have got a better one already
	const QString want = choice().repo.section('/', -1).remove(QStringLiteral("GGUF"));
	for (const auto& m : m_ctx->scan.models)
		if (m.kind == PdModelKind::Model && !m.projectorFiles.isEmpty() && QFileInfo(m.id).fileName().startsWith(want, Qt::CaseInsensitive))
			return &m;
	return nullptr;
}

bool PdMosavoPage::modelInUse() const {
	const PdLocalModel* m = localModel();
	return m && PdSettings::hasLaunchConfig(m->id) && !PdSettings::launchConfig(m->id).mmprojPath.isEmpty();
}

bool PdMosavoPage::networkOk() const {
	const PdLaunchConfig d = PdSettings::serverDefaults();
	return m_firewall && d.host == PdNetwork::everywhere() && !d.apiKey.isEmpty() && PdSettings::loadOnDemand();
}

void PdMosavoPage::setMark(Step step, Mark mark, const QString& text) {
	const QColor c = mark == Mark::Ok ? PdTheme::kOk : mark == Mark::Problem ? PdTheme::kWarn : mark == Mark::Busy ? PdTheme::kAccent : PdTheme::kDim;
	const QString sign = mark == Mark::Ok ? QStringLiteral("✔") : mark == Mark::Problem ? QStringLiteral("⚠") : mark == Mark::Busy ? QStringLiteral("…") : QStringLiteral("○");
	m_marks[step]->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(PdTheme::colorHex(c), sign));
	m_texts[step]->setText(text);
}

void PdMosavoPage::refresh() {
	const auto& s = m_ctx->hw->snapshot();
	const Choice c = choice();
	m_intro->setText(tr("Mosavo is a home for your photos. With a model on this PC it can describe them, so you can search for what's on "
						"them. One button sets it up, and the photos stay at home."));
	if (m_running)
		return;
	setMark(Engine, engineOk() ? Mark::Ok : Mark::Todo, engineOk() ? tr("The engine is installed") : tr("Get the engine (llama.cpp)"));
	if (modelInUse())
		setMark(Model, Mark::Ok, tr("%1 is ready. It can see pictures and fits this PC").arg(c.name));
	else if (localModel())
		setMark(Model, Mark::Todo, tr("Use %1, which is on this PC already").arg(c.name));
	else
		setMark(Model, Mark::Todo, !s.staticReady ? tr("Get a model that fits this PC")
												  : tr("Get %1, which can see pictures and fits this PC: %2").arg(c.name, bytes(double(c.bytes))));
	qint64 vram = 0;
	for (const auto& g : s.gpus)
		vram = std::max(vram, g.vramTotal);
	if (s.staticReady && vram < 4 * GiB) // measured: 17 seconds a photo on eight cores
		m_texts[Model]->setText(m_texts[Model]->text() + tr(". Without a larger graphics card it's slow: a few photos a minute"));
	const QString home = PdNetwork::homeAddress();
	if (networkOk())
		setMark(Network, Mark::Ok, tr("Your home network can use it, with a key"));
	else
		setMark(Network, Mark::Todo, tr("Let your home network use it, with a key. Windows asks you for that once"));
	setMark(Startup, PdSettings::startWithWindows() ? Mark::Ok : Mark::Todo,
			PdSettings::startWithWindows() ? tr("Starts with Windows, out of the way by the clock") : tr("Start with Windows, out of the way by the clock"));
	const bool all = engineOk() && modelInUse() && networkOk() && PdSettings::startWithWindows();
	m_go->setVisible(!all);
	m_go->setEnabled(s.staticReady && m_probed && !m_ctx->scanning);
	m_connect->setVisible(modelInUse() && networkOk());
	const PdLaunchConfig d = PdSettings::serverDefaults();
	m_key->setText(d.apiKey);
	m_key->setCursorPosition(0);
	m_address->setText(QStringLiteral("http://%1:%2").arg(home.isEmpty() ? QStringLiteral("localhost") : home).arg(d.port));
}

// ── doing it ────────────────────────────────────────────────────────────────

void PdMosavoPage::start() {
	m_running = true;
	m_go->setEnabled(false);
	m_ctx->ensureDefaults();
	next();
}

void PdMosavoPage::fail(Step step, const QString& why) {
	m_running = false;
	m_installing = false;
	m_waitsForScan = false;
	m_modelFiles.clear();
	m_bar->hide();
	refresh();
	setMark(step, Mark::Problem, why.toHtmlEscaped());
	m_go->setText(tr("Try again"));
}

void PdMosavoPage::next() {
	m_bar->hide();
	if (!engineOk())
		return getEngine();
	setMark(Engine, Mark::Ok, tr("The engine is installed"));
	const PdLocalModel* m = localModel();
	if (!m)
		return getModel();
	useModel(*m);
	setMark(Model, Mark::Ok, tr("%1 is ready. It can see pictures and fits this PC").arg(choice().name));
	if (!PdSettings::startWithWindows())
		PdSettings::setStartWithWindows(true);
	setMark(Startup, Mark::Ok, tr("Starts with Windows, out of the way by the clock"));
	openNetwork();
}

void PdMosavoPage::getEngine() {
	setMark(Engine, Mark::Busy, tr("Getting the engine…"));
	m_variant = QStringLiteral("cpu"); // in every release, so it tells which others there are
	PdLlamaInstall probe;
	probe.variant = m_variant;
	m_updater->checkForUpdates(probe);
}

void PdMosavoPage::onReleases(const QString& error) {
	if (!m_running || m_installing)
		return;
	if (!error.isEmpty())
		return fail(Engine, tr("Could not reach GitHub: %1").arg(error));
	const QString wanted = PdLlamaUpdater::recommendVariant(m_updater->variants(), m_driverCuda, m_adapters);
	if (wanted != m_variant) {
		m_variant = wanted;
		PdLlamaInstall probe;
		probe.variant = wanted;
		m_updater->checkForUpdates(probe);
		return;
	}
	if (m_updater->newer().isEmpty())
		return fail(Engine, tr("There's no engine for this PC right now."));
	const PdLlamaRelease r = m_updater->newer().first();
	const QString root = PdSettings::defaultLlamaRoot();
	if (!QDir().mkpath(root))
		return fail(Engine, tr("Cannot create %1").arg(QDir::toNativeSeparators(root)));
	const QStorageInfo vol(root);
	if (vol.isValid() && vol.bytesAvailable() < (r.zipSize + r.cudartSize) * 3)
		return fail(Engine, tr("Not enough free space on %1.").arg(vol.rootPath()));
	m_zip = QDir(root).filePath(r.zipName);
	m_cudart = m_variant.startsWith(QLatin1String("cuda-")) && !r.cudartUrl.isEmpty() ? QDir(root).filePath(r.cudartName) : QString();
	m_installing = true;
	m_ctx->downloads->enqueueUrl(r.zipUrl, "llama.cpp/" + r.zipName, m_zip, r.zipSize);
	if (!m_cudart.isEmpty())
		m_ctx->downloads->enqueueUrl(r.cudartUrl, "llama.cpp/" + r.cudartName, m_cudart, r.cudartSize);
	tryInstall(); // they may be there already
}

void PdMosavoPage::tryInstall() {
	if (!m_running || !m_installing || !QFileInfo::exists(m_zip) || (!m_cudart.isEmpty() && !QFileInfo::exists(m_cudart)))
		return;
	m_bar->hide();
	setMark(Engine, Mark::Busy, tr("Unpacking the engine…"));
	m_updater->install(m_zip, m_cudart, PdLlamaInstall{}, PdSettings::defaultLlamaRoot());
}

void PdMosavoPage::getModel() {
	setMark(Model, Mark::Busy, tr("Getting %1…").arg(choice().name));
	m_hf->listFiles(choice().repo);
}

void PdMosavoPage::onFiles(const QString&, const QList<PdHfFile>& files, const QString& error) {
	if (!m_running)
		return;
	if (!error.isEmpty())
		return fail(Model, tr("Could not reach Hugging Face: %1").arg(error));
	const Choice c = choice();
	QList<PdHfFile> want;
	for (const auto& f : files)
		if (f.path == c.file || f.path == QLatin1String("mmproj-F16.gguf"))
			want << f;
	if (want.size() != 2)
		return fail(Model, tr("The model isn't on Hugging Face any more. Choose one yourself on the Hugging Face page."));
	const QString root = PdSettings::downloadDir();
	if (root.isEmpty() || !QDir().mkpath(root))
		return fail(Model, tr("Choose a folder for models in Settings first."));
	const QStorageInfo vol(root);
	if (vol.isValid() && vol.bytesAvailable() < want[0].size + want[1].size + 2 * GiB)
		return fail(Model, tr("It takes %1, and %2 has only %3 left.")
							   .arg(bytes(double(want[0].size + want[1].size)), vol.rootPath(), bytes(double(vol.bytesAvailable()))));
	m_modelFiles.clear();
	for (const auto& f : want)
		m_modelFiles << PdDownloadManager::destinationFor(c.repo, f.path, root);
	bool any = false;
	for (const auto& f : want)
		any = m_ctx->downloads->enqueue(c.repo, f.path, f.size, root) || any;
	if (!any) { // both were there, in a folder that wasn't looked through yet
		m_waitsForScan = true;
		m_ctx->rescanModels();
	}
}

void PdMosavoPage::useModel(const PdLocalModel& m) {
	PdSettings::setUseVision(true);
	PdLaunchConfig d = PdSettings::serverDefaults();
	d.host = PdNetwork::everywhere();
	if (d.apiKey.isEmpty())
		d.apiKey = PdNetwork::newKey();
	// settings someone chose for it themselves stay, as long as it can see
	PdLaunchConfig c = PdSettings::hasLaunchConfig(m.id) ? PdSettings::launchConfig(m.id) : PdLaunchConfig{};
	if (c.mmprojPath.isEmpty()) {
		c = PdPlanner::recommend(m, m_ctx->planningSnapshot(), d, nullptr, PdProfile::Balanced);
		c.profile = PdPlanner::profileToString(PdProfile::Balanced);
	}
	c.modelPath = m.id;
	c.host = d.host;
	c.apiKey = d.apiKey;
	if (c.alias.isEmpty())
		c.alias = PdAppContext::defaultAlias(m);
	PdSettings::setLaunchConfig(m.id, c);
	PdSettings::setLastModel(m.id);
	PdSettings::setLoadOnDemand(true);
	PdSettings::setSwitchModels(true);
	PdSettings::setKeepInTray(true);
	emit m_ctx->configureModel(m.id); // the Configure page shows it, and with that it's what is used
	emit m_ctx->showPage(QStringLiteral("mosavo"));
	m_ctx->applyBackgroundSettings();
	// one that runs still listens as before
	if (m_ctx->server->isActive() && (m_ctx->runningConfig.host != c.host || m_ctx->runningConfig.apiKey != c.apiKey))
		m_ctx->server->stop();
}

void PdMosavoPage::openNetwork() {
	setMark(Network, Mark::Busy, tr("Windows asks whether Paddock may open its firewall…"));
	const int port = PdSettings::serverDefaults().port;
	auto* watcher = new QFutureWatcher<QString>(this);
	connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher] {
		const QString error = watcher->result();
		watcher->deleteLater();
		if (!error.isEmpty())
			return fail(Network, error);
		m_firewall = true;
		m_running = false;
		m_go->setText(tr("Set it up"));
		refresh();
	});
	watcher->setFuture(QtConcurrent::run([port] {
		QString error;
		if (!PdNetwork::firewallIsOpen(port))
			PdNetwork::openFirewall(port, &error);
		return error;
	}));
}

void PdMosavoPage::updateProgress() {
	if (!m_running)
		return;
	QStringList dests = m_installing ? QStringList{m_zip, m_cudart} : m_modelFiles;
	const Step step = m_installing ? Engine : Model;
	qint64 got = 0, total = 0;
	double rate = 0;
	for (const auto& it : m_ctx->downloads->items()) {
		if (it.dest.isEmpty() || !dests.contains(it.dest))
			continue;
		if (it.state == PdDownloadItem::State::Failed || it.state == PdDownloadItem::State::Cancelled)
			return fail(step, tr("The download stopped: %1").arg(it.error.isEmpty() ? tr("cancelled") : it.error));
		got += it.state == PdDownloadItem::State::Done ? it.total : it.received;
		total += it.total;
		rate += it.bytesPerSec;
	}
	if (total <= 0)
		return;
	m_bar->show();
	m_bar->setValue(int(1000.0 * double(got) / double(total)));
	m_bar->setFormat(rate > 0 ? QStringLiteral("%1 / %2 · %3").arg(bytes(double(got)), bytes(double(total)), tr("%1 left").arg(PdFormat::duration(qint64(double(total - got) / rate))))
							  : QStringLiteral("%1 / %2").arg(bytes(double(got)), bytes(double(total))));
}
