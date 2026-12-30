#include "core/PdServerProcess.h"

#include <QRegularExpression>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QUrlQuery>

#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

PdServerProcess::PdServerProcess(QObject* parent) : QObject(parent) {
	m_healthTimer.setInterval(1000);
	connect(&m_healthTimer, &QTimer::timeout, this, &PdServerProcess::pollHealth);
	m_stopTimer.setSingleShot(true);
	m_stopTimer.setInterval(60000);
	connect(&m_stopTimer, &QTimer::timeout, this, [this] {
		if (m_routed && m_proc && m_proc->state() != QProcess::NotRunning) {
			appendNote(QStringLiteral("The router did not unload the models in time: stopping it."));
			m_stopRequested = true;
			m_proc->kill();
		}
	});
#ifdef Q_OS_WIN
	HANDLE job = CreateJobObjectW(nullptr, nullptr);
	if (job) {
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
		info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info));
		m_job = job;
	}
#endif
}

PdServerProcess::~PdServerProcess() {
	if (m_proc && m_proc->state() != QProcess::NotRunning) {
		m_proc->kill();
		m_proc->waitForFinished(3000);
	}
#ifdef Q_OS_WIN
	if (m_job)
		CloseHandle(static_cast<HANDLE>(m_job));
#endif
}

QString PdServerProcess::stateName(State s) {
	switch (s) {
	case State::Stopped:
		return QStringLiteral("Stopped");
	case State::Starting:
		return QStringLiteral("Loading…");
	case State::Running:
		return QStringLiteral("Running");
	case State::Stopping:
		return QStringLiteral("Stopping…");
	case State::Crashed:
		return QStringLiteral("Exited with error");
	}
	return {};
}

void PdServerProcess::setState(State s) {
	if (m_state == s)
		return;
	m_state = s;
	emit stateChanged(s);
}

void PdServerProcess::append(const QString& raw) {
	// router mode: "[58961] text" from the llama-server on that port; shown with the model's id instead
	QString line = raw;
	QString model;
	if (m_routed && raw.startsWith('[')) {
		static const QRegularExpression prefix(QStringLiteral(R"(^\[(\d+)\] )"));
		if (const auto pm = prefix.match(raw); pm.hasMatch()) {
			const int port = pm.captured(1).toInt();
			for (const auto& m : m_models)
				if (m.port == port)
					model = m.id;
			if (!model.isEmpty())
				line = QStringLiteral("[%1] ").arg(model) + raw.mid(pm.capturedLength());
		}
	}
	m_lines.append(line);
	if (m_lines.size() > kMaxLines)
		m_lines.remove(0, m_lines.size() - kMaxLines);
	emit lineAppended(line);

	// "prompt eval time = 812.3 ms / 1520 tokens (0.53 ms per token, 1871.2 tokens per second)"
	// "       eval time = 4120.0 ms /  500 tokens (8.24 ms per token,  121.4 tokens per second)"
	static const QRegularExpression timing(QStringLiteral(
		R"((prompt eval|eval) time\s*=\s*[\d.]+\s*ms\s*/\s*(\d+)\s*(?:tokens|runs).*?([\d.]+)\s*tokens per second)"));
	static const QRegularExpression accept(QStringLiteral(R"(draft acceptance rate\s*=\s*([\d.]+))"));
	if (const auto m = timing.match(line); m.hasMatch()) {
		if (m.captured(1) == QLatin1String("prompt eval")) {
			m_pending.promptTokens = m.captured(2).toInt();
			m_pending.promptTps = m.captured(3).toDouble();
		} else {
			m_pending.genTokens = m.captured(2).toInt();
			m_pending.genTps = m.captured(3).toDouble();
			m_pending.at = QDateTime::currentDateTime();
			m_pending.model = model;
			m_speed = m_pending;
			m_pending = {};
			emit speedMeasured(m_speed);
		}
	} else if (const auto a = accept.match(line); a.hasMatch()) {
		m_speed.draftAccept = a.captured(1).toDouble();
		if (m_speed.at.isValid())
			emit speedMeasured(m_speed);
	}
}

void PdServerProcess::appendNote(const QString& line) {
	append(QStringLiteral("[Paddock] ") + line);
}

void PdServerProcess::start(const QString& exe, const QStringList& args, const QString& baseUrl) {
	startProcess(exe, args, baseUrl, false);
}

void PdServerProcess::startProcess(const QString& exe, const QStringList& args, const QString& baseUrl, bool routed) {
	if (isActive())
		return;
	if (m_proc) {
		if (m_proc->state() != QProcess::NotRunning) { // a router with nothing loaded, on its way out
			m_proc->disconnect(this);
			m_proc->kill();
			m_proc->waitForFinished(3000);
		}
		m_proc->deleteLater();
		m_proc = nullptr;
	}
	m_routed = routed; // before the state changes below: listeners ask isRouted()
	m_routerUp = false;
	m_models.clear();
	m_toLoad.clear();
	m_toUnload.clear();
	m_routedFailed = false;
	m_lines.clear();
	m_partial.clear();
	m_lastError.clear();
	m_exitCode = 0;
	m_stopRequested = false;
	m_baseUrl = baseUrl;
	m_exe = exe;

	m_proc = new QProcess(this);
	m_proc->setProgram(exe);
	m_proc->setArguments(args);
	m_proc->setWorkingDirectory(QFileInfo(exe).absolutePath());
	m_proc->setProcessChannelMode(QProcess::MergedChannels);
#ifdef Q_OS_WIN
	m_proc->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) {
		a->flags |= CREATE_NO_WINDOW;
	});
#endif
	connect(m_proc, &QProcess::readyRead, this, &PdServerProcess::onReadyRead);
	connect(m_proc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
		if (e == QProcess::FailedToStart) {
			m_lastError = m_proc->errorString();
			appendNote(QStringLiteral("Failed to start: ") + m_lastError);
			m_healthTimer.stop();
			setState(State::Crashed);
		}
	});
	connect(m_proc, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
		onReadyRead();
		if (!m_partial.isEmpty())
			append(QString::fromUtf8(m_partial));
		m_partial.clear();
		m_healthTimer.stop();
		m_stopTimer.stop();
		if (m_routed) {
			const bool asked = m_stopRequested;
			appendNote(asked ? QStringLiteral("Router stopped: no model is loaded.")
							 : QStringLiteral("The router exited (code %1).").arg(code));
			const QList<PdRoutedModel> was = m_models;
			m_models.clear();
			m_toLoad.clear();
			m_toUnload.clear();
			m_routerUp = false;
			for (const auto& m : was)
				if (m.status != QLatin1String("unloaded"))
					emit routedStatusChanged(m.id, QStringLiteral("unloaded"), !asked, code);
			if (!asked) {
				m_exitCode = code;
				m_routedFailed = true;
			}
			setState(m_routedFailed ? State::Crashed : State::Stopped);
			return;
		}
		m_exitCode = code;
		const bool clean = m_stopRequested || (status == QProcess::NormalExit && code == 0);
		appendNote(QStringLiteral("llama-server exited (code %1%2)")
					   .arg(code)
					   .arg(m_stopRequested ? QStringLiteral(", stopped by user") : QString()));
		setState(clean ? State::Stopped : State::Crashed);
	});

	appendNote(QStringLiteral("Starting %1").arg(exe));
	m_startedAt = QDateTime::currentDateTime();
	setState(State::Starting);
	m_proc->start();
#ifdef Q_OS_WIN
	if (m_job && m_proc->waitForStarted(5000)) {
		HANDLE h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, DWORD(m_proc->processId()));
		if (h) {
			AssignProcessToJobObject(static_cast<HANDLE>(m_job), h);
			CloseHandle(h);
		}
	}
#endif
	m_healthTimer.setInterval(1000);
	m_healthTimer.start();
}

void PdServerProcess::stop() {
	if (!m_proc || m_proc->state() == QProcess::NotRunning)
		return;
	if (m_routed && m_routerUp) {
		// unload each model; the router exits once none is left (updateRoutedState)
		setState(State::Stopping);
		m_toLoad.clear();
		bool any = false;
		for (const auto& m : m_models)
			if (m.status != QLatin1String("unloaded")) {
				unloadRouted(m.id);
				any = true;
			}
		m_stopTimer.start();
		if (!any) {
			m_stopRequested = true;
			m_proc->kill();
		}
		return;
	}
	m_stopRequested = true;
	setState(State::Stopping);
	// llama-server has no window to close and Windows console apps can't get a
	// Ctrl+C from a non-console parent; a kill is the reliable way.
	m_proc->kill();
}

void PdServerProcess::onReadyRead() {
	if (!m_proc)
		return;
	m_partial += m_proc->readAll();
	qsizetype nl;
	while ((nl = m_partial.indexOf('\n')) >= 0) {
		QByteArray line = m_partial.left(nl);
		m_partial.remove(0, nl + 1);
		if (line.endsWith('\r'))
			line.chop(1);
		append(QString::fromUtf8(line));
	}
}

void PdServerProcess::pollHealth() {
	if (m_routed && m_routerUp) {
		pollModels();
		return;
	}
	if (!isActive())
		return;
	QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/health")));
	req.setTransferTimeout(2000);
	QNetworkReply* reply = m_net.get(req);
	connect(reply, &QNetworkReply::finished, this, [this, reply] {
		reply->deleteLater();
		if (!isActive())
			return;
		const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto obj = QJsonDocument::fromJson(reply->readAll()).object();
		if (http == 200 && obj.value("status").toString() == "ok") {
			if (m_routed) {
				m_routerUp = true;
				appendNote(QStringLiteral("Router is ready at %1").arg(m_baseUrl));
				for (const QString& id : QStringList(m_toLoad))
					sendLoad(id);
				return;
			}
			if (m_state == State::Starting) {
				appendNote(QStringLiteral("Server is ready at %1").arg(m_baseUrl));
				m_healthTimer.setInterval(5000);
			}
			setState(State::Running);
		}
	});
}

void PdServerProcess::loadRouted(const QString& exe, const QStringList& routerArgs, const QString& routerUrl,
								 const QString& id) {
	const bool running = m_routed && m_proc && m_proc->state() != QProcess::NotRunning && !m_stopRequested;
	if (running) {
		m_stopTimer.stop();
		if (!m_toLoad.contains(id))
			m_toLoad << id;
		m_toUnload.removeAll(id);
		if (m_routerUp)
			sendLoad(id);
		updateRoutedState();
		return;
	}
	if (m_proc) {
		if (m_proc->state() != QProcess::NotRunning) {
			m_proc->disconnect(this);
			m_proc->kill();
			m_proc->waitForFinished(3000);
		}
		m_proc->deleteLater();
		m_proc = nullptr;
	}
	m_routerArgs = routerArgs;
	m_routed = false; // isActive() may still say so for the process that just ended
	m_state = State::Stopped;
	m_toLoad.clear();
	startProcess(exe, routerArgs, routerUrl, true);
	m_toLoad = {id};
}

void PdServerProcess::unloadRouted(const QString& id) {
	if (!m_routed || !m_proc || m_proc->state() == QProcess::NotRunning)
		return;
	m_toLoad.removeAll(id);
	if (!m_toUnload.contains(id))
		m_toUnload << id;
	if (m_routerUp)
		postModel(QStringLiteral("/models/unload"), id);
	updateRoutedState();
}

QString PdServerProcess::routedStatus(const QString& id) const {
	if (m_toLoad.contains(id))
		return QStringLiteral("loading");
	for (const auto& m : m_models)
		if (m.id == id)
			return m.status;
	return QStringLiteral("unloaded");
}

bool PdServerProcess::allSleeping() const {
	bool any = false;
	for (const auto& m : m_models) {
		if (m.status == QLatin1String("loaded") || m.status == QLatin1String("loading"))
			return false;
		any = any || m.status == QLatin1String("sleeping");
	}
	return any && m_toLoad.isEmpty();
}

QNetworkRequest PdServerProcess::routerRequest(const QString& path) const {
	QNetworkRequest req(QUrl(m_baseUrl + path));
	if (!m_routerKey.isEmpty())
		req.setRawHeader("Authorization", "Bearer " + m_routerKey.toUtf8());
	return req;
}

void PdServerProcess::postModel(const QString& path, const QString& id) {
	QNetworkRequest req = routerRequest(path);
	req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
	req.setTransferTimeout(30000);
	QNetworkReply* reply = m_net.post(req, QJsonDocument(QJsonObject{{"model", id}}).toJson(QJsonDocument::Compact));
	connect(reply, &QNetworkReply::finished, this, [this, reply, path, id] {
		reply->deleteLater();
		const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (http == 200)
			return;
		const QString msg = QJsonDocument::fromJson(reply->readAll()).object().value("error").toObject().value("message").toString();
		appendNote(QStringLiteral("%1 %2: %3").arg(path, id, msg.isEmpty() ? reply->errorString() : msg));
		if (path.endsWith(QLatin1String("/load")) && m_toLoad.removeAll(id) > 0) {
			m_routedFailed = true;
			emit routedStatusChanged(id, QStringLiteral("unloaded"), true, 0);
			updateRoutedState();
		}
	});
}

void PdServerProcess::sendLoad(const QString& id) {
	// the router reads the preset file again (models whose section is unchanged stay loaded), then loads
	appendNote(QStringLiteral("Loading %1").arg(id));
	m_routedFailed = false;
	QNetworkRequest req = routerRequest(QStringLiteral("/models?reload=1"));
	req.setTransferTimeout(30000);
	QNetworkReply* reply = m_net.get(req);
	connect(reply, &QNetworkReply::finished, this, [this, reply, id] {
		reply->deleteLater();
		if (m_toLoad.contains(id))
			postModel(QStringLiteral("/models/load"), id);
	});
	m_healthTimer.setInterval(1000);
}

void PdServerProcess::pollModels() {
	if (m_polling)
		return;
	m_polling = true;
	QNetworkRequest req = routerRequest(QStringLiteral("/models"));
	req.setTransferTimeout(3000);
	QNetworkReply* reply = m_net.get(req);
	connect(reply, &QNetworkReply::finished, this, [this, reply] {
		reply->deleteLater();
		m_polling = false;
		if (!m_routed || !m_routerUp || reply->error() != QNetworkReply::NoError)
			return;
		QList<PdRoutedModel> now;
		for (const auto& v : QJsonDocument::fromJson(reply->readAll()).object().value("data").toArray()) {
			const QJsonObject o = v.toObject();
			const QJsonObject st = o.value("status").toObject();
			PdRoutedModel m;
			m.id = o.value("id").toString();
			m.status = st.value("value").toString();
			m.failed = st.value("failed").toBool();
			m.exitCode = st.value("exit_code").toInt();
			const QJsonArray args = st.value("args").toArray();
			for (qsizetype i = 0; i + 1 < args.size(); ++i)
				if (args[i].toString() == QLatin1String("--port"))
					m.port = args[i + 1].toString().toInt();
			now << m;
		}
		for (const auto& m : now) {
			QString before = QStringLiteral("unloaded");
			for (const auto& o : m_models)
				if (o.id == m.id)
					before = o.status;
			const bool waited = m_toLoad.contains(m.id);
			if (m.status != QLatin1String("unloaded"))
				m_toLoad.removeAll(m.id);
			if (m.status == QLatin1String("unloaded") && m.failed && waited && before == QLatin1String("unloaded")) {
				// failed before a poll saw it loading
				m_toLoad.removeAll(m.id);
				before = QStringLiteral("loading");
			}
			if (m.status == before)
				continue;
			const bool asked = m_toUnload.contains(m.id);
			if (m.status == QLatin1String("unloaded"))
				m_toUnload.removeAll(m.id);
			const bool failed = m.status == QLatin1String("unloaded") && m.failed && !asked;
			if (failed) {
				m_routedFailed = true;
				m_exitCode = m.exitCode;
				appendNote(QStringLiteral("%1 stopped with exit code %2.").arg(m.id).arg(m.exitCode));
			} else if (m.status == QLatin1String("loaded") && before == QLatin1String("loading")) {
				m_routedFailed = false; // an earlier model's failure says nothing once this one runs
				appendNote(QStringLiteral("%1 is ready.").arg(m.id));
			} else if (m.status == QLatin1String("sleeping")) {
				appendNote(QStringLiteral("%1 sleeps: its memory is free until the next request.").arg(m.id));
			}
			m_models.removeIf([&](const PdRoutedModel& o) { return o.id == m.id; });
			m_models << m;
			emit routedStatusChanged(m.id, m.status, failed, m.exitCode);
		}
		m_models = now;
		updateRoutedState();
	});
}

void PdServerProcess::updateRoutedState() {
	if (!m_routed || !m_proc || m_proc->state() == QProcess::NotRunning)
		return;
	bool loading = !m_toLoad.isEmpty(), loaded = false;
	for (const auto& m : m_models) {
		loading = loading || m.status == QLatin1String("loading");
		loaded = loaded || m.status == QLatin1String("loaded") || m.status == QLatin1String("sleeping");
	}
	if (loaded || loading)
		m_routedFailed = false; // what failed before says nothing while others run
	if (!loading && !loaded && m_toUnload.isEmpty() && m_routerUp) {
		// nothing left: the router goes too (started again for the next model)
		m_stopRequested = true;
		m_proc->kill();
		return;
	}
	if (m_state == State::Stopping && (loaded || !m_toUnload.isEmpty()) && !loading)
		return; // stop(): until the last one is gone
	setState(loading || !m_routerUp ? State::Starting : State::Running);
	m_healthTimer.setInterval(loading || !m_toUnload.isEmpty() ? 1000 : 3000);
}

#ifdef Q_OS_WIN
namespace {
// llama-server and, in router mode, the llama-server it started for each model: all in our job object
QList<DWORD> jobProcessIds(void* job, qint64 fallback) {
	QList<DWORD> ids;
	if (job) {
		struct {
			JOBOBJECT_BASIC_PROCESS_ID_LIST head;
			ULONG_PTR more[63];
		} list{};
		if (QueryInformationJobObject(static_cast<HANDLE>(job), JobObjectBasicProcessIdList, &list, sizeof(list), nullptr))
			for (DWORD i = 0; i < list.head.NumberOfProcessIdsInList; ++i)
				ids << DWORD(list.head.ProcessIdList[i]);
	}
	if (ids.isEmpty() && fallback > 0)
		ids << DWORD(fallback);
	return ids;
}

qint64 sumMemory(const QList<DWORD>& ids, bool privateUsage) {
	qint64 v = 0;
	for (DWORD id : ids) {
		HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
		if (!h)
			continue;
		PROCESS_MEMORY_COUNTERS_EX pmc{};
		if (GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
			v += qint64(privateUsage ? pmc.PrivateUsage : pmc.WorkingSetSize);
		CloseHandle(h);
	}
	return v;
}
} // namespace
#endif

QList<qint64> PdServerProcess::processIds() const {
	QList<qint64> out;
#ifdef Q_OS_WIN
	if (m_proc && m_proc->state() != QProcess::NotRunning)
		for (DWORD id : jobProcessIds(m_job, m_proc->processId()))
			out << qint64(id);
#endif
	return out;
}

qint64 PdServerProcess::privateBytes() const {
#ifdef Q_OS_WIN
	if (!m_proc || m_proc->state() == QProcess::NotRunning)
		return 0;
	return sumMemory(jobProcessIds(m_job, m_proc->processId()), true);
#else
	return 0;
#endif
}

qint64 PdServerProcess::workingSetBytes() const {
#ifdef Q_OS_WIN
	if (!m_proc || m_proc->state() == QProcess::NotRunning)
		return 0;
	return sumMemory(jobProcessIds(m_job, m_proc->processId()), false);
#else
	return 0;
#endif
}
