#include "ui/PdWebActivity.h"

#include "core/PdFormat.h"
#include "ui/PdTheme.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QSplitter>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <memory>

namespace {

enum Col { ColTime, ColTool, ColSite, ColAsked, ColResult };

QString dimmed(const QString& t) {
	return QStringLiteral("<span style='color:%1'>%2</span>").arg(PdTheme::colorHex(PdTheme::kDim), t);
}

// "www.example.com" -> "example.com": the entry a rule from the log or a question adds
QString ruleFor(const QString& host) {
	QString h = host.toLower();
	if (h.startsWith(QLatin1String("www.")) && h.count('.') >= 2)
		h = h.mid(4);
	return h;
}

} // namespace

// ---- the activity window ----

PdWebActivityDialog::PdWebActivityDialog(QWidget* parent) : QDialog(parent) {
	setWindowTitle(tr("Web activity"));
	resize(980, 680);
	auto* v = new QVBoxLayout(this);
	v->setContentsMargins(18, 16, 18, 14);
	v->setSpacing(10);

	auto* intro = new QLabel(
		tr("With <b>Web access</b> on, Llama Chat can search the web and read pages, and only through Paddock: "
		   "the model itself has no network access. Searches go to DuckDuckGo; pages are read from the sites "
		   "below. Your PC and local network can never be reached. Every request is listed here."));
	intro->setWordWrap(true);
	v->addWidget(intro);

	auto* split = new QSplitter(Qt::Vertical);
	v->addWidget(split, 1);

	// rules
	auto* rules = new QGroupBox(tr("Rules"));
	auto* rg = new QGridLayout(rules);
	rg->setHorizontalSpacing(12);
	auto* uRow = new QHBoxLayout;
	uRow->addWidget(new QLabel(tr("Sites on neither list:")));
	m_unknown = new QComboBox;
	m_unknown->addItem(tr("Allowed"), int(PdWebPolicy::Unknown::Allow));
	m_unknown->addItem(tr("Ask me first"), int(PdWebPolicy::Unknown::Ask));
	m_unknown->addItem(tr("Blocked (only allowed sites)"), int(PdWebPolicy::Unknown::Block));
	m_unknown->setToolTip(tr("Ask me first: a small window asks you about each new site while the chat waits "
							 "(up to 45 seconds). Without an answer the site is blocked."));
	uRow->addWidget(m_unknown);
	uRow->addSpacing(18);
	m_searches = new QCheckBox(tr("Allow web searches (sent to DuckDuckGo)"));
	uRow->addWidget(m_searches);
	uRow->addStretch();
	rg->addLayout(uRow, 0, 0, 1, 2);

	auto listBox = [](const QString& title) {
		auto* l = new QListWidget;
		l->setSelectionMode(QAbstractItemView::ExtendedSelection);
		l->setToolTip(title);
		return l;
	};
	m_allowed = listBox(tr("Always allowed"));
	m_blocked = listBox(tr("Always blocked"));
	auto* aLabel = new QLabel(tr("Always allowed"));
	auto* bLabel = new QLabel(tr("Always blocked"));
	rg->addWidget(aLabel, 1, 0);
	rg->addWidget(bLabel, 1, 1);
	rg->addWidget(m_allowed, 2, 0);
	rg->addWidget(m_blocked, 2, 1);

	auto* eRow = new QHBoxLayout;
	m_entry = new QLineEdit;
	m_entry->setPlaceholderText(tr("example.com (includes its subdomains), or an ending like cn for a whole country"));
	auto* addAllow = new QPushButton(tr("Allow"));
	auto* addBlock = new QPushButton(tr("Block"));
	m_remove = new QPushButton(tr("Remove selected"));
	eRow->addWidget(m_entry, 1);
	eRow->addWidget(addAllow);
	eRow->addWidget(addBlock);
	eRow->addSpacing(12);
	eRow->addWidget(m_remove);
	rg->addLayout(eRow, 3, 0, 1, 2);
	auto* note = new QLabel(dimmed(
		tr("The most specific entry wins, so you can block example.com and still allow docs.example.com. Rules "
		   "go by name, not by where a server stands: to be sure what is reached, block sites on neither list.")));
	note->setWordWrap(true);
	rg->addWidget(note, 4, 0, 1, 2);
	split->addWidget(rules);

	// activity
	auto* act = new QGroupBox(tr("Activity"));
	auto* av = new QVBoxLayout(act);
	m_log = new QTreeWidget;
	m_log->setHeaderLabels({tr("Time"), tr("Tool"), tr("Site"), tr("Search or address"), tr("Result")});
	m_log->setRootIsDecorated(false);
	m_log->setUniformRowHeights(true);
	m_log->setAlternatingRowColors(true);
	m_log->setSelectionMode(QAbstractItemView::ExtendedSelection);
	m_log->header()->setStretchLastSection(true);
	av->addWidget(m_log, 1);
	auto* lRow = new QHBoxLayout;
	m_summary = new QLabel;
	lRow->addWidget(m_summary, 1);
	m_allowSite = new QPushButton(tr("Always allow site"));
	m_blockSite = new QPushButton(tr("Always block site"));
	m_blockSite->setObjectName(QStringLiteral("danger"));
	auto* clear = new QPushButton(tr("Clear log"));
	lRow->addWidget(m_allowSite);
	lRow->addWidget(m_blockSite);
	lRow->addSpacing(12);
	lRow->addWidget(clear);
	av->addLayout(lRow);
	split->addWidget(act);
	split->setStretchFactor(0, 2);
	split->setStretchFactor(1, 3);

	auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
	v->addWidget(buttons);

	connect(m_unknown, &QComboBox::currentIndexChanged, this, [this] {
		m_policy.unknown = PdWebPolicy::Unknown(m_unknown->currentData().toInt());
		saveRules();
	});
	connect(m_searches, &QCheckBox::toggled, this, [this](bool on) {
		m_policy.searches = on;
		saveRules();
	});
	connect(addAllow, &QPushButton::clicked, this, [this] { addEntry(true); });
	connect(addBlock, &QPushButton::clicked, this, [this] { addEntry(false); });
	connect(m_entry, &QLineEdit::returnPressed, this, [this] { addEntry(false); });
	connect(m_remove, &QPushButton::clicked, this, [this] {
		for (auto* it : m_allowed->selectedItems())
			m_policy.allowed.removeAll(it->text());
		for (auto* it : m_blocked->selectedItems())
			m_policy.blocked.removeAll(it->text());
		saveRules();
		loadRules();
	});
	for (auto* l : {m_allowed, m_blocked})
		connect(l, &QListWidget::itemSelectionChanged, this, &PdWebActivityDialog::updateButtons);
	connect(m_log, &QTreeWidget::itemSelectionChanged, this, &PdWebActivityDialog::updateButtons);
	connect(m_allowSite, &QPushButton::clicked, this, [this] { ruleForSelected(true); });
	connect(m_blockSite, &QPushButton::clicked, this, [this] { ruleForSelected(false); });
	connect(clear, &QPushButton::clicked, this, &PdWebActivityDialog::clearLog);

	// the log grows from another process; a cheap size check once a second while open
	m_poll = new QTimer(this);
	m_poll->setInterval(1000);
	connect(m_poll, &QTimer::timeout, this, [this] { readLog(false); });
	updateButtons();
}

void PdWebActivityDialog::showEvent(QShowEvent* e) {
	QDialog::showEvent(e);
	loadRules();
	PdWebActivity::trim();
	readLog(true);
	m_poll->start();
}

void PdWebActivityDialog::hideEvent(QHideEvent* e) {
	m_poll->stop();
	QDialog::hideEvent(e);
}

void PdWebActivityDialog::loadRules() {
	m_policy = PdWebPolicy::load();
	const QSignalBlocker b1(m_unknown), b2(m_searches);
	m_unknown->setCurrentIndex(std::max(0, m_unknown->findData(int(m_policy.unknown))));
	m_searches->setChecked(m_policy.searches);
	m_allowed->clear();
	m_blocked->clear();
	QStringList a = m_policy.allowed, b = m_policy.blocked;
	a.sort();
	b.sort();
	m_allowed->addItems(a);
	m_blocked->addItems(b);
	updateButtons();
}

void PdWebActivityDialog::saveRules() {
	QString err;
	if (!m_policy.save(&err))
		QMessageBox::warning(this, tr("Web activity"), tr("Could not save the rules: %1").arg(err));
}

void PdWebActivityDialog::addEntry(bool allow) {
	const QString n = PdWebPolicy::normalize(m_entry->text());
	if (n.isEmpty()) {
		if (!m_entry->text().trimmed().isEmpty())
			QMessageBox::information(this, tr("Web activity"),
									 tr("“%1” isn't a site name. Use something like example.com, or cn for a "
										"country ending.")
										 .arg(m_entry->text().trimmed()));
		return;
	}
	m_policy = PdWebPolicy::load(); // the ask window may have added rules meanwhile
	allow ? m_policy.allow(n) : m_policy.block(n);
	saveRules();
	m_entry->clear();
	loadRules();
}

void PdWebActivityDialog::ruleForSelected(bool allow) {
	m_policy = PdWebPolicy::load();
	for (auto* it : m_log->selectedItems()) {
		const QString host = it->text(ColSite);
		if (!host.isEmpty() && it->text(ColTool) != tr("search"))
			allow ? m_policy.allow(ruleFor(host)) : m_policy.block(ruleFor(host));
	}
	saveRules();
	loadRules();
}

void PdWebActivityDialog::readLog(bool fromStart) {
	QFile f(PdWebActivity::logPath());
	if (fromStart) {
		m_log->clear();
		m_logPos = 0;
		std::fill(std::begin(m_counts), std::end(m_counts), 0);
	}
	if (!f.exists()) {
		m_summary->setText(dimmed(tr("Nothing yet. Tick Web access on the Launch page and ask Llama Chat "
											  "something that needs the web.")));
		return;
	}
	if (f.size() < m_logPos) // cleared or trimmed by someone else
		return readLog(true);
	if (f.size() == m_logPos || !f.open(QIODevice::ReadOnly))
		return;
	f.seek(m_logPos);
	const QByteArray chunk = f.readAll();
	const qsizetype end = chunk.lastIndexOf('\n'); // a line being written is read next time
	if (end < 0)
		return;
	m_logPos += end + 1;
	const bool atBottom = m_log->verticalScrollBar()->value() >= m_log->verticalScrollBar()->maximum() - 2;
	for (const QByteArray& line : chunk.left(end).split('\n')) {
		const QJsonObject o = QJsonDocument::fromJson(line).object();
		if (o.isEmpty())
			continue;
		const QString result = o.value("result").toString();
		const QString why = o.value("why").toString();
		const qint64 bytes = qint64(o.value("bytes").toDouble());
		QString shown;
		QColor color;
		if (result == QLatin1String("ok")) {
			m_counts[0]++;
			color = PdTheme::kOk;
			QStringList parts;
			if (bytes > 0)
				parts << PdFormat::bytes(double(bytes));
			if (!why.isEmpty())
				parts << why;
			shown = "✓ " + (parts.isEmpty() ? tr("ok") : parts.join(QStringLiteral(" · ")));
		} else if (result == QLatin1String("blocked")) {
			m_counts[1]++;
			color = PdTheme::kError;
			shown = "⛔ " + tr("blocked: %1").arg(why);
		} else {
			m_counts[2]++;
			color = PdTheme::kWarn;
			shown = "⚠ " + tr("failed: %1").arg(why);
		}
		const QDateTime t = QDateTime::fromString(o.value("t").toString(), Qt::ISODate);
		const bool today = t.date() == QDate::currentDate();
		auto* it = new QTreeWidgetItem(m_log);
		it->setText(ColTime, t.toString(today ? QStringLiteral("HH:mm:ss") : QStringLiteral("yyyy-MM-dd HH:mm")));
		it->setText(ColTool, o.value("tool").toString() == QLatin1String("search") ? tr("search") : tr("read page"));
		it->setText(ColSite, o.value("host").toString());
		it->setText(ColAsked, o.value("asked").toString());
		it->setToolTip(ColAsked, o.value("asked").toString());
		it->setText(ColResult, shown);
		it->setToolTip(ColResult, shown);
		it->setForeground(ColResult, color);
	}
	PdTheme::fitColumns(m_log);
	if (m_log->columnWidth(ColAsked) > 420)
		m_log->setColumnWidth(ColAsked, 420);
	if (atBottom || fromStart)
		m_log->scrollToBottom();
	m_summary->setText(tr("%1 allowed · %2 blocked · %3 failed").arg(m_counts[0]).arg(m_counts[1]).arg(m_counts[2]));
}

void PdWebActivityDialog::clearLog() {
	QFile::remove(PdWebActivity::logPath());
	readLog(true);
}

void PdWebActivityDialog::updateButtons() {
	m_remove->setEnabled(!m_allowed->selectedItems().isEmpty() || !m_blocked->selectedItems().isEmpty());
	bool site = false;
	for (auto* it : m_log->selectedItems())
		site |= it->text(ColTool) != tr("search");
	m_allowSite->setEnabled(site);
	m_blockSite->setEnabled(site);
}

// ---- the question ----

PdWebAsk::PdWebAsk(QWidget* window) : QObject(window), m_window(window), m_server(new QLocalServer(this)) {
	m_server->setSocketOptions(QLocalServer::UserAccessOption); // only this Windows user
	QLocalServer::removeServer(PdWebActivity::askServerName());
	m_server->listen(PdWebActivity::askServerName());
	connect(m_server, &QLocalServer::newConnection, this, &PdWebAsk::onConnection);
}

void PdWebAsk::onConnection() {
	while (QLocalSocket* sock = m_server->nextPendingConnection()) {
		connect(sock, &QLocalSocket::disconnected, sock, &QObject::deleteLater);
		connect(sock, &QLocalSocket::readyRead, this, [this, sock] {
			if (!sock->canReadLine() || sock->property("asked").toBool())
				return;
			sock->setProperty("asked", true);
			const QJsonObject q = QJsonDocument::fromJson(sock->readLine().trimmed()).object();
			ask(sock, q.value("host").toString().toLower(), q.value("url").toString());
		});
	}
}

void PdWebAsk::ask(QLocalSocket* sock, const QString& host, const QString& url) {
	QPointer<QLocalSocket> s(sock);
	auto answer = [s](bool allow, const QString& why) {
		if (!s)
			return;
		s->write(QJsonDocument(QJsonObject{{"allow", allow}, {"why", why}}).toJson(QJsonDocument::Compact) + '\n');
		s->flush();
	};
	if (host.isEmpty())
		return answer(false, QStringLiteral("no site given"));
	if (m_allowedNow.contains(host))
		return answer(true, {});
	if (m_blockedNow.contains(host))
		return answer(false, QStringLiteral("you blocked it earlier in this session"));

	auto* dlg = new QDialog(m_window, Qt::Dialog | Qt::WindowStaysOnTopHint);
	dlg->setAttribute(Qt::WA_DeleteOnClose);
	dlg->setWindowTitle(tr("Llama Chat wants to open a site"));
	auto* v = new QVBoxLayout(dlg);
	v->setContentsMargins(20, 16, 20, 14);
	v->setSpacing(10);
	const QString shownUrl = url.size() > 110 ? url.left(107) + "…" : url;
	auto* text = new QLabel(tr("<span style='font-size:13pt'><b>%1</b></span><br>%2")
								.arg(host.toHtmlEscaped(), dimmed(shownUrl.toHtmlEscaped())));
	text->setTextInteractionFlags(Qt::TextSelectableByMouse);
	text->setWordWrap(true);
	v->addWidget(text);
	auto* wait = new QLabel;
	v->addWidget(wait);
	auto* row = new QHBoxLayout;
	auto* allowNow = new QPushButton(tr("Allow for now"));
	allowNow->setToolTip(tr("Until Paddock closes"));
	auto* allowAlways = new QPushButton(tr("Always allow %1").arg(ruleFor(host)));
	allowAlways->setObjectName(QStringLiteral("primary"));
	auto* block = new QPushButton(tr("Block"));
	block->setToolTip(tr("Until Paddock closes"));
	auto* blockAlways = new QPushButton(tr("Always block %1").arg(ruleFor(host)));
	blockAlways->setObjectName(QStringLiteral("danger"));
	row->addWidget(allowNow);
	row->addWidget(allowAlways);
	row->addStretch();
	row->addWidget(block);
	row->addWidget(blockAlways);
	v->addLayout(row);

	auto done = std::make_shared<bool>(false);
	auto finish = [=, this](bool allow, bool always) {
		if (*done)
			return;
		*done = true;
		if (always) {
			PdWebPolicy p = PdWebPolicy::load();
			allow ? p.allow(ruleFor(host)) : p.block(ruleFor(host));
			p.save();
		} else {
			(allow ? m_allowedNow : m_blockedNow).insert(host);
		}
		answer(allow, allow ? QString() : QStringLiteral("you said no"));
		dlg->close();
	};
	connect(allowNow, &QPushButton::clicked, dlg, [=] { finish(true, false); });
	connect(allowAlways, &QPushButton::clicked, dlg, [=] { finish(true, true); });
	connect(block, &QPushButton::clicked, dlg, [=] { finish(false, false); });
	connect(blockAlways, &QPushButton::clicked, dlg, [=] { finish(false, true); });
	connect(dlg, &QDialog::rejected, dlg, [=] { finish(false, false); }); // Esc or the close box: block

	// the tool gives up after 45 s; close a little before, so the answer still counts
	auto* timer = new QTimer(dlg);
	auto left = std::make_shared<int>(42);
	auto tick = [=] {
		wait->setText(dimmed(tr("The chat is waiting for your answer · %1 s").arg(*left)));
		if ((*left)-- <= 0) {
			*done = true;
			answer(false, QStringLiteral("nobody answered in time"));
			dlg->close();
		}
	};
	connect(timer, &QTimer::timeout, dlg, tick);
	tick();
	timer->start(1000);
	if (s)
		connect(s, &QLocalSocket::disconnected, dlg, [=] { // the tool gave up first
			*done = true;
			dlg->close();
		});
	dlg->show();
	dlg->raise();
	dlg->activateWindow();
	QApplication::alert(m_window);
}
