#include "ui/PdMainWindow.h"

#include "core/PdCodingTools.h"
#include "core/PdFormat.h"
#include "core/PdSettings.h"
#include "core/PdVersion.h"
#include "ui/PdWebActivity.h"
#include "ui/PdAboutDialog.h"
#include "ui/PdDonateDialog.h"
#include "ui/PdAppContext.h"
#include "ui/PdBenchPage.h"
#include "ui/PdMakerIcons.h"
#include "ui/PdHubPage.h"
#include "ui/PdLaunchPage.h"
#include "ui/PdModelsPage.h"
#include "ui/PdMosavoPage.h"
#include "ui/PdServerPage.h"
#include "ui/PdSettingsPage.h"
#include "ui/PdSetupDialog.h"
#include "ui/PdSystemPage.h"
#include "ui/PdTheme.h"
#include "ui/PdToolsPage.h"

#include <QPointer>
#include <QApplication>
#include <QPainter>
#include <QCloseEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QSystemTrayIcon>
#include <QMessageBox>
#include <QDesktopServices>
#include <QProgressDialog>
#include <QUrl>
#include <QPushButton>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

using PdFormat::bytes;

PdMainWindow::PdMainWindow(PdAppContext* ctx, QWidget* parent) : QMainWindow(parent), m_ctx(ctx) {
	setWindowTitle(QStringLiteral(PD_APP_NAME " " PD_VERSION_STRING));
	resize(1320, 880);

	auto* central = new QWidget;
	auto* h = new QHBoxLayout(central);
	h->setContentsMargins(0, 0, 0, 0);
	h->setSpacing(0);

	// one sidebar panel: brand + navigation share the background and a single right border
	auto* side = new QFrame;
	side->setObjectName("sidebar");
	side->setFixedWidth(196);
	auto* sv = new QVBoxLayout(side);
	sv->setContentsMargins(0, 0, 0, 0);
	sv->setSpacing(0);
	auto* brand = new QWidget;
	auto* bh = new QHBoxLayout(brand);
	bh->setContentsMargins(18, 18, 12, 14);
	bh->setSpacing(10);
	auto* logo = new QLabel;
	logo->setPixmap(QApplication::windowIcon().pixmap(36, 36));
	logo->setFixedSize(36, 36);
	bh->addWidget(logo, 0, Qt::AlignVCenter);
	auto* name = new QLabel(QStringLiteral("<span style='font-size:14pt; font-weight:700'>Paddock</span><br>"
										   "<span style='color:%1'>llama.cpp launcher</span>")
								.arg(PdTheme::colorHex(PdTheme::kDim)));
	bh->addWidget(name, 1, Qt::AlignVCenter);
	sv->addWidget(brand);
	m_nav = new QListWidget;
	m_nav->setObjectName("nav");
	m_nav->setFrameShape(QFrame::NoFrame);
	sv->addWidget(m_nav, 1);
	// quick start: the model, then the selected coding tool; stops the model while it runs
	m_quick = new QPushButton;
	m_quick->setIconSize(QSize(16, 16));
	m_quick->setMinimumHeight(38);
	auto* qw = new QWidget;
	auto* ql = new QVBoxLayout(qw);
	ql->setContentsMargins(12, 8, 12, 8);
	ql->setSpacing(6);
	ql->addWidget(m_quick);
	auto* links = new QHBoxLayout;
	links->setSpacing(0);
	auto* about = new QPushButton(tr("About"));
	about->setObjectName("sideLink");
	connect(about, &QPushButton::clicked, this, [this] { PdAboutDialog(m_ctx->llama, this).exec(); });
	auto* donate = new QPushButton(QIcon(QStringLiteral(":/icons/heart.svg")), tr("Donate"));
	donate->setObjectName("sideLink");
	donate->setIconSize(QSize(14, 18)); // the heart sits low in its picture, level with the text
	donate->setToolTip(tr("Support Paddock"));
	connect(donate, &QPushButton::clicked, this, [this] { PdDonateDialog(this).exec(); });
	for (auto* b : {about, donate})
		b->setFixedHeight(30); // same height, so both texts share a baseline
	links->addWidget(about, 1);
	links->addWidget(donate, 1);
	ql->addLayout(links);
	sv->addWidget(qw);
	h->addWidget(side);

	m_stack = new QStackedWidget;
	h->addWidget(m_stack, 1);
	setCentralWidget(central);

	m_launch = new PdLaunchPage(ctx);
	m_server = new PdServerPage(ctx);
	m_settings = new PdSettingsPage(ctx);
	addPage("system", tr("🖥  This PC"), new PdSystemPage(ctx));
	addPage("models", tr("📦  Models"), new PdModelsPage(ctx));
	addPage("launch", tr("🎛  Configure"), m_launch);
	addPage("server", tr("📈  Server"), m_server);
	m_bench = new PdBenchPage(ctx);
	addPage("bench", tr("⏱  Benchmark"), m_bench);
	addPage("hub", tr("🤗  Hugging Face"), new PdHubPage(ctx));
	addPage("tools", tr("🧩  Coding tools"), new PdToolsPage(ctx));
	addPage("mosavo", tr("📷  Mosavo"), new PdMosavoPage(ctx));
	addPage("settings", tr("⚙  Settings"), m_settings);
	connect(m_nav, &QListWidget::currentRowChanged, m_stack, &QStackedWidget::setCurrentIndex);
	connect(m_quick, &QPushButton::clicked, this, &PdMainWindow::quickStartClicked);
	connect(ctx->server, &PdServerProcess::stateChanged, this, [this](PdServerProcess::State st) {
		if (st == PdServerProcess::State::Running && m_toolPending) {
			m_toolPending = false;
			emit m_ctx->requestToolStart(m_toolSession, m_toolDir);
		} else if (st != PdServerProcess::State::Starting) {
			m_toolPending = false;
		}
		updateQuickStart();
	});
	connect(ctx, &PdAppContext::toolSelectionChanged, this, &PdMainWindow::updateQuickStart);
	connect(ctx, &PdAppContext::activeConfigChanged, this, &PdMainWindow::updateQuickStart);
	connect(ctx, &PdAppContext::gatewayChanged, this, &PdMainWindow::updateQuickStart);
	updateQuickStart();

	// status bar
	m_statServer = new QLabel;
	m_statCpu = new QLabel;
	m_statGpu = new QLabel;
	m_statMem = new QLabel;
	m_statHealth = new QLabel;
	m_statHealth->setTextFormat(Qt::RichText);
	statusBar()->addWidget(m_statServer);
	statusBar()->addWidget(m_statHealth, 1);
	statusBar()->addPermanentWidget(m_statCpu);
	statusBar()->addPermanentWidget(m_statGpu);
	statusBar()->addPermanentWidget(m_statMem);

	connect(ctx, &PdAppContext::showPage, this, &PdMainWindow::showPage);
	new PdWebAsk(this); // answers "may Llama Chat open this site?" when the web rules say ask
	connect(ctx->gateway, &PdGateway::pairingAsked, this, [this](const PdGateway::Pairing& p) {
		// of its own, as the main window is often out of the way by the clock
		auto* box = new QMessageBox;
		box->setObjectName("pairing");
		box->setAttribute(Qt::WA_DeleteOnClose);
		box->setWindowFlag(Qt::WindowStaysOnTopHint);
		box->setIconPixmap(windowIcon().pixmap(48, 48));
		box->setWindowTitle(QStringLiteral("Paddock"));
		box->setTextFormat(Qt::RichText);
		box->setText(QStringLiteral("<h3>%1</h3>").arg((p.name.isEmpty() ? tr("Let a program use your AI?") : tr("Let “%1” use your AI?").arg(p.name)).toHtmlEscaped()));
		box->setInformativeText(tr("It can ask your models from now on, and send them pictures to look at. Only allow it if it shows the same four digits:") +
								QStringLiteral("<p align='center' style='font-size:30pt; font-weight:600'>%1</p>").arg(p.code));
		auto* allow = box->addButton(tr("Allow"), QMessageBox::AcceptRole);
		auto* no = box->addButton(tr("Don't allow"), QMessageBox::RejectRole);
		box->setDefaultButton(no); // someone may be typing when it turns up
		box->setEscapeButton(no);
		connect(box, &QMessageBox::finished, this, [this, box, allow] { m_ctx->gateway->answerPairing(box->clickedButton() == allow); });
		connect(m_ctx->gateway, &PdGateway::pairingOver, box, [box] {
			box->blockSignals(true); // answered or too late: nothing more to say
			box->close();
			box->deleteLater();
		});
		box->show();
		box->raise();
		box->activateWindow();
	});
	connect(ctx, &PdAppContext::showWebActivity, this, [this] {
		static QPointer<PdWebActivityDialog> dlg;
		if (!dlg)
			dlg = new PdWebActivityDialog(this);
		dlg->show();
		dlg->raise();
		dlg->activateWindow();
	});
	connect(ctx, &PdAppContext::benchmarkModel, this, [this](const QString& id) {
		m_bench->selectModel(id);
		showPage("bench");
	});
	connect(ctx, &PdAppContext::configureModel, this, [this](const QString& id) {
		m_launch->selectModel(id);
		showPage("launch");
	});
	connect(ctx->hw, &PdHardwareMonitor::sampled, this, &PdMainWindow::refreshStatus);
	connect(ctx->server, &PdServerProcess::stateChanged, this, &PdMainWindow::refreshStatus);
	connect(m_server, &PdServerPage::healthChanged, this, [this](const QString& text, int level) {
		const QColor c = level == 2 ? PdTheme::kError : PdTheme::kWarn;
		m_statHealth->setText(text.isEmpty() ? QString()
											 : QStringLiteral("<span style='color:%1'>%2</span>")
												   .arg(PdTheme::colorHex(c), text.toHtmlEscaped()));
		if (level == 2)
			QApplication::alert(this);
	});
	connect(m_server, &PdServerPage::crashDiagnosed, this, [this](const QString& title) {
		showPage("server");
		QApplication::alert(this);
		statusBar()->showMessage(tr("llama-server crashed: %1").arg(title), 15000);
	});
	connect(ctx->hw, &PdHardwareMonitor::staticInfoReady, ctx, [ctx] {
		const bool hadDownloadDir = !PdSettings::downloadDir().isEmpty();
		ctx->ensureDefaults();
		if (!hadDownloadDir && !PdSettings::downloadDir().isEmpty())
			emit ctx->modelsChanged();
	});
	connect(ctx, &PdAppContext::llamaChanged, this, [this] {
		if (!m_setupChecked) {
			// first look at the llama.cpp folder: nothing there means a fresh PC
			m_setupChecked = true;
			if (m_autoSetup && !m_ctx->llama.exists)
				QTimer::singleShot(300, this, &PdMainWindow::openSetup);
		}
		if (!m_checkedUpdates && m_ctx->llama.exists && PdSettings::checkUpdatesOnStart()) {
			m_checkedUpdates = true;
			m_settings->checkForUpdates();
		}
	});

	// notification area: the server's state, start/stop, back to the window, quit
	if (QSystemTrayIcon::isSystemTrayAvailable()) {
		m_tray = new QSystemTrayIcon(QApplication::windowIcon(), this);
		auto* menu = new QMenu(this);
		connect(menu->addAction(tr("Show Paddock")), &QAction::triggered, this, &PdMainWindow::showFromTray);
		m_trayUpdate = menu->addAction(QString());
		m_trayUpdate->setVisible(false);
		connect(m_trayUpdate, &QAction::triggered, this, &PdMainWindow::offerUpdate);
		menu->addSeparator();
		m_trayStatus = menu->addAction(QString());
		m_trayStatus->setEnabled(false);
		m_trayServer = menu->addAction(QString());
		connect(m_trayServer, &QAction::triggered, this, [this] {
			if (m_ctx->server->isActive()) {
				m_ctx->server->stop();
				return;
			}
			QString err;
			if (!m_ctx->loadModel(QString(), &err)) {
				trayMessage(tr("Model not started"), err, true);
				return;
			}
		});
		m_trayPause = menu->addAction(tr("Pause model loading"));
		m_trayPause->setCheckable(true);
		m_trayPause->setToolTip(tr("Programs can't load a model until you turn this off, start one yourself or restart "
								   "Paddock."));
		connect(m_trayPause, &QAction::triggered, this, [this](bool on) { m_ctx->setPausedByUser(on); });
		menu->addSeparator();
		connect(menu->addAction(tr("Quit Paddock")), &QAction::triggered, this, &PdMainWindow::quit);
		m_tray->setContextMenu(menu);
		connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) {
			if (r == QSystemTrayIcon::Trigger || r == QSystemTrayIcon::DoubleClick)
				showFromTray();
		});
		connect(m_tray, &QSystemTrayIcon::messageClicked, this, [this] {
			showFromTray();
			if (m_trayOffersUpdate)
				offerUpdate();
		});
		connect(ctx->server, &PdServerProcess::stateChanged, this, &PdMainWindow::updateTray);
		connect(ctx, &PdAppContext::gatewayChanged, this, &PdMainWindow::updateTray);
		connect(ctx, &PdAppContext::activeConfigChanged, this, &PdMainWindow::updateTray);
		updateTray();
		m_tray->show();
	}
	connect(ctx, &PdAppContext::notify, this, [this](const QString& title, const QString& text, bool warning) {
		if (m_tray && m_tray->isVisible() && (warning || !isVisible()))
			trayMessage(title, text, warning);
		else if (warning)
			statusBar()->showMessage(text, 15000);
	});
	connect(ctx, &PdAppContext::gatewayChanged, this, &PdMainWindow::refreshStatus);

	// Paddock's own updates: a quiet look shortly after start; "Check now" is on the Settings page
	auto* up = ctx->appUpdater;
	connect(up, &PdAppUpdater::updateAvailable, this,
			[this](const QString& version, const QString& pageUrl, const QString& notes, const QString& installerUrl,
				   qint64 installerSize, bool silent) {
				m_offer = {version, pageUrl, notes, installerUrl, installerSize};
				if (m_trayUpdate) {
					m_trayUpdate->setText(tr("Update to Paddock %1…").arg(version));
					m_trayUpdate->setVisible(true);
				}
				if (silent && !isVisible() && m_tray) {
					trayMessage(tr("Paddock %1 is available").arg(version), tr("Click to see what's new and update."),
								false, true);
					return;
				}
				// don't cover the first-run setup; the tray menu and Settings still offer it
				if (silent && m_setup && m_setup->isVisible())
					return;
				offerUpdate();
			});
	connect(up, &PdAppUpdater::downloadProgress, this, [this](qint64 received, qint64 total) {
		if (!m_updateProgress || total <= 0)
			return;
		m_updateProgress->setMaximum(int(total / 1024));
		m_updateProgress->setValue(int(received / 1024));
		m_updateProgress->setLabelText(tr("Downloading Paddock %1…  %2 of %3")
										   .arg(m_offer.version, bytes(double(received)), bytes(double(total))));
	});
	connect(up, &PdAppUpdater::downloadFailed, this, [this](const QString& error) {
		if (m_updateProgress)
			m_updateProgress->close();
		if (!error.isEmpty())
			QMessageBox::warning(this, tr("Paddock update"), tr("The download failed: %1").arg(error));
	});
	connect(up, &PdAppUpdater::installerReady, this, &PdMainWindow::installUpdate);
	QTimer::singleShot(4000, this, [this] {
		if (m_autoSetup && PdSettings::checkAppUpdatesOnStart())
			m_ctx->appUpdater->check(true);
	});

	// first run: send the user somewhere useful
	showPage(PdSettings::llamaDir().isEmpty() ? "settings" : "system");
	refreshStatus();
}

void PdMainWindow::addPage(const QString& name, const QString& label, QWidget* page) {
	m_index.insert(name, m_stack->addWidget(page));
	m_order << name;
	m_nav->addItem(label);
}

void PdMainWindow::openSetup() {
	if (!m_setup)
		m_setup = new PdSetupDialog(m_ctx, this); // kept: its downloads finish after it closes
	m_setup->setModal(true);
	m_setup->show();
	m_setup->raise();
	m_setup->activateWindow();
}

void PdMainWindow::quickStartClicked() {
	if (m_ctx->server->isActive()) {
		m_toolPending = false;
		m_ctx->server->stop();
		return;
	}
	const QString tool = PdSettings::selectedTool();
	m_toolPending = false; // set only once a folder is chosen, or a cancelled dialog would open the tool later
	if (!tool.isEmpty()) {
		PdSession mode = PdSession::New;
		if (!PdToolsPage::chooseStart(this, tool, &mode, &m_toolDir))
			return;
		m_toolSession = int(mode);
		m_toolPending = true;
	}
	emit m_ctx->requestServerStart();
	if (!m_ctx->server->isActive()) // pre-flight cancelled
		m_toolPending = false;
	updateQuickStart();
}

void PdMainWindow::updateQuickStart() {
	const auto st = m_ctx->server->state();
	const bool active = m_ctx->server->isActive();
	const QString tool = PdSettings::selectedTool();
	const QString toolName = tool.isEmpty() ? QString() : PdCodingTools::toolName(tool);
	if (st == PdServerProcess::State::Starting)
		m_quick->setText(tr("Starting…"));
	else if (active)
		m_quick->setText(m_ctx->stopText());
	else
		m_quick->setText(toolName.isEmpty() ? PdAppContext::startText() : tr("Start %1").arg(toolName));
	if (!active && !tool.isEmpty()) {
		// "Start Claude Code" with its logo. The button's padding is set for the text, which leaves a
		// full tile sitting a pixel high: draw it a pixel lower in a slightly taller picture.
		const QPixmap logo = PdMakerIcons::toolPixmap(tool, 16);
		const qreal dpr = logo.devicePixelRatio();
		QPixmap shifted(QSize(16, 18) * dpr);
		shifted.setDevicePixelRatio(dpr);
		shifted.fill(Qt::transparent);
		QPainter(&shifted).drawPixmap(QPointF(0, 2), logo);
		m_quick->setIconSize(QSize(16, 18));
		m_quick->setIcon(QIcon(shifted));
	} else {
		m_quick->setIconSize(QSize(16, 16));
		m_quick->setIcon(QIcon(active ? QStringLiteral(":/icons/stop.svg") : QStringLiteral(":/icons/play.svg")));
	}
	m_quick->setToolTip(active				 ? m_ctx->stopToolTip()
						: toolName.isEmpty() ? tr("Starts the model on the Configure page with its settings.")
											 : tr("Starts the model on the Configure page with its settings, then %1 in "
												  "your project folder (choose the tool and folder on the Coding tools "
												  "page).")
												   .arg(toolName));
	m_quick->setObjectName(active ? "danger" : "primary");
	if (st == PdServerProcess::State::Starting)
		m_quick->setToolTip(tr("The model is loading. Click to cancel."));
	m_quick->style()->unpolish(m_quick);
	m_quick->style()->polish(m_quick);
}

void PdMainWindow::showPage(const QString& name) {
	if (name == QLatin1String("setup")) {
		openSetup();
		return;
	}
	if (m_index.contains(name))
		m_nav->setCurrentRow(m_index.value(name));
}

void PdMainWindow::refreshStatus() {
	const auto& s = m_ctx->hw->snapshot();
	m_statServer->setText(tr("Server: %1").arg(m_ctx->statusText()));
	m_statCpu->setText(tr("CPU %1%").arg(m_ctx->hw->cpuLoadPct(), 0, 'f', 0));
	if (s.gpus.size() == 1) {
		const auto& g = s.gpus.first();
		m_statGpu->setText(tr("GPU %1%%2 · VRAM %3 / %4")
							   .arg(g.utilPct)
							   .arg(g.tempC > 0 ? tr(" · %1 °C").arg(g.tempC) : QString())
							   .arg(bytes(double(g.vramUsed)), bytes(double(g.vramTotal))));
	} else if (s.gpus.size() > 1) {
		QStringList parts;
		for (const auto& g : s.gpus)
			parts << tr("GPU%1 %2%%3 · %4 / %5")
						 .arg(g.index)
						 .arg(g.utilPct)
						 .arg(g.tempC > 0 ? tr(" · %1 °C").arg(g.tempC) : QString())
						 .arg(bytes(double(g.vramUsed)), bytes(double(g.vramTotal)));
		m_statGpu->setText(parts.join(QStringLiteral("   ")));
	}
	m_statMem->setText(tr("RAM %1 free · commit headroom %2")
						   .arg(bytes(double(s.mem.availPhys)), bytes(double(s.mem.commitAvail))));
}

void PdMainWindow::updateTray() {
	if (!m_tray)
		return;
	const QString status = m_ctx->statusText();
	m_tray->setToolTip(QStringLiteral("Paddock · ") + status);
	m_trayStatus->setText(status);
	const bool active = m_ctx->server->isActive();
	// with load on demand the proxy stays up: stopping only frees VRAM until the next request
	const bool onDemand = m_ctx->loadsOnDemand();
	if (active)
		m_trayServer->setText(onDemand ? tr("%1 (starts again on the next request)").arg(m_ctx->stopText())
									   : m_ctx->stopText());
	else
		m_trayServer->setText(PdAppContext::startText());
	m_trayServer->setIcon(QIcon(active ? QStringLiteral(":/icons/stop.svg") : QStringLiteral(":/icons/play.svg")));
	m_trayServer->setEnabled(!m_ctx->benchmarking);
	m_trayPause->setChecked(m_ctx->pausedByUser());
	m_trayPause->setVisible(m_ctx->gateway->isListening());
}

void PdMainWindow::showFromTray() {
	if (isMinimized())
		showNormal();
	else
		show();
	raise();
	activateWindow();
}

bool PdMainWindow::quit() {
	m_quitting = true;
	showFromTray(); // the question below needs a window
	const bool closed = close();
	m_quitting = false;
	return closed;
}

void PdMainWindow::trayMessage(const QString& title, const QString& text, bool warning, bool updateOffer) {
	if (!m_tray)
		return;
	m_trayOffersUpdate = updateOffer;
	m_tray->showMessage(title, text, warning ? QSystemTrayIcon::Warning : QSystemTrayIcon::Information);
}

void PdMainWindow::offerUpdate() {
	m_trayOffersUpdate = false;
	if (m_offer.version.isEmpty() || m_ctx->appUpdater->isDownloading() || m_updating)
		return;
	showFromTray();
	QMessageBox box(this);
	box.setIcon(QMessageBox::Information);
	box.setWindowTitle(tr("Paddock update"));
	box.setText(tr("<b>Paddock %1 is available.</b> You have %2.").arg(m_offer.version, QStringLiteral(PD_VERSION_STRING)));
	QString info = m_offer.installerUrl.isEmpty()
					   ? tr("This release has no installer to download; the release page has it.")
					   : tr("Update now downloads the installer, closes Paddock, installs the new version and starts "
							"it again. Settings, llama.cpp builds and models stay as they are.");
	if (!m_offer.installerUrl.isEmpty() && m_ctx->server->isActive())
		info += QStringLiteral("\n\n") + tr("The running llama-server is stopped.");
	box.setInformativeText(info);
	if (!m_offer.notes.trimmed().isEmpty())
		box.setDetailedText(m_offer.notes.trimmed());
	QPushButton* update = nullptr;
	if (!m_offer.installerUrl.isEmpty())
		update = box.addButton(tr("Update now"), QMessageBox::AcceptRole);
	QPushButton* page = box.addButton(tr("Release page"), QMessageBox::ActionRole);
	QPushButton* skip = box.addButton(tr("Skip this version"), QMessageBox::DestructiveRole);
	QPushButton* later = box.addButton(tr("Later"), QMessageBox::RejectRole);
	box.setDefaultButton(update ? update : later);
	box.exec();

	if (box.clickedButton() == page) {
		QDesktopServices::openUrl(QUrl(m_offer.pageUrl));
	} else if (box.clickedButton() == skip) {
		PdAppUpdater::skipVersion(m_offer.version);
		if (m_trayUpdate)
			m_trayUpdate->setVisible(false);
	} else if (update && box.clickedButton() == update) {
		m_updateProgress = new QProgressDialog(tr("Downloading Paddock %1…").arg(m_offer.version), tr("Cancel"), 0, 0, this);
		m_updateProgress->setWindowTitle(tr("Paddock update"));
		m_updateProgress->setWindowModality(Qt::WindowModal);
		m_updateProgress->setMinimumDuration(0);
		m_updateProgress->setAutoClose(false);
		m_updateProgress->setAutoReset(false);
		m_updateProgress->setMinimumWidth(420);
		m_updateProgress->setAttribute(Qt::WA_DeleteOnClose);
		connect(m_updateProgress, &QProgressDialog::canceled, m_ctx->appUpdater, &PdAppUpdater::cancelDownload);
		connect(m_updateProgress, &QObject::destroyed, this, [this] { m_updateProgress = nullptr; });
		m_updateProgress->show();
		m_ctx->appUpdater->download(m_offer.installerUrl, m_offer.installerSize);
	}
}

void PdMainWindow::installUpdate(const QString& installer) {
	if (m_updateProgress) {
		m_updateProgress->setLabelText(tr("Closing Paddock to install %1…").arg(m_offer.version));
		m_updateProgress->setCancelButton(nullptr);
	}
	// The installer replaces Paddock.exe and the Qt DLLs, which this process holds open: quit, and let
	// main() start it after the window, the server and its job object are gone.
	m_pendingInstaller = installer;
	m_updating = true;
	if (!quit()) {
		m_updating = false;
		m_pendingInstaller.clear();
		if (m_updateProgress)
			m_updateProgress->close();
	}
}

void PdMainWindow::closeEvent(QCloseEvent* e) {
	if (!m_quitting && m_tray && PdSettings::keepInTray()) {
		e->ignore();
		hide();
		if (!m_toldAboutTray) {
			m_toldAboutTray = true;
			trayMessage(tr("Paddock is still running"),
						m_ctx->server->isActive() ? tr("The server keeps running. Use the tray icon to open Paddock or quit.")
												  : tr("Use the tray icon to open Paddock or quit."),
						false);
		}
		return;
	}
	if (m_ctx->server->isActive() && !m_updating) { // the update offer already said so
		const auto r = QMessageBox::question(this, tr("Quit Paddock"),
											 tr("llama-server is running and will be stopped. Quit anyway?"));
		if (r != QMessageBox::Yes) {
			e->ignore();
			return;
		}
	}
	if (m_ctx->server->isActive())
		m_ctx->server->stop();
	e->accept();
	if (m_tray)
		m_tray->hide();
	QTimer::singleShot(0, qApp, &QApplication::quit);
}
