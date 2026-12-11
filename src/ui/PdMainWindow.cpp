#include "ui/PdMainWindow.h"

#include "core/PdCodingTools.h"
#include "core/PdFormat.h"
#include "core/PdSettings.h"
#include "core/PdVersion.h"
#include "ui/PdWebActivity.h"
#include "ui/PdAppContext.h"
#include "ui/PdBenchPage.h"
#include "ui/PdMakerIcons.h"
#include "ui/PdHubPage.h"
#include "ui/PdLaunchPage.h"
#include "ui/PdModelsPage.h"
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
	// quick start: server, then the selected coding tool; stops the server while it runs
	m_quick = new QPushButton;
	m_quick->setIconSize(QSize(16, 16));
	m_quick->setMinimumHeight(38);
	auto* qw = new QWidget;
	auto* ql = new QVBoxLayout(qw);
	ql->setContentsMargins(12, 8, 12, 14);
	ql->addWidget(m_quick);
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
	addPage("launch", tr("🚀  Launch"), m_launch);
	addPage("server", tr("📈  Server"), m_server);
	m_bench = new PdBenchPage(ctx);
	addPage("bench", tr("⏱  Benchmark"), m_bench);
	addPage("hub", tr("🤗  Hugging Face"), new PdHubPage(ctx));
	addPage("tools", tr("🧩  Coding tools"), new PdToolsPage(ctx));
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
				m_tray->showMessage(tr("Server not started"), err, QSystemTrayIcon::Warning);
				return;
			}
		});
		menu->addSeparator();
		connect(menu->addAction(tr("Quit Paddock")), &QAction::triggered, this, &PdMainWindow::quit);
		m_tray->setContextMenu(menu);
		connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) {
			if (r == QSystemTrayIcon::Trigger || r == QSystemTrayIcon::DoubleClick)
				showFromTray();
		});
		connect(m_tray, &QSystemTrayIcon::messageClicked, this, &PdMainWindow::showFromTray);
		connect(ctx->server, &PdServerProcess::stateChanged, this, &PdMainWindow::updateTray);
		connect(ctx, &PdAppContext::gatewayChanged, this, &PdMainWindow::updateTray);
		connect(ctx, &PdAppContext::activeConfigChanged, this, &PdMainWindow::updateTray);
		updateTray();
		m_tray->show();
	}
	connect(ctx, &PdAppContext::notify, this, [this](const QString& title, const QString& text, bool warning) {
		if (m_tray && m_tray->isVisible() && (warning || !isVisible()))
			m_tray->showMessage(title, text, warning ? QSystemTrayIcon::Warning : QSystemTrayIcon::Information);
		else if (warning)
			statusBar()->showMessage(text, 15000);
	});
	connect(ctx, &PdAppContext::gatewayChanged, this, &PdMainWindow::refreshStatus);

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
		m_quick->setText(m_ctx->loadsOnDemand() ? tr("Unload model") : tr("Stop server"));
	else
		m_quick->setText(!toolName.isEmpty()		? tr("Start %1").arg(toolName)
						 : m_ctx->loadsOnDemand() ? tr("Load model now")
												  : tr("Start server"));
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
	m_quick->setToolTip(active ? m_ctx->loadsOnDemand()
									 ? tr("Unloads the model to free VRAM and RAM. Paddock keeps answering on the "
										  "server port and loads it again on the next request.")
									 : tr("Stops llama-server. A tool already open keeps running but loses the model.")
								: toolName.isEmpty()
									? tr("Starts llama-server with the settings on the Launch page.")
									: tr("Starts llama-server with the settings on the Launch page, then opens %1 in "
										 "a terminal in your project folder (choose the tool and folder on the Coding "
										 "tools page).")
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
		m_statGpu->setText(tr("GPU %1% · %2 °C · VRAM %3 / %4")
							   .arg(g.utilPct)
							   .arg(g.tempC)
							   .arg(bytes(double(g.vramUsed)), bytes(double(g.vramTotal))));
	} else if (s.gpus.size() > 1) {
		QStringList parts;
		for (const auto& g : s.gpus)
			parts << tr("GPU%1 %2% · %3 °C · %4 / %5")
						 .arg(g.index)
						 .arg(g.utilPct)
						 .arg(g.tempC)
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
		m_trayServer->setText(onDemand ? tr("Unload model (loads again on the next request)") : tr("Stop server"));
	else
		m_trayServer->setText(onDemand ? tr("Load model now") : tr("Start server"));
	m_trayServer->setEnabled(!m_ctx->benchmarking);
}

void PdMainWindow::showFromTray() {
	if (isMinimized())
		showNormal();
	else
		show();
	raise();
	activateWindow();
}

void PdMainWindow::quit() {
	m_quitting = true;
	showFromTray(); // the question below needs a window
	close();
	m_quitting = false;
}

void PdMainWindow::closeEvent(QCloseEvent* e) {
	if (!m_quitting && m_tray && PdSettings::keepInTray()) {
		e->ignore();
		hide();
		if (!m_toldAboutTray) {
			m_toldAboutTray = true;
			m_tray->showMessage(tr("Paddock is still running"),
								m_ctx->server->isActive()
									? tr("The server keeps running. Use the tray icon to open Paddock or quit.")
									: tr("Use the tray icon to open Paddock or quit."),
								QSystemTrayIcon::Information);
		}
		return;
	}
	if (m_ctx->server->isActive()) {
		const auto r = QMessageBox::question(this, tr("Quit Paddock"),
											 tr("llama-server is running and will be stopped. Quit anyway?"));
		if (r != QMessageBox::Yes) {
			e->ignore();
			return;
		}
		m_ctx->server->stop();
	}
	e->accept();
	if (m_tray)
		m_tray->hide();
	QTimer::singleShot(0, qApp, &QApplication::quit);
}
