#include "ui/PdToolsPage.h"
#include "core/PdServerProcess.h"
#include <QIcon>
#include <QSignalBlocker>
#include <QLineEdit>
#include <QComboBox>
#include <QFileDialog>

#include "core/PdFormat.h"
#include "core/PdSettings.h"
#include "ui/PdAppContext.h"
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
	page->addWidget(PdTheme::card(tr("Endpoint"), this, &b, tr("taken from the Launch page")));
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

	m_list = new QTreeWidget;
	m_list->setHeaderLabels({tr("Tool"), tr("Installed"), tr("Config"), tr("Launcher")});
	m_list->setRootIsDecorated(false);
	PdTheme::resizableColumns(m_list);
	m_list->setMinimumHeight(170);
	page->addWidget(m_list);

	page->addWidget(PdTheme::card(tr("Details"), this, &b));
	m_detail = new QLabel;
	m_detail->setTextFormat(Qt::RichText);
	m_detail->setWordWrap(true);
	m_detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
	b->addWidget(m_detail);
	auto* srow = new QHBoxLayout;
	m_start = new QPushButton(tr("Start in terminal"));
	m_start->setIcon(QIcon(QStringLiteral(":/icons/play.svg")));
	m_start->setIconSize(QSize(16, 16));
	m_start->setObjectName("primary");
	m_start->setMinimumWidth(170);
	m_install = new QPushButton(tr("Install…"));
	m_install->setObjectName("primary");
	m_install->setMinimumWidth(170);
	srow->addWidget(m_start);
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

	connect(rescan, &QPushButton::clicked, this, &PdToolsPage::refresh);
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
	refresh();
}

PdToolEndpoint PdToolsPage::endpoint() const {
	const PdLaunchConfig& c = m_ctx->activeConfig;
	PdToolEndpoint ep;
	ep.baseUrl = c.baseUrl();
	ep.apiKey = c.apiKey;
	ep.model = c.alias;
	ep.displayName = m_ctx->activeModelName;
	ep.ctx = c.ctx;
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
		warn = tr("<br><span style='color:%1'>Set an alias on the Launch page; tools need a stable model name.</span>")
				   .arg(PdTheme::colorHex(PdTheme::kWarn));
	else if (ep.ctx < 65536)
		warn = tr("<br><span style='color:%1'>Coding agents send 20–40k tokens of instructions and tools before "
				  "your first message. Use at least 64k context.</span>")
				   .arg(PdTheme::colorHex(PdTheme::kWarn));
	m_endpoint->setText(tr("<b>%1</b> · model <b>%2</b> · context %3 · API key %4%5")
							.arg(ep.baseUrl.toHtmlEscaped(), ep.model.isEmpty() ? tr("(none)") : ep.model.toHtmlEscaped(),
								 PdFormat::contextTokens(ep.ctx),
								 ep.apiKey.isEmpty() ? tr("none") : tr("set"), warn));

	QString keep = selectedId();
	if (keep.isEmpty())
		keep = PdSettings::selectedTool();
	m_tools = PdCodingTools::detect(ep);
	const QSignalBlocker block(m_list); // no selection churn while rebuilding
	m_list->clear();
	QTreeWidgetItem* pick = nullptr;
	for (const auto& t : m_tools) {
		auto* it = new QTreeWidgetItem(m_list);
		it->setData(0, Qt::UserRole, t.id);
		it->setText(0, t.name);
		it->setText(1, t.installed ? QDir::toNativeSeparators(t.exePath)
								   : PdCodingTools::installSummary(t.id).isEmpty() ? tr("not found")
																				   : tr("not installed · can install"));
		it->setForeground(1, t.installed ? PdTheme::kText : PdTheme::kDim);
		if (!t.supportsConfig)
			it->setText(2, tr("–"));
		else if (t.configured)
			it->setText(2, t.configCurrent ? tr("✔ points here") : tr("⚠ set, but outdated"));
		else
			it->setText(2, tr("not set"));
		it->setForeground(2, t.configCurrent ? PdTheme::kOk : t.configured ? PdTheme::kWarn : PdTheme::kDim);
		it->setText(3, t.launcherPresent ? tr("✔ %1").arg(QFileInfo(t.launcherPath).fileName()) : tr("–"));
		it->setForeground(3, t.launcherPresent ? PdTheme::kOk : PdTheme::kDim);
		if (t.id == keep)
			pick = it;
	}
	PdTheme::fitColumns(m_list);
	if (!pick && m_list->topLevelItemCount() > 0)
		pick = m_list->topLevelItem(0);
	// current *and* selected: with only a selection, the view makes row 0 current again on focus
	if (pick)
		m_list->setCurrentItem(pick);
	m_path->setEnabled(!PdCodingTools::launcherDirOnPath());
	m_path->setText(PdCodingTools::launcherDirOnPath() ? tr("Launcher folder is on PATH") : tr("Add launcher folder to PATH"));
	showSelected();
}

void PdToolsPage::showSelected() {
	const QString id = selectedId();
	if (!id.isEmpty() && id != PdSettings::selectedTool()) {
		PdSettings::setSelectedTool(id);
		emit m_ctx->toolSelectionChanged();
	}
	const PdToolStatus* t = nullptr;
	for (const auto& x : m_tools)
		if (x.id == id)
			t = &x;
	const bool any = t != nullptr;
	m_writeLauncher->setEnabled(any && t->supportsLauncher);
	m_start->setEnabled(any && t->installed && t->supportsLauncher);
	m_start->setVisible(!any || t->installed);
	m_claudeModeRow->setVisible(any && t->id == QLatin1String("claude"));
	const bool canInstall = any && !t->installed && !PdCodingTools::installSummary(t->id).isEmpty();
	m_install->setVisible(any && !t->installed);
	m_install->setEnabled(canInstall && m_installing.isEmpty());
	m_install->setText(!m_installing.isEmpty() && any && m_installing == t->id ? tr("Installing…")
																				: tr("Install %1…").arg(any ? t->name : QString()));
	m_removeLauncher->setEnabled(any && t->launcherPresent);
	m_applyCfg->setEnabled(any && t->supportsConfig);
	m_removeCfg->setEnabled(any && t->supportsConfig && t->configured);
	if (!t) {
		m_detail->clear();
		return;
	}
	QString html = QStringLiteral("<b>%1</b>%2<br>").arg(t->name.toHtmlEscaped(),
												   t->installed ? QString() : tr(" — not installed on this PC"));
	html += QStringLiteral("<span style='color:%1'>%2</span><br><br>")
				.arg(PdTheme::colorHex(PdTheme::kDim), t->notes.toHtmlEscaped());
	html += tr("<b>Use:</b> <code>%1</code><br>").arg(t->usage.toHtmlEscaped());
	if (!t->configPath.isEmpty())
		html += tr("<b>Config file:</b> %1<br>").arg(QDir::toNativeSeparators(t->configPath).toHtmlEscaped());
	if (t->supportsLauncher)
		html += tr("<b>Launcher:</b> %1").arg(QDir::toNativeSeparators(t->launcherPath).toHtmlEscaped());
	if (!endpoint().apiKey.isEmpty())
		html += tr("<br><span style='color:%1'>The API key is written in plain text into launchers and configs.</span>")
					.arg(PdTheme::colorHex(PdTheme::kDim));
	m_detail->setText(html);
}

void PdToolsPage::installTool() {
	const QString id = selectedId();
	QString name = id;
	for (const auto& x : m_tools)
		if (x.id == id)
			name = x.name;
	const QString what = PdCodingTools::installSummary(id);
	if (what.isEmpty() || !m_installing.isEmpty())
		return;
	const auto r = QMessageBox::question(
		this, tr("Install %1").arg(name),
		tr("%1\n\nThis runs in a PowerShell window you can watch, installs for your user account and downloads "
		   "from the internet. Install %2 now?")
			.arg(what, name));
	if (r != QMessageBox::Yes)
		return;
	if (!m_installProc) {
		m_installProc = new QProcess(this);
		connect(m_installProc, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
			const QString id = m_installing;
			m_installing.clear();
			refresh();
			bool found = false;
			QString name = id;
			for (const auto& x : m_tools)
				if (x.id == id) {
					found = x.installed;
					name = x.name;
				}
			if (found)
				m_test->setText(tr("<span style='color:%1'>✔ %2 installed. Select it and press Start.</span>")
									.arg(PdTheme::colorHex(PdTheme::kOk), name.toHtmlEscaped()));
			else
				m_test->setText(tr("<span style='color:%1'>%2 was not found after the install (exit code %3); "
								   "see the install window.</span>")
									.arg(PdTheme::colorHex(PdTheme::kWarn), name.toHtmlEscaped())
									.arg(code));
		});
		connect(m_installProc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
			if (e != QProcess::FailedToStart)
				return;
			m_installing.clear();
			m_test->setText(tr("<span style='color:%1'>Could not start PowerShell.</span>")
								.arg(PdTheme::colorHex(PdTheme::kError)));
			showSelected();
		});
	}
	QString err;
	m_installing = id;
	if (!PdCodingTools::startInstall(id, m_installProc, &err)) {
		m_installing.clear();
		QMessageBox::warning(this, tr("Install %1").arg(name), err);
	}
	showSelected();
}

bool PdToolsPage::chooseStart(QWidget* parent, const QString& id, PdSession* mode, QString* dir) {
	*mode = PdSession::New;
	const QString name = PdCodingTools::toolName(id);
	QDialog dlg(parent);
	dlg.setWindowTitle(tr("Start %1").arg(name));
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
	auto addMode = [&](PdSession m, const QString& text, bool primary) {
		auto* b = new QPushButton(text);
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
		QMessageBox::information(this, t->name, tr("Set a model alias on the Launch page first; the tool needs a "
												   "stable model name."));
		return;
	}
	if (!m_ctx->server->isActive()) {
		const auto r = QMessageBox::question(
			this, t->name,
			tr("llama-server isn't running, so %1 can't reach the model until you start it on the Launch page.\n\n"
			   "Open %1 anyway?")
				.arg(t->name));
		if (r != QMessageBox::Yes)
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
	if (ask && !chooseStart(this, id, &mode, &dir))
		return;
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
