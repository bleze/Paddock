#include "ui/PdToolsPage.h"
#include "core/PdServerProcess.h"
#include <QIcon>
#include <QSignalBlocker>
#include <QLineEdit>
#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>

#include "core/PdFormat.h"
#include "core/PdSettings.h"
#include "ui/PdAppContext.h"
#include "ui/PdMakerIcons.h"

#include <algorithm>
#include "ui/PdTheme.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QAbstractButton>
#include <QHash>
#include <QDialog>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QProcess>
#include <QPushButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

PdToolsPage::PdToolsPage(PdAppContext* ctx, QWidget* parent) : QWidget(parent), m_ctx(ctx) {
	auto* page = new QVBoxLayout(this);
	page->setContentsMargins(24, 20, 24, 24);
	page->setSpacing(12);
	auto* head = new QHBoxLayout;
	head->addWidget(PdTheme::heading(tr("Coding tools")));
	head->addStretch();
	auto* rescan = new QPushButton(tr("Detect again"));
	head->addWidget(rescan);
	page->addLayout(head);
	page->addWidget(PdTheme::dim(tr("Point coding agents at the local llama-server. Launcher scripts are the safe "
									"option: they set everything for that one session only. Config changes are "
									"backed up first and can be removed again; only the values Paddock added are "
									"touched.")));

	QVBoxLayout* b = nullptr;
	page->addWidget(PdTheme::card(tr("Endpoint"), this, &b, tr("taken from the Configure page")));
	m_endpoint = new QLabel;
	m_endpoint->setTextFormat(Qt::RichText);
	m_endpoint->setWordWrap(true);
	b->addWidget(m_endpoint);
	auto* trow = new QHBoxLayout;
	auto* test = new QPushButton(tr("Test connection"));
	m_test = PdTheme::dim({});
	m_test->setTextFormat(Qt::RichText);
	trow->addWidget(test);
	trow->addWidget(m_test, 1);
	b->addLayout(trow);
	auto* web = new QCheckBox(tr("Give the tools Paddock's web search and page reader"));
	web->setChecked(PdSettings::toolsWebSearch());
	web->setToolTip(tr("Adds Paddock as an MCP server with two tools, search and fetch, to Claude Code (its launcher), "
					   "OpenCode, Codex and Continue. Sites follow the rules in Settings → Web access, and every search and "
					   "page shows up in the Web activity window. Claude Code's own web search runs on Anthropic's "
					   "servers and can't work with a local model, so the launcher turns it off."));
	b->addWidget(web);
	connect(web, &QCheckBox::toggled, this, [this](bool on) {
		PdSettings::setToolsWebSearch(on);
		// the tools already set up for Paddock get it (or lose it) right away
		const PdToolEndpoint ep = endpoint();
		QStringList failed;
		for (const auto& t : m_tools) {
			QString err;
			if (t.configured && !PdCodingTools::applyConfig(t.id, ep, &err))
				failed << t.name + ": " + err;
			if (t.launcherPresent && !PdCodingTools::writeLauncher(t.id, ep, &err))
				failed << t.name + ": " + err;
		}
		if (!failed.isEmpty())
			QMessageBox::warning(this, tr("Web search"), failed.join('\n'));
		refresh();
	});

	m_list = new QTreeWidget;
	m_list->setHeaderLabels({tr("Tool"), tr("Installed"), tr("Version"), tr("Config"), tr("Launcher")});
	m_list->setRootIsDecorated(false);
	PdTheme::autoColumns(m_list, 1); // where it is installed
	m_list->setMinimumHeight(170);
	page->addWidget(m_list);

	page->addWidget(PdTheme::card(tr("Details"), this, &b));
	auto* detailRow = new QHBoxLayout;
	detailRow->setSpacing(14);
	m_detailIcon = new QLabel;
	m_detailIcon->setFixedSize(40, 40);
	detailRow->addWidget(m_detailIcon, 0, Qt::AlignTop);
	m_detail = new QLabel;
	m_detail->setTextFormat(Qt::RichText);
	m_detail->setWordWrap(true);
	m_detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
	detailRow->addWidget(m_detail, 1);
	b->addLayout(detailRow);
	auto* srow = new QHBoxLayout;
	m_start = new QPushButton(tr("Start in terminal"));
	m_start->setIcon(QIcon(QStringLiteral(":/icons/play.svg")));
	m_start->setIconSize(QSize(16, 16));
	m_start->setObjectName("primary");
	m_start->setMinimumWidth(170);
	m_install = new QPushButton(tr("Install…"));
	m_install->setObjectName("primary");
	m_install->setMinimumWidth(170);
	m_update = new QPushButton(tr("Update…"));
	m_update->setMinimumWidth(150);
	srow->addWidget(m_start);
	srow->addWidget(m_update);
	srow->addWidget(m_install);
	srow->addStretch();
	b->addLayout(srow);
	// Claude Code: the permission mode the local session starts in
	m_claudeModeRow = new QWidget;
	auto* mrow = new QHBoxLayout(m_claudeModeRow);
	mrow->setContentsMargins(0, 0, 0, 0);
	auto* modeCombo = new QComboBox;
	modeCombo->addItem(tr("Manual: asks before each action"), QStringLiteral("default"));
	modeCombo->addItem(tr("Accept edits: file edits without asking, commands ask"), QStringLiteral("acceptEdits"));
	modeCombo->addItem(tr("Plan: read-only until you approve a plan"), QStringLiteral("plan"));
	modeCombo->setCurrentIndex(std::max(0, modeCombo->findData(PdSettings::claudePermissionMode())));
	auto* modeNote = PdTheme::dim(tr("Auto mode isn't available with a local model: its safety check runs on "
									 "Anthropic's servers."));
	modeNote->setWordWrap(true);
	mrow->addWidget(new QLabel(tr("Start Claude Code in")));
	mrow->addWidget(modeCombo);
	mrow->addWidget(modeNote, 1);
	b->addWidget(m_claudeModeRow);
	connect(modeCombo, &QComboBox::currentIndexChanged, this,
			[modeCombo] { PdSettings::setClaudePermissionMode(modeCombo->currentData().toString()); });
	connect(m_start, &QPushButton::clicked, this, &PdToolsPage::startTool);
	connect(m_ctx, &PdAppContext::requestToolStart, this,
			[this](int session, const QString& dir) { startToolWith(PdSession(session), dir, false); });
	connect(m_install, &QPushButton::clicked, this, &PdToolsPage::installTool);
	connect(ctx->server, &PdServerProcess::stateChanged, this, [this](PdServerProcess::State st) {
		if (m_afterServer.id.isEmpty() || st == PdServerProcess::State::Starting)
			return;
		const PendingStart p = m_afterServer;
		m_afterServer = {};
		if (st != PdServerProcess::State::Running) {
			m_test->setText(QStringLiteral("<span style='color:%1'>%2</span>")
								.arg(PdTheme::colorHex(PdTheme::kWarn),
									 tr("llama-server stopped before the model was ready, so %1 was not opened.")
										 .arg(PdCodingTools::toolName(p.id))
										 .toHtmlEscaped()));
			return;
		}
		m_test->clear();
		for (int i = 0; i < m_list->topLevelItemCount(); ++i)
			if (m_list->topLevelItem(i)->data(0, Qt::UserRole).toString() == p.id)
				m_list->setCurrentItem(m_list->topLevelItem(i)); // the tool that asked, even if another is selected now
		startToolWith(p.mode, p.dir, false);
	});
	connect(m_update, &QPushButton::clicked, this, &PdToolsPage::updateTool);
	connect(m_list, &QTreeWidget::itemDoubleClicked, this, [this] {
		if (m_start->isEnabled())
			startTool();
	});

	auto* row = new QHBoxLayout;
	m_writeLauncher = new QPushButton(tr("Write launcher script"));
	m_removeLauncher = new QPushButton(tr("Remove launcher"));
	m_applyCfg = new QPushButton(tr("Add to config"));
	m_removeCfg = new QPushButton(tr("Remove from config"));
	m_path = new QPushButton(tr("Add launcher folder to PATH"));
	row->addWidget(m_writeLauncher);
	row->addWidget(m_removeLauncher);
	row->addSpacing(16);
	row->addWidget(m_applyCfg);
	row->addWidget(m_removeCfg);
	row->addStretch();
	row->addWidget(m_path);
	b->addLayout(row);
	page->addStretch();

	connect(rescan, &QPushButton::clicked, this, [this] {
		refresh();
		checkVersions(true);
	});
	connect(test, &QPushButton::clicked, this, &PdToolsPage::testConnection);
	connect(m_list, &QTreeWidget::itemSelectionChanged, this, &PdToolsPage::showSelected);
	connect(m_writeLauncher, &QPushButton::clicked, this, [this] { act("writeLauncher"); });
	connect(m_removeLauncher, &QPushButton::clicked, this, [this] { act("removeLauncher"); });
	connect(m_applyCfg, &QPushButton::clicked, this, [this] { act("applyConfig"); });
	connect(m_removeCfg, &QPushButton::clicked, this, [this] { act("removeConfig"); });
	connect(m_path, &QPushButton::clicked, this, [this] {
		const auto r = QMessageBox::question(
			this, tr("Add to PATH"),
			tr("Add %1 to your user PATH so commands like claude-local work in new terminals?")
				.arg(QDir::toNativeSeparators(PdCodingTools::launcherDir())));
		if (r != QMessageBox::Yes)
			return;
		QString err;
		if (!PdCodingTools::addLauncherDirToPath(&err))
			QMessageBox::warning(this, tr("PATH"), err);
		refresh();
	});
	connect(ctx, &PdAppContext::activeConfigChanged, this, &PdToolsPage::refresh);
	connect(ctx, &PdAppContext::modelsChanged, this, &PdToolsPage::refresh);
	connect(ctx, &PdAppContext::modelSettingsChanged, this, &PdToolsPage::refresh);
	refresh();
}

QString PdToolsPage::switchHint() const {
	if (!PdSettings::loadOnDemand() || !PdSettings::switchModels())
		return {};
	QStringList aliases;
	for (const auto& m : m_ctx->scan.models)
		if (m.kind == PdModelKind::Model && m.missingParts == 0)
			aliases << QStringLiteral("<code>%1</code>").arg(m_ctx->aliasOf(m).toHtmlEscaped());
	if (aliases.size() < 2)
		return {};
	return tr("<br>Switch models from the tool (in Claude Code: <code>/model &lt;alias&gt;</code>): %1")
		.arg(aliases.join(QStringLiteral(" · ")));
}

PdToolEndpoint PdToolsPage::endpoint() const {
	const PdLaunchConfig& c = m_ctx->activeConfig;
	PdToolEndpoint ep;
	ep.baseUrl = c.baseUrl();
	ep.apiKey = c.apiKey;
	ep.model = c.alias;
	ep.displayName = m_ctx->activeModelName;
	ep.ctx = c.ctx;
	ep.webTools = PdSettings::toolsWebSearch();
	if (PdSettings::loadOnDemand() && PdSettings::switchModels())
		for (const auto& m : m_ctx->scan.models) {
			if (m.kind != PdModelKind::Model || m.missingParts > 0 ||
				m.id.compare(c.modelPath, Qt::CaseInsensitive) == 0)
				continue;
			ep.others.append({m_ctx->aliasOf(m), m.summary.name.isEmpty() ? m.displayName : m.summary.name,
							  m_ctx->configFor(m).ctx});
		}
	return ep;
}

QString PdToolsPage::selectedId() const {
	const auto items = m_list->selectedItems();
	return items.isEmpty() ? QString() : items.first()->data(0, Qt::UserRole).toString();
}

void PdToolsPage::refresh() {
	const PdToolEndpoint ep = endpoint();
	QString warn;
	if (ep.model.isEmpty())
		warn = tr("<br><span style='color:%1'>Set an alias on the Configure page; tools need a stable model name.</span>")
				   .arg(PdTheme::colorHex(PdTheme::kWarn));
	else if (ep.ctx < 65536)
		warn = tr("<br><span style='color:%1'>Coding agents send 20–40k tokens of instructions and tools before "
				  "your first message. Use at least 64k context.</span>")
				   .arg(PdTheme::colorHex(PdTheme::kWarn));
	m_endpoint->setText(tr("<b>%1</b> · model <b>%2</b> · context %3 · API key %4%5")
							.arg(ep.baseUrl.toHtmlEscaped(), ep.model.isEmpty() ? tr("(none)") : ep.model.toHtmlEscaped(),
								 PdFormat::contextTokens(ep.ctx),
								 ep.apiKey.isEmpty() ? tr("none") : tr("set"), warn) +
						switchHint());

	QString keep = selectedId();
	if (keep.isEmpty())
		keep = PdSettings::selectedTool();
	m_tools = PdCodingTools::detect(ep);
	std::sort(m_tools.begin(), m_tools.end(), [](const PdToolStatus& a, const PdToolStatus& b) {
		return QString::localeAwareCompare(a.name, b.name) < 0;
	});
	// the sidebar may still name a tool that is not (or no longer) installed: it starts the server only
	if (const QString chosen = PdSettings::selectedTool(); !chosen.isEmpty()) {
		const auto found = std::find_if(m_tools.cbegin(), m_tools.cend(),
										[&](const PdToolStatus& x) { return x.id == chosen; });
		if (found == m_tools.cend() || !found->installed || !found->supportsLauncher) {
			PdSettings::setSelectedTool({});
			emit m_ctx->toolSelectionChanged();
		}
	}
	const QSignalBlocker block(m_list); // no selection churn while rebuilding
	m_list->clear();
	QTreeWidgetItem* pick = nullptr;
	for (const auto& t : m_tools) {
		auto* it = new QTreeWidgetItem(m_list);
		it->setData(0, Qt::UserRole, t.id);
		it->setText(0, t.name);
		it->setIcon(0, PdMakerIcons::toolIcon(t.id));
		it->setText(1, t.installed										   ? QDir::toNativeSeparators(t.exePath)
					   : !PdCodingTools::installSummary(t.id).isEmpty() ? tr("not installed · can install")
					   : t.opensEditor									   ? tr("needs VSCodium: install it first")
																		   : tr("not found"));
		it->setForeground(1, t.installed ? PdTheme::kText : PdTheme::kDim);
		if (!t.supportsConfig)
			it->setText(3, tr("–"));
		else if (t.configured)
			it->setText(3, t.configCurrent ? tr("✔ points here") : tr("⚠ set, but outdated"));
		else
			it->setText(3, tr("not set"));
		it->setForeground(3, t.configCurrent ? PdTheme::kOk : t.configured ? PdTheme::kWarn : PdTheme::kDim);
		it->setText(4, t.opensEditor	   ? tr("opens VSCodium")
					   : t.launcherPresent ? tr("✔ %1").arg(QFileInfo(t.launcherPath).fileName())
										   : tr("–"));
		it->setForeground(4, t.launcherPresent ? PdTheme::kOk : PdTheme::kDim);
		if (t.id == keep)
			pick = it;
	}
	if (!pick && m_list->topLevelItemCount() > 0)
		pick = m_list->topLevelItem(0);
	// current *and* selected: with only a selection, the view makes row 0 current again on focus
	if (pick)
		m_list->setCurrentItem(pick);
	m_path->setEnabled(!PdCodingTools::launcherDirOnPath());
	m_path->setText(PdCodingTools::launcherDirOnPath() ? tr("Launcher folder is on PATH") : tr("Add launcher folder to PATH"));
	showVersions(); // also shows the selection
	checkVersions(false);
}

void PdToolsPage::showSelected() {
	const QString id = selectedId();
	const PdToolStatus* t = nullptr;
	for (const auto& x : m_tools)
		if (x.id == id)
			t = &x;
	const bool any = t != nullptr;
	// the sidebar button starts the chosen tool: only one that is installed and can be started
	if (any && t->installed && t->supportsLauncher && id != PdSettings::selectedTool()) {
		PdSettings::setSelectedTool(id);
		emit m_ctx->toolSelectionChanged();
	}
	m_writeLauncher->setEnabled(any && t->supportsLauncher && !t->opensEditor);
	m_start->setEnabled(any && t->installed && t->supportsLauncher);
	m_start->setText(any && t->opensEditor ? tr("Open in VSCodium") : tr("Start in terminal"));
	m_start->setIcon(any && t->opensEditor ? QIcon() : QIcon(QStringLiteral(":/icons/play.svg")));
	m_start->setVisible(!any || t->installed);
	m_claudeModeRow->setVisible(any && t->id == QLatin1String("claude"));
	const bool canInstall = any && !t->installed && !PdCodingTools::installSummary(t->id).isEmpty();
	m_install->setVisible(any && !t->installed);
	m_install->setEnabled(canInstall && m_installing.isEmpty());
	m_install->setText(!m_installing.isEmpty() && any && m_installing == t->id ? tr("Installing…")
																				: tr("Install %1…").arg(any ? t->name : QString()));
	const QString newer = any ? updateFor(*t) : QString();
	QString notUpdatable;
	const bool updatable = !newer.isEmpty() && PdCodingTools::canUpdate(t->id, t->exePath, &notUpdatable);
	m_update->setVisible(any && t->installed && (!newer.isEmpty() || m_installing == t->id));
	m_update->setEnabled(updatable && m_installing.isEmpty());
	m_update->setText(any && m_installing == t->id && m_installIsUpdate ? tr("Updating…")
																		: tr("Update to %1…").arg(newer));
	if (!updatable && !newer.isEmpty())
		m_update->setToolTip(notUpdatable);
	else
		m_update->setToolTip({});
	m_removeLauncher->setEnabled(any && t->launcherPresent);
	m_applyCfg->setEnabled(any && t->supportsConfig);
	m_removeCfg->setEnabled(any && t->supportsConfig && t->configured);
	if (!t) {
		m_detail->clear();
		m_detailIcon->clear();
		return;
	}
	m_detailIcon->setPixmap(PdMakerIcons::toolPixmap(t->id, 40));
	QString html = QStringLiteral("<b>%1</b>%2<br>").arg(t->name.toHtmlEscaped(),
												   t->installed ? QString() : tr(" — not installed on this PC"));
	html += QStringLiteral("<span style='color:%1'>%2</span><br><br>")
				.arg(PdTheme::colorHex(PdTheme::kDim), t->notes.toHtmlEscaped());
	if (t->installed) {
		html += tr("<b>Version:</b> %1").arg(versionText(*t).toHtmlEscaped());
		if (!newer.isEmpty() && !updatable)
			html += QStringLiteral(" <span style='color:%1'>· %2</span>")
						.arg(PdTheme::colorHex(PdTheme::kDim), notUpdatable.toHtmlEscaped());
		html += QStringLiteral("<br>");
	}
	html += tr("<b>Use:</b> <code>%1</code><br>").arg(t->usage.toHtmlEscaped());
	if (!t->configPath.isEmpty())
		html += tr("<b>Config file:</b> %1<br>").arg(QDir::toNativeSeparators(t->configPath).toHtmlEscaped());
	if (t->supportsLauncher && !t->opensEditor)
		html += tr("<b>Launcher:</b> %1").arg(QDir::toNativeSeparators(t->launcherPath).toHtmlEscaped());
	if (!endpoint().apiKey.isEmpty())
		html += tr("<br><span style='color:%1'>The API key is written in plain text into launchers and configs.</span>")
					.arg(PdTheme::colorHex(PdTheme::kDim));
	m_detail->setText(html);
}

void PdToolsPage::installTool() {
	const QString id = selectedId();
	const QString what = PdCodingTools::installSummary(id);
	if (what.isEmpty() || !m_installing.isEmpty())
		return;
	const QString name = PdCodingTools::toolName(id);
	const auto r = QMessageBox::question(
		this, tr("Install %1").arg(name),
		tr("%1\n\nThis runs in a PowerShell window you can watch, installs for your user account and downloads "
		   "from the internet. Install %2 now?")
			.arg(what, name));
	if (r == QMessageBox::Yes)
		runInstall(id, false);
}

void PdToolsPage::updateTool() {
	const QString id = selectedId();
	const PdToolStatus* t = nullptr;
	for (const auto& x : m_tools)
		if (x.id == id)
			t = &x;
	if (!t || !m_installing.isEmpty())
		return;
	const QString newer = updateFor(*t);
	if (newer.isEmpty() || !PdCodingTools::canUpdate(id, t->exePath))
		return;
	if (replacesFiles(id) && PdCodingTools::isRunning(t->exePath)) {
		QMessageBox::information(this, tr("Update %1").arg(t->name),
								 tr("%1 is running, so its files can't be replaced. Close every %1 window, then "
									"update again.")
									 .arg(t->name));
		return;
	}
	const QString how = id == QLatin1String("claude")	? tr("Runs “claude update”.")
						: id == QLatin1String("continue") ? tr("%1\n\nOpen VSCodium windows use it after a reload.")
																.arg(PdCodingTools::installSummary(id))
														  : tr("%1\n\nClose %2 first: its files are replaced.")
																.arg(PdCodingTools::installSummary(id), t->name);
	const auto r = QMessageBox::question(this, tr("Update %1").arg(t->name),
										 tr("Update %1 from %2 to %3?\n\n%4\n\nThis runs in a PowerShell window you "
											"can watch.")
											 .arg(t->name, m_installed.value(id).version, newer, how));
	if (r == QMessageBox::Yes)
		runInstall(id, true);
}

void PdToolsPage::runInstall(const QString& id, bool update) {
	if (!m_installProc) {
		m_installProc = new QProcess(this);
		connect(m_installProc, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
			const QString id = m_installing;
			const bool wasUpdate = m_installIsUpdate;
			m_installing.clear();
			m_installIsUpdate = false;
			refresh();
			const PdToolStatus* t = nullptr;
			for (const auto& x : m_tools)
				if (x.id == id)
					t = &x;
			const QString name = PdCodingTools::toolName(id);
			const bool ok = t && t->installed && code == 0;
			if (ok)
				m_test->setText(QStringLiteral("<span style='color:%1'>✔ %2</span>")
									.arg(PdTheme::colorHex(PdTheme::kOk),
										 (wasUpdate ? tr("%1 updated.") : tr("%1 installed. Select it and press Start."))
											 .arg(name)
											 .toHtmlEscaped()));
			else
				m_test->setText(tr("<span style='color:%1'>%2 failed for %3 (exit code %4); see its window.</span>")
									.arg(PdTheme::colorHex(PdTheme::kWarn), wasUpdate ? tr("The update") : tr("The install"),
										 name.toHtmlEscaped())
									.arg(code));
			// a start that was waiting for this update goes ahead either way: the old version still works
			if (wasUpdate && m_afterUpdate.id == id) {
				const PendingStart p = m_afterUpdate;
				m_afterUpdate = {};
				if (ok || QMessageBox::question(this, name,
												tr("The update didn't finish. Start the installed version anyway?")) ==
							  QMessageBox::Yes)
					startToolWith(p.mode, p.dir, false);
			}
		});
		connect(m_installProc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
			if (e != QProcess::FailedToStart)
				return;
			m_installing.clear();
			m_afterUpdate = {};
			m_test->setText(tr("<span style='color:%1'>Could not start PowerShell.</span>")
								.arg(PdTheme::colorHex(PdTheme::kError)));
			showSelected();
		});
	}
	QString err;
	m_installing = id;
	m_installIsUpdate = update;
	if (!PdCodingTools::startInstall(id, m_installProc, &err, update)) {
		m_installing.clear();
		m_installIsUpdate = false;
		m_afterUpdate = {};
		QMessageBox::warning(this, PdCodingTools::toolName(id), err);
	}
	showSelected();
}

bool PdToolsPage::replacesFiles(const QString& id) {
	// Claude Code and Grok Build update themselves, and codium installs Continue next to the old version;
	// Paddock's installer replaces the others' files
	return id != QLatin1String("claude") && id != QLatin1String("grok") && id != QLatin1String("continue");
}

QString PdToolsPage::updateFor(const PdToolStatus& t) const {
	const QString have = m_installed.value(t.id).version;
	const QString latest = m_latest.value(t.id);
	return t.installed && !have.isEmpty() && !latest.isEmpty() && PdCodingTools::compareVersions(latest, have) > 0
			   ? latest
			   : QString();
}

QString PdToolsPage::versionText(const PdToolStatus& t) const {
	if (!t.installed)
		return tr("–");
	const Installed v = m_installed.value(t.id);
	if (!v.done)
		return tr("checking…");
	if (v.version.isEmpty())
		return tr("unknown");
	if (const QString newer = updateFor(t); !newer.isEmpty())
		return tr("%1 → %2 available").arg(v.version, newer);
	if (m_latest.contains(t.id))
		return tr("%1 · latest").arg(v.version);
	return v.version;
}

void PdToolsPage::showVersions() {
	for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
		QTreeWidgetItem* it = m_list->topLevelItem(i);
		for (const auto& t : m_tools)
			if (t.id == it->data(0, Qt::UserRole).toString()) {
				it->setText(2, versionText(t));
				it->setForeground(2, !updateFor(t).isEmpty() ? PdTheme::kWarn
									 : m_latest.contains(t.id) && t.installed ? PdTheme::kOk
																			   : PdTheme::kDim);
			}
	}
	showSelected();
}

void PdToolsPage::checkVersions(bool force) {
	// installed: ask each tool once per exe file (a new build has a new time stamp)
	for (const auto& t : m_tools) {
		if (!t.installed) {
			m_installed.remove(t.id);
			continue;
		}
		const QDateTime modified = QFileInfo(t.exePath).lastModified();
		if (!t.version.isEmpty() || t.opensEditor) { // read from its files, not by running it
			m_installed[t.id] = {t.exePath, modified, t.version, true};
			continue;
		}
		const Installed known = m_installed.value(t.id);
		if (known.exe == t.exePath && known.modified == modified)
			continue; // same file, same version (checked, or being checked)
		m_installed[t.id] = {t.exePath, modified, {}, false};
		auto* proc = new QProcess(this);
		proc->setProgram(t.exePath);
		proc->setArguments(PdCodingTools::versionArgs(t.id));
		proc->setProcessChannelMode(QProcess::MergedChannels);
		const QString id = t.id, exe = t.exePath;
		auto done = [this, proc, id, exe] {
			if (m_installed.value(id).exe == exe && !m_installed.value(id).done) {
				m_installed[id].version = PdCodingTools::parseVersion(QString::fromUtf8(proc->readAll()));
				m_installed[id].done = true;
				showVersions();
			}
			proc->deleteLater();
		};
		connect(proc, &QProcess::finished, this, done);
		connect(proc, &QProcess::errorOccurred, this, [proc, done](QProcess::ProcessError e) {
			if (e == QProcess::FailedToStart)
				done();
		});
		QTimer::singleShot(20000, proc, [proc] { proc->kill(); }); // a tool that waits for input
		proc->start();
	}
	// published: at most every 6 hours (GitHub allows 60 unauthenticated requests an hour), or 5 minutes when
	// asked for
	const QDateTime now = QDateTime::currentDateTimeUtc();
	if (m_latestAt.isValid() && m_latestAt.secsTo(now) < (force ? 5 * 60 : 6 * 3600))
		return;
	m_latestAt = now;
	if (!m_net)
		m_net = new QNetworkAccessManager(this);
	for (const auto& t : m_tools) {
		const QString url = PdCodingTools::latestVersionUrl(t.id);
		if (!t.installed || url.isEmpty())
			continue;
		QNetworkRequest req{QUrl(url)};
		req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Paddock"));
		req.setTransferTimeout(15000);
		QNetworkReply* reply = m_net->get(req);
		connect(reply, &QNetworkReply::finished, this, [this, reply, id = t.id] {
			reply->deleteLater();
			if (reply->error() != QNetworkReply::NoError)
				return; // offline or rate-limited: the column just shows the installed version
			const QString v = PdCodingTools::parseLatestVersion(id, reply->readAll());
			if (!v.isEmpty()) {
				m_latest[id] = v;
				showVersions();
			}
		});
	}
}

bool PdToolsPage::chooseStart(QWidget* parent, const QString& id, PdSession* mode, QString* dir) {
	*mode = PdSession::New;
	const QString name = PdCodingTools::toolName(id);
	QDialog dlg(parent);
	dlg.setWindowTitle(tr("Start %1").arg(name));
	dlg.setWindowIcon(PdMakerIcons::toolIcon(id, 32));
	dlg.setMinimumWidth(560);
	auto* v = new QVBoxLayout(&dlg);
	v->setSpacing(10);
	v->addWidget(new QLabel(tr("<b>Project folder</b> · %1 starts here and works on the files in it").arg(name)));
	auto* row = new QHBoxLayout;
	auto* folder = new QComboBox;
	folder->setEditable(true);
	folder->setInsertPolicy(QComboBox::NoInsert);
	for (const auto& d : PdSettings::recentProjects())
		folder->addItem(QDir::toNativeSeparators(d));
	if (folder->count() == 0)
		folder->addItem(QDir::toNativeSeparators(QDir::homePath()));
	folder->setCurrentIndex(0);
	folder->setToolTip(tr("Type a new folder name or path to create it; a bare name goes next to your last project."));
	auto* browse = new QPushButton(tr("Browse…"));
	row->addWidget(folder, 1);
	row->addWidget(browse);
	v->addLayout(row);
	connect(browse, &QPushButton::clicked, &dlg, [&] {
		const QString d = QFileDialog::getExistingDirectory(&dlg, tr("Project folder"), folder->currentText());
		if (!d.isEmpty())
			folder->setCurrentText(QDir::toNativeSeparators(d));
	});

	const auto modes = PdCodingTools::sessionModes(id);
	QString note = modes.size() > 1 ? tr("Sessions are kept per folder: “Continue last” picks up the most recent one "
										 "in this folder.")
									: QString();
	const QString hint = PdCodingTools::sessionHint(id);
	if (!hint.isEmpty())
		note += (note.isEmpty() ? QString() : QStringLiteral(" ")) + hint;
	if (!note.isEmpty()) {
		auto* n = new QLabel(note);
		n->setWordWrap(true);
		n->setStyleSheet(QStringLiteral("color:%1").arg(PdTheme::colorHex(PdTheme::kDim)));
		v->addWidget(n);
	}

	auto* buttons = new QHBoxLayout;
	buttons->addStretch();
	PdSession chosen = PdSession::New;
	QList<QPushButton*> resumeButtons; // Continue last / Pick a session: only with a conversation to go back to
	auto addMode = [&](PdSession m, const QString& text, bool primary) {
		auto* b = new QPushButton(text);
		if (m != PdSession::New)
			resumeButtons << b;
		if (primary) {
			b->setObjectName("primary");
			b->setIcon(QIcon(QStringLiteral(":/icons/play.svg")));
			b->setIconSize(QSize(16, 16));
			b->setDefault(true);
		}
		buttons->addWidget(b);
		connect(b, &QPushButton::clicked, &dlg, [&, m] {
			QString d = QDir::fromNativeSeparators(folder->currentText().trimmed());
			if (d.isEmpty())
				return;
			if (QDir::isRelativePath(d)) {
				// a bare name: next to the most recent project (its parent folder), else in the home folder
				const QStringList recent = PdSettings::recentProjects();
				const QString base = !recent.isEmpty() && QFileInfo(recent.first()).isDir()
										 ? QFileInfo(recent.first()).absolutePath()
										 : QDir::homePath();
				d = QDir(base).absoluteFilePath(d);
			}
			d = QDir::cleanPath(d);
			const QFileInfo fi(d);
			if (fi.exists() && !fi.isDir()) {
				QMessageBox::warning(&dlg, tr("Project folder"),
									 tr("This is a file, not a folder:\n%1").arg(QDir::toNativeSeparators(d)));
				return;
			}
			if (!fi.exists()) {
				if (QMessageBox::question(&dlg, tr("Project folder"),
										  tr("Create the folder\n%1?").arg(QDir::toNativeSeparators(d)),
										  QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) != QMessageBox::Yes)
					return;
				if (!QDir().mkpath(d)) {
					QMessageBox::warning(&dlg, tr("Project folder"),
										 tr("Couldn't create the folder:\n%1").arg(QDir::toNativeSeparators(d)));
					return;
				}
			}
			chosen = m;
			*dir = d;
			dlg.accept();
		});
	};
	addMode(PdSession::New, tr("New session"), true);
	if (modes.contains(PdSession::Continue))
		addMode(PdSession::Continue, tr("Continue last"), false);
	if (modes.contains(PdSession::Pick))
		addMode(PdSession::Pick, tr("Pick a session…"), false);
	auto* cancel = new QPushButton(tr("Cancel"));
	connect(cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
	buttons->addWidget(cancel);
	v->addLayout(buttons);
	auto checkSessions = [&, id, name] {
		const QString d = QDir::fromNativeSeparators(folder->currentText().trimmed());
		const int has = PdCodingTools::hasSessions(id, QDir::isRelativePath(d) ? QString() : d);
		for (auto* b : resumeButtons) {
			b->setEnabled(has != 0);
			b->setToolTip(has == 0 ? tr("%1 has no earlier conversation in this folder.").arg(name) : QString());
		}
	};
	connect(folder, &QComboBox::currentTextChanged, &dlg, checkSessions);
	checkSessions();
	if (dlg.exec() != QDialog::Accepted)
		return false;
	*mode = chosen;
	return true;
}

void PdToolsPage::startTool() {
	startToolWith(PdSession::New, {}, true);
}

void PdToolsPage::startToolWith(PdSession mode, QString dir, bool ask) {
	const QString id = selectedId();
	const PdToolStatus* t = nullptr;
	for (const auto& x : m_tools)
		if (x.id == id)
			t = &x;
	if (!t)
		return;
	const PdToolEndpoint ep = endpoint();
	if (ep.model.isEmpty()) {
		QMessageBox::information(this, t->name, tr("Set a model alias on the Configure page first; the tool needs a "
												   "stable model name."));
		return;
	}
	bool startServerFirst = false;
	if (!m_ctx->server->isActive() && !(m_ctx->gateway->isListening() && m_ctx->gateway->armed())) {
		QMessageBox box(QMessageBox::Question, t->name,
						tr("No model is running yet, so %1 would have nothing to talk to.").arg(t->name),
						QMessageBox::NoButton, this);
		auto* both = box.addButton(tr("Start model, then %1").arg(t->name), QMessageBox::AcceptRole);
		auto* anyway = box.addButton((t->opensEditor ? tr("Open %1 anyway") : tr("Start %1 anyway")).arg(t->name), QMessageBox::DestructiveRole);
		box.addButton(QMessageBox::Cancel);
		box.setDefaultButton(both);
		box.setInformativeText(tr("The model starts with the settings on the Configure page, and %1 opens as soon as "
								  "it is ready.")
								   .arg(t->name));
		box.exec();
		if (box.clickedButton() == both)
			startServerFirst = true;
		else if (box.clickedButton() != anyway)
			return;
	}
	// Codex reads the endpoint from a "paddock" profile in its config (other profiles stay untouched)
	if (id == QLatin1String("codex") && !t->configCurrent) {
		const auto r = QMessageBox::question(
			this, t->name,
			tr("Codex needs a \"paddock\" profile in %1 to reach the local model. Your default profile is not "
			   "changed. Add it?")
				.arg(QDir::toNativeSeparators(t->configPath)));
		if (r != QMessageBox::Yes)
			return;
		QString err;
		if (!PdCodingTools::applyConfig(id, ep, &err)) {
			QMessageBox::warning(this, t->name, err);
			return;
		}
	}
	// a folder chosen before the server started may be gone by now: ask again instead of failing
	if ((ask || !QFileInfo(dir).isDir()) && !chooseStart(this, id, &mode, &dir))
		return;
	// with the model still loading, the tool opens once it is ready (see the stateChanged handler)
	if (startServerFirst || m_ctx->server->state() == PdServerProcess::State::Starting) {
		m_afterServer = {id, mode, dir};
		if (startServerFirst) {
			emit m_ctx->requestServerStart();
			if (!m_ctx->server->isActive()) { // stopped by a pre-flight check
				m_afterServer = {};
				return;
			}
		}
		m_test->setText(QStringLiteral("<span style='color:%1'>%2</span>")
							.arg(PdTheme::colorHex(PdTheme::kDim),
								 tr("Loading the model; %1 opens when it is ready.").arg(t->name).toHtmlEscaped()));
		return;
	}
	// a newer version: offer to update first, once per version
	const QString newer = updateFor(*t);
	// (not while another window runs it: its files can't be replaced then)
	if (!newer.isEmpty() && m_installing.isEmpty() && PdCodingTools::canUpdate(id, t->exePath) &&
		PdSettings::skippedToolUpdate(id) != newer && !(replacesFiles(id) && PdCodingTools::isRunning(t->exePath))) {
		QMessageBox box(QMessageBox::Question, t->name,
						tr("%1 %2 is available (you have %3). Update before starting?")
							.arg(t->name, newer, m_installed.value(id).version),
						QMessageBox::NoButton, this);
		auto* upd = box.addButton(tr("Update, then start"), QMessageBox::AcceptRole);
		auto* skip = box.addButton(tr("Start without updating"), QMessageBox::DestructiveRole);
		box.addButton(QMessageBox::Cancel);
		box.setDefaultButton(upd);
		box.setInformativeText(tr("“Start without updating” won't ask again until a newer version than %1 comes out.")
								   .arg(newer));
		box.exec();
		if (box.clickedButton() == upd) {
			m_afterUpdate = {id, mode, dir};
			runInstall(id, true); // starts the tool when the update window finishes
			return;
		}
		if (box.clickedButton() != skip)
			return;
		PdSettings::setSkippedToolUpdate(id, newer);
	}
	QString err;
	if (!PdCodingTools::startInTerminal(id, ep, dir, &err, mode)) {
		QMessageBox::warning(this, t->name, err);
		return;
	}
	PdSettings::addRecentProject(dir);
	refresh();
}

void PdToolsPage::act(const QString& action) {
	const QString id = selectedId();
	if (id.isEmpty())
		return;
	const PdToolEndpoint ep = endpoint();
	QString err;
	bool ok = true;
	if (action == "applyConfig") {
		if (id == "claude") {
			const auto r = QMessageBox::warning(
				this, tr("Change Claude Code's global settings?"),
				tr("This adds ANTHROPIC_BASE_URL and model variables to ~/.claude/settings.json. Every Claude Code "
				   "session, including ones you use with your Anthropic account, will talk to the local model "
				   "until you remove it here.\n\nThe launcher script (claude-local) avoids that. Continue anyway?"),
				QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
			if (r != QMessageBox::Yes)
				return;
		}
		ok = PdCodingTools::applyConfig(id, ep, &err);
	} else if (action == "removeConfig") {
		ok = PdCodingTools::removeConfig(id, &err);
	} else if (action == "writeLauncher") {
		ok = PdCodingTools::writeLauncher(id, ep, &err);
	} else if (action == "removeLauncher") {
		ok = PdCodingTools::removeLauncher(id, &err);
	}
	if (!ok)
		QMessageBox::warning(this, tr("Coding tools"), err);
	refresh();
}

void PdToolsPage::testConnection() {
	const PdToolEndpoint ep = endpoint();
	m_test->setText(tr("Connecting…"));
	auto* net = new QNetworkAccessManager(this);
	QNetworkRequest req(QUrl(ep.baseUrl + "/v1/models"));
	req.setTransferTimeout(4000);
	if (!ep.apiKey.isEmpty())
		req.setRawHeader("Authorization", "Bearer " + ep.apiKey.toUtf8());
	QNetworkReply* reply = net->get(req);
	connect(reply, &QNetworkReply::finished, this, [this, reply, net] {
		reply->deleteLater();
		net->deleteLater();
		const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (reply->error() != QNetworkReply::NoError) {
			m_test->setText(QStringLiteral("<span style='color:%1'>✖ %2</span>")
								.arg(PdTheme::colorHex(PdTheme::kError),
									 http == 401 ? tr("API key rejected") : reply->errorString().toHtmlEscaped()));
			return;
		}
		QStringList ids;
		for (const auto& v : QJsonDocument::fromJson(reply->readAll()).object().value("data").toArray())
			ids << v.toObject().value("id").toString();
		m_test->setText(QStringLiteral("<span style='color:%1'>✔ %2</span>")
							.arg(PdTheme::colorHex(PdTheme::kOk),
								 tr("Server answers; models: %1").arg(ids.join(", ").toHtmlEscaped())));
	});
}
