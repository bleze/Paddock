#include "ui/PdSettingsPage.h"

#include "core/PdFormat.h"
#include "core/PdSettings.h"
#include "core/PdVersion.h"
#include "ui/PdAppContext.h"
#include "ui/PdTheme.h"

#include <QCheckBox>
#include <QDir>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSpinBox>
#include <QTreeWidget>
#include <QVBoxLayout>

using PdFormat::bytes;

PdSettingsPage::PdSettingsPage(PdAppContext* ctx, QWidget* parent) : QWidget(parent), m_ctx(ctx) {
	auto* outer = new QVBoxLayout(this);
	outer->setContentsMargins(0, 0, 0, 0);
	auto* scroll = new QScrollArea;
	scroll->setWidgetResizable(true);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	scroll->setFrameShape(QFrame::NoFrame);
	outer->addWidget(scroll);
	auto* content = new QWidget;
	scroll->setWidget(content);
	auto* page = new QVBoxLayout(content);
	page->setContentsMargins(24, 20, 30, 24);
	page->setSpacing(14);
	auto* titleRow = new QHBoxLayout;
	titleRow->addWidget(PdTheme::heading(tr("Settings")));
	titleRow->addStretch();
	auto* rerun = new QPushButton(tr("Run setup again…"));
	rerun->setToolTip(tr("Hardware check, folders, llama.cpp install and a first model"));
	titleRow->addWidget(rerun);
	page->addLayout(titleRow);
	connect(rerun, &QPushButton::clicked, this, [this] { emit m_ctx->showPage(QStringLiteral("setup")); });

	// ── llama.cpp ────────────────────────────────────────────────────────────
	QVBoxLayout* b = nullptr;
	page->addWidget(PdTheme::card(tr("Name and description"), content, &b));
	auto* idForm = new QFormLayout;
	auto* nameEdit = new QLineEdit(PdSettings::serverName());
	nameEdit->setPlaceholderText(QSysInfo::machineHostName());
	nameEdit->setMaxLength(60);
	idForm->addRow(tr("Name"), nameEdit);
	auto* descEdit = new QLineEdit(PdSettings::serverDescription());
	descEdit->setPlaceholderText(tr("optional, e.g. The PC in the office, off at night"));
	descEdit->setMaxLength(200);
	idForm->addRow(tr("Description"), descEdit);
	b->addLayout(idForm);
	auto* nameHint = PdTheme::dim(tr("How other programs, such as Curato, can show the Paddock on this PC. Without a name they "
									 "get the PC's own. Anyone who can reach the server can read both, without the API key."));
	nameHint->setWordWrap(true);
	b->addWidget(nameHint);
	auto saveNames = [this, nameEdit, descEdit] {
		nameEdit->setText(nameEdit->text().simplified());
		descEdit->setText(descEdit->text().simplified());
		PdSettings::setServerName(nameEdit->text());
		PdSettings::setServerDescription(descEdit->text());
		m_ctx->gateway->setName(PdSettings::serverNameOrDefault(), PdSettings::serverDescription());
	};
	connect(nameEdit, &QLineEdit::editingFinished, this, saveNames);
	connect(descEdit, &QLineEdit::editingFinished, this, saveNames);

	page->addWidget(PdTheme::card(tr("llama.cpp"), content, &b));
	auto* dirRow = new QHBoxLayout;
	m_llamaDir = new QLineEdit(QDir::toNativeSeparators(PdSettings::llamaDir()));
	auto* browse = new QPushButton(tr("Browse…"));
	auto* detect = new QPushButton(tr("Auto-detect"));
	dirRow->addWidget(new QLabel(tr("Folder with llama-server.exe")));
	dirRow->addWidget(m_llamaDir, 1);
	dirRow->addWidget(browse);
	dirRow->addWidget(detect);
	b->addLayout(dirRow);
	m_llamaInfo = new QLabel;
	m_llamaInfo->setTextFormat(Qt::RichText);
	m_llamaInfo->setWordWrap(true);
	b->addWidget(m_llamaInfo);

	auto* upHead = new QHBoxLayout;
	upHead->addWidget(new QLabel(tr("<b>Updates</b>")));
	m_updateStatus = PdTheme::dim({});
	upHead->addWidget(m_updateStatus, 1);
	auto* check = new QPushButton(tr("Check now"));
	upHead->addWidget(check);
	b->addLayout(upHead);
	m_releases = new QTreeWidget;
	m_releases->setHeaderLabels({tr("Build"), tr("Published"), tr("Change")});
	m_releases->setRootIsDecorated(false);
	PdTheme::autoColumns(m_releases); // Change
	m_releases->setMinimumHeight(160);
	b->addWidget(m_releases);
	auto* instRow = new QHBoxLayout;
	m_withCudart = new QCheckBox(tr("Also download the CUDA runtime DLLs"));
	m_withCudart->setToolTip(tr("Only needed when the current install lacks them or the CUDA version changes. "
								"Otherwise they are copied from the current folder."));
	m_install = new QPushButton(tr("Download && install latest"));
	m_install->setObjectName("primary");
	m_install->setEnabled(false);
	auto* onStart = new QCheckBox(tr("Check on start"));
	onStart->setChecked(PdSettings::checkUpdatesOnStart());
	instRow->addWidget(m_withCudart);
	instRow->addWidget(onStart);
	instRow->addStretch();
	instRow->addWidget(m_install);
	b->addLayout(instRow);
	b->addWidget(PdTheme::dim(tr("New builds are unpacked next to the current one; the old folder is kept so you "
								 "can switch back.")));

	// ── Paddock ──────────────────────────────────────────────────────────────
	page->addWidget(PdTheme::card(tr("Paddock"), content, &b));
	auto* appRow = new QHBoxLayout;
	appRow->addWidget(new QLabel(tr("<b>Version %1</b>").arg(QStringLiteral(PD_VERSION_STRING))));
	auto* appStatus = PdTheme::dim({});
	appRow->addWidget(appStatus, 1);
	auto* appCheck = new QPushButton(tr("Check now"));
	appRow->addWidget(appCheck);
	b->addLayout(appRow);
	auto* appOnStart = new QCheckBox(tr("Look for a new version of Paddock when it starts"));
	appOnStart->setChecked(PdSettings::checkAppUpdatesOnStart());
	appOnStart->setToolTip(tr("Asks GitHub for the latest release. A version you chose to skip is not offered "
							  "again; Check now always shows it."));
	b->addWidget(appOnStart);
	connect(appOnStart, &QCheckBox::toggled, this, [](bool on) { PdSettings::setCheckAppUpdatesOnStart(on); });
	connect(appCheck, &QPushButton::clicked, this, [this] { m_ctx->appUpdater->check(false); });
	auto* up = m_ctx->appUpdater;
	connect(up, &PdAppUpdater::checkingChanged, this, [=](bool checking) {
		appCheck->setEnabled(!checking);
		if (checking)
			appStatus->setText(tr("Checking GitHub…"));
	});
	connect(up, &PdAppUpdater::upToDate, this, [=] { appStatus->setText(tr("This is the latest version.")); });
	connect(up, &PdAppUpdater::checkFailed, this,
			[=](const QString& error) { appStatus->setText(tr("Couldn't check for updates: %1").arg(error)); });
	connect(up, &PdAppUpdater::updateAvailable, this,
			[=](const QString& version) { appStatus->setText(tr("Paddock %1 is available.").arg(version)); });

	// ── models ───────────────────────────────────────────────────────────────
	page->addWidget(PdTheme::card(tr("Models"), content, &b));
	auto* f = new QFormLayout;
	f->setLabelAlignment(Qt::AlignRight);
	m_modelDirs = new QListWidget;
	m_modelDirs->setMaximumHeight(110);
	for (const auto& d : m_ctx->effectiveModelDirs())
		m_modelDirs->addItem(QDir::toNativeSeparators(d));
	auto* mdButtons = new QVBoxLayout;
	auto* addDir = new QPushButton(tr("Add…"));
	auto* rmDir = new QPushButton(tr("Remove"));
	mdButtons->addWidget(addDir);
	mdButtons->addWidget(rmDir);
	mdButtons->addStretch();
	auto* mdRow = new QHBoxLayout;
	mdRow->addWidget(m_modelDirs, 1);
	mdRow->addLayout(mdButtons);
	f->addRow(tr("Model folders"), mdRow);
	auto* ddRow = new QHBoxLayout;
	m_downloadDir = new QLineEdit(QDir::toNativeSeparators(PdSettings::downloadDir()));
	auto* ddBrowse = new QPushButton(tr("Browse…"));
	ddRow->addWidget(m_downloadDir, 1);
	ddRow->addWidget(ddBrowse);
	f->addRow(tr("Download folder"), ddRow);
	m_hfToken = new QLineEdit(PdSettings::hfToken());
	m_hfToken->setEchoMode(QLineEdit::Password);
	m_hfToken->setPlaceholderText(tr("optional: only for gated or private repositories"));
	f->addRow(tr("Hugging Face token"), m_hfToken);
	auto* useVision = new QCheckBox(tr("Turn on vision when a model's projector (mmproj) is on this PC"));
	useVision->setToolTip(tr("Lets models read images. Costs about 1 GB of VRAM, which then holds fewer experts."));
	useVision->setChecked(PdSettings::useVision());
	auto* useMtp = new QCheckBox(tr("Use a separate MTP head file (mtp-*.gguf) when one is on this PC"));
	useMtp->setToolTip(tr("Speculative decoding with the head file instead of the one built into the model. Unsloth "
						  "updates these files separately, so they are often newer and faster."));
	useMtp->setChecked(PdSettings::useMtpFile());
	f->addRow(tr("Recommended settings"), useVision);
	f->addRow({}, useMtp);
	connect(useVision, &QCheckBox::toggled, this, [](bool on) { PdSettings::setUseVision(on); });
	connect(useMtp, &QCheckBox::toggled, this, [](bool on) { PdSettings::setUseMtpFile(on); });
	b->addLayout(f);

	// ── in the background ────────────────────────────────────────────────────
	page->addWidget(PdTheme::card(tr("In the background"), content, &b));
	auto* tray = new QCheckBox(tr("Keep Paddock in the notification area when the window is closed"));
	tray->setChecked(PdSettings::keepInTray());
	tray->setToolTip(tr("The server keeps running. Quit from the tray icon's menu."));
	auto* withWindows = new QCheckBox(tr("Start Paddock in the notification area when I sign in to Windows"));
	withWindows->setChecked(PdSettings::startWithWindows());
	auto* onLaunch = new QCheckBox(tr("Start the last model when Paddock starts"));
	onLaunch->setChecked(PdSettings::startServerOnLaunch());
	auto* onDemand = new QCheckBox(tr("Load the model when a request comes in"));
	onDemand->setChecked(PdSettings::loadOnDemand());
	onDemand->setToolTip(tr("Paddock answers on the server port itself and runs llama-server behind it on a private "
							"port. A request loads the model when nothing is loaded, so Paddock can sit in the tray "
							"without using the GPU until a program needs it."));
	auto* idleRow = new QHBoxLayout;
	auto* idleOn = new QCheckBox(tr("Unload the model after"));
	auto* idleMin = new QSpinBox;
	idleMin->setRange(1, 24 * 60);
	idleMin->setSuffix(tr(" min without requests"));
	const int idle = PdSettings::idleUnloadMinutes();
	idleOn->setChecked(idle > 0);
	idleMin->setValue(idle > 0 ? idle : 30);
	idleRow->addWidget(idleOn);
	idleRow->addWidget(idleMin);
	idleRow->addStretch();
	auto* switching = new QCheckBox(tr("Switch models when a request names another model on this PC"));
	switching->setChecked(PdSettings::switchModels());
	switching->setToolTip(tr("A request for another model's alias, name or file name stops the running model once "
							 "its requests are done and loads the other one with its own settings. "
							 "/v1/models lists every model."));
	auto* router = new QCheckBox(tr("Run models through llama.cpp's router"));
	router->setChecked(PdSettings::useRouter());
	router->setToolTip(tr("llama-server without a model starts a llama-server for each model it is asked for. "
						  "Paddock still checks each model before it loads and picks its settings; the router "
						  "lets several models stay loaded."));
	auto* maxRow = new QHBoxLayout;
	auto* maxLabel = new QLabel(tr("Keep up to"));
	auto* maxModels = new QSpinBox;
	maxModels->setRange(1, 8);
	maxModels->setValue(PdSettings::maxModels());
	maxModels->setSuffix(tr(" model(s) loaded at once"));
	maxModels->setToolTip(tr("A request for one more model unloads the one used longest ago. Each model needs its "
							 "own VRAM and RAM: Paddock checks that the new one fits next to the others."));
	maxRow->addWidget(maxLabel);
	maxRow->addWidget(maxModels);
	maxRow->addStretch();
	auto* sleepRow = new QHBoxLayout;
	auto* sleepOn = new QCheckBox(tr("Let the model sleep after"));
	auto* sleepMin = new QSpinBox;
	sleepMin->setRange(1, 24 * 60);
	sleepMin->setSuffix(tr(" min without requests"));
	const int sleep = PdSettings::sleepMinutes();
	sleepOn->setChecked(sleep > 0);
	sleepMin->setValue(sleep > 0 ? sleep : 5);
	sleepOn->setToolTip(tr("llama-server frees the model's VRAM and RAM but keeps running, so the next request "
						   "wakes it in seconds. Unloading frees everything but takes a full start. Applies "
						   "from the next time a model loads."));
	sleepMin->setToolTip(sleepOn->toolTip());
	sleepRow->addWidget(sleepOn);
	sleepRow->addWidget(sleepMin);
	sleepRow->addStretch();
	auto* yieldOn = new QCheckBox(tr("Stay off the GPU while a game or another program uses it"));
	yieldOn->setChecked(PdSettings::yieldGpu());
	yieldOn->setToolTip(tr("While another program keeps the GPU busy, requests load no model and get a \"try again later\" "
						   "answer. A loaded model finishes its replies and is unloaded. Paddock is ready again when "
						   "the program ends, or two minutes after it stops using the GPU. Playing a video doesn't "
						   "count. A model you start yourself in Paddock keeps running."));
	auto* yieldRow = new QHBoxLayout;
	auto* yieldLabel = new QLabel(tr("Except for"));
	auto* yieldSkip = new QLineEdit(PdSettings::yieldIgnored().join(QStringLiteral(", ")));
	yieldSkip->setPlaceholderText(tr("programs that may share the GPU, e.g. obs64, wallpaper64"));
	yieldSkip->setMaximumWidth(420);
	yieldRow->setContentsMargins(24, 0, 0, 0);
	yieldRow->addWidget(yieldLabel);
	yieldRow->addWidget(yieldSkip, 1);
	yieldRow->addStretch();
	auto* gwState = PdTheme::dim(QString());
	gwState->setTextFormat(Qt::RichText);
	b->addWidget(tray);
	b->addWidget(withWindows);
	b->addWidget(onLaunch);
	b->addWidget(onDemand);
	auto* sub = new QVBoxLayout;
	sub->setContentsMargins(24, 0, 0, 0);
	sub->addLayout(idleRow);
	sub->addLayout(sleepRow);
	sub->addWidget(switching);
	sub->addWidget(router);
	auto* routerSub = new QVBoxLayout;
	routerSub->setContentsMargins(24, 0, 0, 0);
	routerSub->addLayout(maxRow);
	sub->addLayout(routerSub);
	sub->addWidget(yieldOn);
	sub->addLayout(yieldRow);
	b->addLayout(sub);
	b->addWidget(gwState);
	auto refreshGateway = [=, this] {
		idleOn->setEnabled(onDemand->isChecked());
		idleMin->setEnabled(onDemand->isChecked() && idleOn->isChecked());
		switching->setEnabled(onDemand->isChecked());
		yieldOn->setEnabled(onDemand->isChecked());
		yieldLabel->setEnabled(onDemand->isChecked() && yieldOn->isChecked());
		yieldSkip->setEnabled(yieldLabel->isEnabled());
		const bool hasRouter = m_ctx->llama.hasRouter, hasSleep = m_ctx->llama.hasSleep;
		router->setEnabled(onDemand->isChecked() && hasRouter);
		maxLabel->setEnabled(router->isEnabled() && router->isChecked());
		maxModels->setEnabled(maxLabel->isEnabled());
		sleepOn->setEnabled(onDemand->isChecked() && hasSleep);
		sleepMin->setEnabled(sleepOn->isEnabled() && sleepOn->isChecked());
		if (m_ctx->llama.exists && !hasRouter)
			router->setToolTip(tr("This llama.cpp build has no router. Update llama.cpp to use it."));
		QString text;
		if (!m_ctx->gatewayError().isEmpty())
			text = QStringLiteral("<span style='color:%1'>%2</span>")
					   .arg(PdTheme::colorHex(PdTheme::kError),
							tr("Paddock can't listen on the server port: %1 Requests go straight to llama-server.")
								.arg(m_ctx->gatewayError())
								.toHtmlEscaped());
		else if (m_ctx->gateway->isListening())
			text = tr("Paddock answers on %1; llama-server runs behind it.")
					   .arg(QStringLiteral("http://%1:%2")
								.arg(m_ctx->gateway->host() == QLatin1String("0.0.0.0") ? QStringLiteral("127.0.0.1")
																						 : m_ctx->gateway->host())
								.arg(m_ctx->gateway->port()));
		if (m_ctx->server->isRouted() && m_ctx->server->isActive())
			text += (text.isEmpty() ? QString() : QStringLiteral("<br>")) +
					tr("llama.cpp's router runs the models: %1.").arg(m_ctx->statusText().toHtmlEscaped());
		if (onDemand->isChecked() != m_ctx->gateway->isListening() && m_ctx->server->isActive())
			text += (text.isEmpty() ? QString() : QStringLiteral("<br>")) +
					tr("The change takes effect when the server stops.");
		gwState->setText(text);
		gwState->setVisible(!text.isEmpty());
	};
	connect(tray, &QCheckBox::toggled, this, [](bool on) { PdSettings::setKeepInTray(on); });
	connect(withWindows, &QCheckBox::toggled, this, [this, withWindows](bool on) {
		if (!PdSettings::setStartWithWindows(on)) {
			QMessageBox::warning(this, tr("Start with Windows"), tr("Windows did not accept the change."));
			const QSignalBlocker block(withWindows);
			withWindows->setChecked(PdSettings::startWithWindows());
		}
	});
	connect(onLaunch, &QCheckBox::toggled, this, [](bool on) { PdSettings::setStartServerOnLaunch(on); });
	connect(onDemand, &QCheckBox::toggled, this, [=, this](bool on) {
		PdSettings::setLoadOnDemand(on);
		m_ctx->applyBackgroundSettings();
		refreshGateway();
	});
	auto saveIdle = [=, this] {
		PdSettings::setIdleUnloadMinutes(idleOn->isChecked() ? idleMin->value() : 0);
		m_ctx->applyBackgroundSettings();
		refreshGateway();
	};
	connect(idleOn, &QCheckBox::toggled, this, saveIdle);
	connect(idleMin, &QSpinBox::valueChanged, this, saveIdle);
	connect(switching, &QCheckBox::toggled, this, [=, this](bool on) {
		PdSettings::setSwitchModels(on);
		m_ctx->applyBackgroundSettings();
	});
	connect(router, &QCheckBox::toggled, this, [=, this](bool on) {
		PdSettings::setUseRouter(on);
		m_ctx->applyBackgroundSettings();
		refreshGateway();
	});
	connect(maxModels, &QSpinBox::valueChanged, this, [this](int n) {
		PdSettings::setMaxModels(n);
		m_ctx->applyBackgroundSettings();
	});
	auto saveSleep = [=, this] {
		PdSettings::setSleepMinutes(sleepOn->isChecked() ? sleepMin->value() : 0);
		refreshGateway();
	};
	connect(yieldOn, &QCheckBox::toggled, this, [=, this](bool on) {
		PdSettings::setYieldGpu(on);
		m_ctx->updatePause();
		refreshGateway();
	});
	connect(yieldSkip, &QLineEdit::editingFinished, this, [this, yieldSkip] {
		static const QRegularExpression sep(QStringLiteral("\\s*[,;]\\s*"));
		PdSettings::setYieldIgnored(yieldSkip->text().trimmed().split(sep, Qt::SkipEmptyParts));
		m_ctx->applyBackgroundSettings();
	});
	connect(sleepOn, &QCheckBox::toggled, this, saveSleep);
	connect(sleepMin, &QSpinBox::valueChanged, this, saveSleep);
	connect(m_ctx, &PdAppContext::llamaChanged, this, refreshGateway);
	connect(m_ctx, &PdAppContext::gatewayChanged, this, refreshGateway);
	connect(m_ctx->server, &PdServerProcess::stateChanged, this, refreshGateway);
	refreshGateway();

	// ── safety ───────────────────────────────────────────────────────────────
	page->addWidget(PdTheme::card(tr("Safety"), content, &b));
	m_watchdog = new QCheckBox(tr("Stop the model when free commit memory stays below"));
	m_watchdog->setChecked(PdSettings::watchdogEnabled());
	m_watchdogMin = new QSpinBox;
	m_watchdogMin->setRange(256, 8192);
	m_watchdogMin->setSingleStep(256);
	m_watchdogMin->setSuffix(tr(" MiB"));
	m_watchdogMin->setValue(PdSettings::watchdogMinCommitMiB());
	auto* wRow = new QHBoxLayout;
	wRow->addWidget(m_watchdog);
	wRow->addWidget(m_watchdogMin);
	wRow->addStretch();
	b->addLayout(wRow);
	b->addWidget(PdTheme::dim(tr("When Windows runs out of commit memory, programs crash at random and the PC can "
								 "hang. Stopping the model first keeps the rest of the system alive.")));
	page->addStretch();

	// ── wiring ───────────────────────────────────────────────────────────────
	auto applyLlamaDir = [this](const QString& dir) {
		// keep scanning the models of the previous install
		if (PdSettings::modelDirs().isEmpty())
			PdSettings::setModelDirs(m_ctx->effectiveModelDirs());
		PdSettings::setLlamaDir(dir);
		m_llamaDir->setText(QDir::toNativeSeparators(dir));
		m_ctx->refreshLlama();
		m_ctx->hw->refreshStatic(PdSettings::llamaServerExe());
	};
	connect(m_llamaDir, &QLineEdit::editingFinished, this, [=, this] {
		if (QDir::fromNativeSeparators(m_llamaDir->text()) != PdSettings::llamaDir())
			applyLlamaDir(QDir::fromNativeSeparators(m_llamaDir->text().trimmed()));
	});
	connect(browse, &QPushButton::clicked, this, [=, this] {
		const QString d = QFileDialog::getExistingDirectory(this, tr("llama.cpp folder"), PdSettings::llamaDir());
		if (!d.isEmpty())
			applyLlamaDir(QDir::fromNativeSeparators(d));
	});
	connect(detect, &QPushButton::clicked, this, [=, this] {
		const QString d = PdLlamaUpdater::findLlamaDir();
		if (d.isEmpty())
			QMessageBox::information(this, tr("Auto-detect"), tr("No llama-server.exe found in Downloads or home."));
		else
			applyLlamaDir(d);
	});
	connect(check, &QPushButton::clicked, this, &PdSettingsPage::checkForUpdates);
	connect(onStart, &QCheckBox::toggled, this, [](bool on) { PdSettings::setCheckUpdatesOnStart(on); });
	connect(m_install, &QPushButton::clicked, this, &PdSettingsPage::installLatest);
	connect(ctx->updater, &PdLlamaUpdater::updatesChecked, this, &PdSettingsPage::refreshUpdates);
	connect(ctx->updater, &PdLlamaUpdater::installProgress, this, [this](const QString& m) { m_updateStatus->setText(m); });
	connect(ctx->updater, &PdLlamaUpdater::installFinished, this, [=, this](const QString& dir, const QString& err) {
		m_install->setEnabled(true);
		if (!err.isEmpty()) {
			m_updateStatus->setText(tr("Install failed: %1").arg(err));
			return;
		}
		applyLlamaDir(dir);
		// the downloaded zips are unpacked now
		for (const QString& z : std::as_const(m_installZips))
			if (!z.isEmpty())
				QFile::remove(z);
		m_installZips.clear();
		// keep this build and the previous one to switch back to; older plain builds go
		qint64 freed = 0;
		const QString inUse = m_ctx->server->isActive() ? QFileInfo(m_ctx->server->exePath()).absolutePath() : QString();
		const QStringList removed = PdLlamaUpdater::pruneOldBuilds(dir, inUse, 2, &freed);
		QStringList names;
		for (const QString& r : removed)
			names << QFileInfo(r).fileName();
		const QString cleaned = removed.isEmpty() ? QString()
												: tr("\n\nRemoved %n older build(s) (%1): %2", nullptr, int(removed.size()))
													  .arg(PdFormat::bytes(freed), names.join(QStringLiteral(", ")));
		m_updateStatus->setText(tr("Installed into %1").arg(QDir::toNativeSeparators(dir)));
		QMessageBox::information(this, tr("llama.cpp updated"),
								 tr("Now using %1.%2%3")
									 .arg(QDir::toNativeSeparators(dir),
										  m_ctx->server->isActive() ? tr("\nRestart the model to use the new build.")
																	: QString(),
										  cleaned));
		checkForUpdates();
	});
	connect(ctx->downloads, &PdDownloadManager::fileCompleted, this, &PdSettingsPage::onDownloadDone);
	connect(ctx, &PdAppContext::llamaChanged, this, &PdSettingsPage::refreshLlama);

	auto saveDirs = [this] {
		QStringList dirs;
		for (int i = 0; i < m_modelDirs->count(); ++i)
			dirs << QDir::fromNativeSeparators(m_modelDirs->item(i)->text());
		PdSettings::setModelDirs(dirs);
		m_ctx->rescanModels();
	};
	connect(addDir, &QPushButton::clicked, this, [=, this] {
		const QString d = QFileDialog::getExistingDirectory(this, tr("Model folder"));
		if (d.isEmpty())
			return;
		m_modelDirs->addItem(QDir::toNativeSeparators(d));
		saveDirs();
	});
	connect(rmDir, &QPushButton::clicked, this, [=, this] {
		delete m_modelDirs->currentItem();
		saveDirs();
	});
	connect(m_downloadDir, &QLineEdit::editingFinished, this,
			[this] { PdSettings::setDownloadDir(m_downloadDir->text().trimmed()); });
	connect(ddBrowse, &QPushButton::clicked, this, [this] {
		const QString d = QFileDialog::getExistingDirectory(this, tr("Download folder"), PdSettings::downloadDir());
		if (d.isEmpty())
			return;
		m_downloadDir->setText(QDir::toNativeSeparators(d));
		PdSettings::setDownloadDir(d);
	});
	connect(m_hfToken, &QLineEdit::editingFinished, this, [this] {
		PdSettings::setHfToken(m_hfToken->text().trimmed());
		m_ctx->hf->setToken(m_hfToken->text().trimmed());
		m_ctx->downloads->setToken(m_hfToken->text().trimmed());
	});
	connect(m_watchdog, &QCheckBox::toggled, this, [](bool on) { PdSettings::setWatchdogEnabled(on); });
	connect(m_watchdogMin, &QSpinBox::valueChanged, this, [](int v) { PdSettings::setWatchdogMinCommitMiB(v); });
	connect(ctx, &PdAppContext::modelsChanged, this, [this] {
		if (m_downloadDir->text().isEmpty())
			m_downloadDir->setText(QDir::toNativeSeparators(PdSettings::downloadDir()));
	});
	refreshLlama();
}

void PdSettingsPage::refreshLlama() {
	const auto& l = m_ctx->llama;
	m_llamaDir->setText(QDir::toNativeSeparators(PdSettings::llamaDir()));
	if (!l.exists) {
		m_llamaInfo->setText(QStringLiteral("<span style='color:%1'>%2</span>")
								 .arg(PdTheme::colorHex(PdTheme::kError), tr("llama-server.exe not found in this folder.")));
		return;
	}
	m_llamaInfo->setText(tr("Build <b>%1</b> · %2 · CUDA DLLs: %3 · driver CUDA %4")
							 .arg(l.build)
							 .arg(l.variant.isEmpty() ? tr("unknown variant") : l.variant)
							 .arg(!l.hasGgmlCuda ? tr("n/a")
								  : l.missingCudaDlls.isEmpty() ? tr("present")
																: tr("<span style='color:%1'>missing %2</span>")
																	  .arg(PdTheme::colorHex(PdTheme::kError),
																		   l.missingCudaDlls.join(", ")))
							 .arg(l.driverCuda.isEmpty() ? tr("?") : l.driverCuda));
	m_withCudart->setChecked(l.hasGgmlCuda && !l.missingCudaDlls.isEmpty());
}

void PdSettingsPage::checkForUpdates() {
	m_updateStatus->setText(tr("Checking GitHub…"));
	m_ctx->updater->checkForUpdates(m_ctx->llama);
}

void PdSettingsPage::refreshUpdates(const QString& error) {
	m_releases->clear();
	if (!error.isEmpty()) {
		m_updateStatus->setText(tr("Update check failed: %1").arg(error));
		return;
	}
	const auto& newer = m_ctx->updater->newer();
	for (const auto& r : newer) {
		auto* it = new QTreeWidgetItem(m_releases);
		it->setText(0, r.tag);
		it->setText(1, r.published.toLocalTime().toString("yyyy-MM-dd HH:mm"));
		it->setText(2, r.summary);
		it->setToolTip(2, r.summary);
	}
	if (newer.isEmpty()) {
		m_updateStatus->setText(m_ctx->llama.build > 0 ? tr("You have the latest build (b%1).").arg(m_ctx->llama.build)
													   : tr("No matching builds found."));
		m_install->setEnabled(false);
	} else {
		m_updateStatus->setText(tr("%1 newer build(s) for %2 · latest %3 (%4)")
									.arg(newer.size())
									.arg(m_ctx->llama.variant.isEmpty() ? tr("this variant") : m_ctx->llama.variant)
									.arg(newer.first().tag, bytes(double(newer.first().zipSize))));
		m_install->setText(tr("Download && install %1").arg(newer.first().tag));
		m_install->setEnabled(true);
	}
	emit m_ctx->llamaChanged(); // System page shows the update badge
}

void PdSettingsPage::installLatest() {
	const auto& newer = m_ctx->updater->newer();
	if (newer.isEmpty())
		return;
	const PdLlamaRelease r = newer.first();
	const QString parent = PdSettings::llamaDir().isEmpty()
							   ? QDir::homePath() + "/Downloads"
							   : QFileInfo(QDir::cleanPath(PdSettings::llamaDir())).absolutePath(); // cleanPath: a trailing slash would give the folder itself
	m_pendingZip = QDir(parent).filePath(r.zipName);
	m_pendingCudart.clear();
	m_ctx->downloads->enqueueUrl(r.zipUrl, "llama.cpp/" + r.zipName, m_pendingZip, r.zipSize);
	if (m_withCudart->isChecked() && !r.cudartUrl.isEmpty()) {
		m_pendingCudart = QDir(parent).filePath(r.cudartName);
		m_ctx->downloads->enqueueUrl(r.cudartUrl, "llama.cpp/" + r.cudartName, m_pendingCudart, r.cudartSize);
	}
	m_install->setEnabled(false);
	m_updateStatus->setText(tr("Downloading %1… (progress on the Hugging Face page's download list)").arg(r.zipName));
	onDownloadDone({}); // already downloaded earlier?
}

void PdSettingsPage::onDownloadDone(const QString&) {
	if (m_pendingZip.isEmpty())
		return;
	const bool zipReady = QFileInfo::exists(m_pendingZip);
	const bool cudartReady = m_pendingCudart.isEmpty() || QFileInfo::exists(m_pendingCudart);
	if (!zipReady || !cudartReady)
		return;
	const QString zip = m_pendingZip, cudart = m_pendingCudart;
	m_installZips = {zip, cudart};
	m_pendingZip.clear();
	m_pendingCudart.clear();
	m_updateStatus->setText(tr("Installing…"));
	m_ctx->updater->install(zip, cudart, m_ctx->llama);
}
