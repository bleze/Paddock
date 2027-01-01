#include "core/PdGpuWatch.h"

#include "core/PdWinGpu.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QtConcurrent>

#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>

#include <pdh.h>
#include <pdhmsg.h>
#include <shellapi.h>
#include <tlhelp32.h>
#endif

namespace {
QString baseName(QString exe) {
	if (exe.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive))
		exe.chop(4);
	return exe;
}

#ifdef Q_OS_WIN
// from the list of programs, which has the names of those Windows lets nobody open, like the desktop (dwm)
QString listedName(qint64 pid) {
	HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (h == INVALID_HANDLE_VALUE)
		return {};
	QString name;
	PROCESSENTRY32W e{};
	e.dwSize = sizeof(e);
	for (BOOL more = Process32FirstW(h, &e); more; more = Process32NextW(h, &e))
		if (e.th32ProcessID == DWORD(pid)) {
			name = baseName(QString::fromWCharArray(e.szExeFile));
			break;
		}
	CloseHandle(h);
	return name;
}

QString processName(qint64 pid) {
	HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
	if (!h)
		return listedName(pid);
	wchar_t path[1024];
	DWORD n = DWORD(std::size(path));
	const bool ok = QueryFullProcessImageNameW(h, 0, path, &n);
	CloseHandle(h);
	return ok ? baseName(QFileInfo(QString::fromWCharArray(path, int(n))).fileName()) : listedName(pid);
}

bool processGone(qint64 pid) {
	HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, DWORD(pid));
	if (!h)
		return GetLastError() == ERROR_INVALID_PARAMETER; // "access denied" means it is there
	const bool gone = WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
	CloseHandle(h);
	return gone;
}

// the cards worth protecting, as the counters name them; empty = all (only integrated graphics here).
// A browser on a laptop's integrated graphics doesn't get in a model's way.
QSet<QString> bigGpus() {
	QSet<QString> out;
	for (const PdGpuInfo& g : PdWinGpu::cards())
		out << g.luid;
	return out;
}
#endif
} // namespace

struct PdGpuWatch::Counters {
#ifdef Q_OS_WIN
	PDH_HQUERY query = nullptr;
	PDH_HCOUNTER counter = nullptr;
	PDH_HCOUNTER dedicated = nullptr;
	PDH_HCOUNTER committed = nullptr;
	QSet<QString> gpus;

	~Counters() {
		if (query)
			PdhCloseQuery(query);
	}
	bool open() {
		if (query)
			return counter != nullptr;
		gpus = bigGpus();
		if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) {
			query = nullptr;
			return false;
		}
		if (PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &counter) != ERROR_SUCCESS)
			counter = nullptr;
		if (PdhAddEnglishCounterW(query, L"\\GPU Process Memory(*)\\Dedicated Usage", 0, &dedicated) != ERROR_SUCCESS)
			dedicated = nullptr;
		if (PdhAddEnglishCounterW(query, L"\\GPU Process Memory(*)\\Total Committed", 0, &committed) != ERROR_SUCCESS)
			committed = nullptr;
		return counter != nullptr;
	}

	// bytes by "pid_1234_luid_0x00000000_0x0000d608_phys_0", for the processes in `own`
	QHash<QString, qint64> memoryOf(PDH_HCOUNTER c, const QList<qint64>& own) const {
		QHash<QString, qint64> out;
		DWORD size = 0, count = 0;
		if (!c || PdhGetFormattedCounterArrayW(c, PDH_FMT_LARGE, &size, &count, nullptr) != PDH_MORE_DATA)
			return out;
		QByteArray buf(size, Qt::Uninitialized);
		auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
		if (PdhGetFormattedCounterArrayW(c, PDH_FMT_LARGE, &size, &count, items) != ERROR_SUCCESS)
			return out;
		static const QRegularExpression re(QStringLiteral("^pid_(\\d+)_(luid_0x[0-9a-f]+_0x[0-9a-f]+)_phys_\\d+$"));
		for (DWORD i = 0; i < count; ++i) {
			if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA)
				continue;
			const QString name = QString::fromWCharArray(items[i].szName).toLower();
			const auto m = re.match(name);
			if (m.hasMatch() && own.contains(m.captured(1).toLongLong()) &&
				(gpus.isEmpty() || gpus.contains(m.captured(2))))
				out[name] += items[i].FmtValue.largeValue;
		}
		return out;
	}
#endif

	Sample read(const QList<qint64>& own, qint64 holder) {
		Sample s;
#ifdef Q_OS_WIN
		s.holderGone = holder > 0 && processGone(holder);
		QUERY_USER_NOTIFICATION_STATE state{};
		if (SUCCEEDED(SHQueryUserNotificationState(&state)) && state == QUNS_RUNNING_D3D_FULL_SCREEN) {
			DWORD pid = 0;
			GetWindowThreadProcessId(GetForegroundWindow(), &pid);
			s.fullScreenPid = pid;
		}
		if (!open() || PdhCollectQueryData(query) != ERROR_SUCCESS)
			return s;
		if (dedicated && committed) {
			const auto inVram = memoryOf(dedicated, own);
			const auto all = memoryOf(committed, own);
			for (auto it = inVram.cbegin(); it != inVram.cend(); ++it)
				if (all.contains(it.key()))
					s.memory.append({it.key(), it.value(), all.value(it.key())});
			s.memoryRead = true;
		}
		DWORD size = 0, count = 0;
		const DWORD fmt = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100;
		if (PdhGetFormattedCounterArrayW(counter, fmt, &size, &count, nullptr) != PDH_MORE_DATA)
			return s; // the first reading has nothing to compare with
		QByteArray buf(size, Qt::Uninitialized);
		auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
		if (PdhGetFormattedCounterArrayW(counter, fmt, &size, &count, items) != ERROR_SUCCESS)
			return s;
		// pid_1234_luid_0x00000000_0x0000d608_phys_0_eng_0_engtype_3D
		static const QRegularExpression re(
			QStringLiteral("^pid_(\\d+)_(luid_0x[0-9a-f]+_0x[0-9a-f]+)_phys_\\d+_eng_\\d+_engtype_(3d|cuda|compute|graphics)"));
		QHash<qint64, double> load; // a program is as busy as its busiest engine
		for (DWORD i = 0; i < count; ++i) {
			if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA)
				continue;
			const double v = items[i].FmtValue.doubleValue;
			if (v < 1)
				continue;
			const auto m = re.match(QString::fromWCharArray(items[i].szName).toLower());
			if (!m.hasMatch() || (!gpus.isEmpty() && !gpus.contains(m.captured(2))))
				continue;
			double& l = load[m.captured(1).toLongLong()];
			l = std::max(l, v);
		}
		for (auto it = load.cbegin(); it != load.cend(); ++it)
			if (it.key() > 4 && !own.contains(it.key()))
				s.uses.append({it.key(), processName(it.key()), it.value()});
		if (s.fullScreenPid > 0 && std::none_of(s.uses.cbegin(), s.uses.cend(),
												[&](const Use& u) { return u.pid == s.fullScreenPid; }))
			s.uses.append({s.fullScreenPid, processName(s.fullScreenPid), 0});
#else
		Q_UNUSED(own)
		Q_UNUSED(holder)
#endif
		return s;
	}
};

PdGpuWatch::PdGpuWatch(QObject* parent) : QObject(parent), m_counters(std::make_shared<Counters>()) {
	m_timer.setInterval(2000);
	connect(&m_timer, &QTimer::timeout, this, &PdGpuWatch::poll);
	connect(&m_watcher, &QFutureWatcher<Sample>::finished, this, [this] {
		static QElapsedTimer clock;
		if (!clock.isValid())
			clock.start();
		feed(m_watcher.result(), clock.elapsed());
	});
}

PdGpuWatch::~PdGpuWatch() {
	m_watcher.waitForFinished();
}

void PdGpuWatch::start() {
	m_timer.start();
	poll();
}

void PdGpuWatch::setIgnored(const QStringList& names) {
	m_ignored.clear();
	for (const QString& n : names)
		if (!n.trimmed().isEmpty())
			m_ignored << baseName(n.trimmed()).toLower();
	if (m_busy && m_ignored.contains(m_program.toLower())) {
		m_busy = false;
		m_program.clear();
		m_holder = 0;
		m_strikes = 0;
		emit changed();
	}
}

void PdGpuWatch::poll() {
	if (m_watcher.isRunning())
		return;
	QList<qint64> own = m_ownPids ? m_ownPids() : QList<qint64>();
	own << QCoreApplication::applicationPid();
	m_watcher.setFuture(
		QtConcurrent::run([counters = m_counters, own, holder = m_holder] { return counters->read(own, holder); }));
}

// llama-server allocates its VRAM while loading and keeps it. Less of it in VRAM later, with as much still
// allocated, means that Windows moved it to RAM; a model that unloads or sleeps lowers both. Shared GPU memory
// alone says nothing: the RAM that CUDA locks for fast copies counts as shared too.
void PdGpuWatch::feedMemory(const QList<Memory>& memory) {
	QHash<QString, Memory> peak;
	qint64 spilled = 0;
	for (const Memory& m : memory) {
		Memory top = m_peak.value(m.key, m);
		if (m.dedicated >= top.dedicated)
			top = m;
		peak.insert(m.key, top);
		const qint64 freed = std::max<qint64>(0, top.committed - m.committed);
		spilled += std::max<qint64>(0, top.dedicated - m.dedicated - freed);
	}
	m_peak = peak; // without the processes that ended
	const bool now = spilled >= kSpillBytes;
	if (now)
		m_spilled = spilled;
	m_spillStrikes = now != m_spilling ? m_spillStrikes + 1 : 0;
	if (memory.isEmpty() || m_spillStrikes >= (m_spilling ? kSpillQuietSamples : kSpillSamples)) {
		m_spilling = now;
		m_spillStrikes = 0;
	}
}

void PdGpuWatch::feed(const Sample& s, qint64 now) {
	if (s.memoryRead)
		feedMemory(s.memory);
	static const QStringList desktop = {QStringLiteral("dwm"), QStringLiteral("csrss")};
	Use top;
	bool fullScreen = false;
	for (const Use& u : s.uses) {
		const QString n = u.name.toLower();
		if (desktop.contains(n) || m_ignored.contains(n))
			continue;
		const bool full = u.pid == s.fullScreenPid;
		if (full || (!fullScreen && u.pct > top.pct))
			top = u;
		fullScreen = fullScreen || full;
	}
	const bool heavy = fullScreen || top.pct >= kBusyPct;
	const bool was = m_busy;
	const QString before = m_program;
	m_strikes = heavy ? m_strikes + 1 : 0;
	if (heavy && (m_busy || fullScreen || m_strikes >= kBusySamples)) {
		m_busy = true;
		m_program = top.name;
		m_holder = top.pid;
		m_lastUse = now;
	} else if (m_busy) {
		if (top.pct >= kQuietPct)
			m_lastUse = now;
		else if (now - m_lastUse >= (s.holderGone ? kGoneMs : kQuietMs)) {
			m_busy = false;
			m_program.clear();
			m_holder = 0;
		}
	}
	if (m_busy != was || m_program != before)
		emit changed();
	emit sampled();
}
