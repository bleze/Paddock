#include "core/PdGpuWatch.h"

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

#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <shellapi.h>
#endif

namespace {
QString baseName(QString exe) {
	if (exe.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive))
		exe.chop(4);
	return exe;
}

#ifdef Q_OS_WIN
QString processName(qint64 pid) {
	HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
	if (!h)
		return {};
	wchar_t path[1024];
	DWORD n = DWORD(std::size(path));
	const bool ok = QueryFullProcessImageNameW(h, 0, path, &n);
	CloseHandle(h);
	return ok ? baseName(QFileInfo(QString::fromWCharArray(path, int(n))).fileName()) : QString();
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
	IDXGIFactory1* factory = nullptr;
	if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))))
		return out;
	IDXGIAdapter1* a = nullptr;
	for (UINT i = 0; factory->EnumAdapters1(i, &a) == S_OK; ++i) {
		DXGI_ADAPTER_DESC1 d{};
		if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
			d.DedicatedVideoMemory >= SIZE_T(2) << 30)
			out << QStringLiteral("luid_0x%1_0x%2")
					   .arg(quint32(d.AdapterLuid.HighPart), 8, 16, QLatin1Char('0'))
					   .arg(quint32(d.AdapterLuid.LowPart), 8, 16, QLatin1Char('0'));
		a->Release();
	}
	factory->Release();
	return out;
}
#endif
} // namespace

struct PdGpuWatch::Counters {
#ifdef Q_OS_WIN
	PDH_HQUERY query = nullptr;
	PDH_HCOUNTER counter = nullptr;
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
		return counter != nullptr;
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

void PdGpuWatch::feed(const Sample& s, qint64 now) {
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
