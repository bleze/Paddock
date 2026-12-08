#include "core/PdServerProcess.h"

#include <QRegularExpression>

#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>

#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

PdServerProcess::PdServerProcess(QObject* parent) : QObject(parent) {
	m_healthTimer.setInterval(1000);
	connect(&m_healthTimer, &QTimer::timeout, this, &PdServerProcess::pollHealth);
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

void PdServerProcess::append(const QString& line) {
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
	if (isActive())
		return;
	if (m_proc) {
		m_proc->deleteLater();
		m_proc = nullptr;
	}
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
			if (m_state == State::Starting) {
				appendNote(QStringLiteral("Server is ready at %1").arg(m_baseUrl));
				m_healthTimer.setInterval(5000);
			}
			setState(State::Running);
		}
	});
}

qint64 PdServerProcess::privateBytes() const {
#ifdef Q_OS_WIN
	if (!m_proc || m_proc->state() == QProcess::NotRunning)
		return 0;
	HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(m_proc->processId()));
	if (!h)
		return 0;
	PROCESS_MEMORY_COUNTERS_EX pmc{};
	qint64 v = 0;
	if (GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
		v = qint64(pmc.PrivateUsage);
	CloseHandle(h);
	return v;
#else
	return 0;
#endif
}

qint64 PdServerProcess::workingSetBytes() const {
#ifdef Q_OS_WIN
	if (!m_proc || m_proc->state() == QProcess::NotRunning)
		return 0;
	HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(m_proc->processId()));
	if (!h)
		return 0;
	PROCESS_MEMORY_COUNTERS pmc{};
	qint64 v = 0;
	if (GetProcessMemoryInfo(h, &pmc, sizeof(pmc)))
		v = qint64(pmc.WorkingSetSize);
	CloseHandle(h);
	return v;
#else
	return 0;
#endif
}
