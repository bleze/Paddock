#include "core/PdWinGpu.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>

#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>
#endif

struct PdWinGpu::Counters {
#ifdef Q_OS_WIN
	PDH_HQUERY query = nullptr;
	PDH_HCOUNTER memory = nullptr;
	PDH_HCOUNTER load = nullptr;

	Counters() {
		if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) {
			query = nullptr;
			return;
		}
		if (PdhAddEnglishCounterW(query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &memory) != ERROR_SUCCESS)
			memory = nullptr;
		if (PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &load) != ERROR_SUCCESS)
			load = nullptr;
	}
	~Counters() {
		if (query)
			PdhCloseQuery(query);
	}

	// calls f(instance name in lower case, value) for every instance
	template <typename F> static void each(PDH_HCOUNTER counter, F f) {
		if (!counter)
			return;
		DWORD size = 0, count = 0;
		const DWORD fmt = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100;
		if (PdhGetFormattedCounterArrayW(counter, fmt, &size, &count, nullptr) != PDH_MORE_DATA)
			return;
		QByteArray buf(size, Qt::Uninitialized);
		auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
		if (PdhGetFormattedCounterArrayW(counter, fmt, &size, &count, items) != ERROR_SUCCESS)
			return;
		for (DWORD i = 0; i < count; ++i)
			if (items[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || items[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA)
				f(QString::fromWCharArray(items[i].szName).toLower(), items[i].FmtValue.doubleValue);
	}
#endif
};

PdWinGpu::PdWinGpu() : m_counters(std::make_unique<Counters>()) {}
PdWinGpu::~PdWinGpu() = default;

QList<PdGpuInfo> PdWinGpu::cards() {
	QList<PdGpuInfo> out;
#ifdef Q_OS_WIN
	IDXGIFactory1* factory = nullptr;
	if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))))
		return out;
	QSet<QString> seen;
	IDXGIAdapter1* a = nullptr;
	for (UINT i = 0; factory->EnumAdapters1(i, &a) == S_OK; ++i) {
		DXGI_ADAPTER_DESC1 d{};
		if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
			d.DedicatedVideoMemory >= SIZE_T(2) << 30) {
			PdGpuInfo g;
			// as the performance counters name it
			g.luid = QStringLiteral("luid_0x%1_0x%2")
						 .arg(quint32(d.AdapterLuid.HighPart), 8, 16, QLatin1Char('0'))
						 .arg(quint32(d.AdapterLuid.LowPart), 8, 16, QLatin1Char('0'));
			g.name = QString::fromWCharArray(d.Description).trimmed();
			g.vramTotal = g.vramFree = qint64(d.DedicatedVideoMemory);
			g.bandwidthGBs = PdHardware::gpuBandwidthGBs(g.name, g.vramTotal);
			LARGE_INTEGER v{};
			if (SUCCEEDED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &v)))
				g.driver = QStringLiteral("%1.%2.%3.%4")
							   .arg(HIWORD(v.HighPart))
							   .arg(LOWORD(v.HighPart))
							   .arg(HIWORD(v.LowPart))
							   .arg(LOWORD(v.LowPart));
			if (!seen.contains(g.luid)) {
				seen << g.luid;
				g.index = int(out.size());
				out << g;
			}
		}
		a->Release();
	}
	factory->Release();
#endif
	return out;
}

void PdWinGpu::update(QList<PdGpuInfo>& gpus) {
#ifdef Q_OS_WIN
	if (gpus.isEmpty() || !m_counters->query || PdhCollectQueryData(m_counters->query) != ERROR_SUCCESS)
		return;
	QHash<QString, double> used;		  // by card
	QHash<QString, QHash<QString, double>> load; // by card and engine, added up over the programs
	static const QRegularExpression re(QStringLiteral("(luid_0x[0-9a-f]+_0x[0-9a-f]+)_(phys_.*)$"));
	Counters::each(m_counters->memory, [&](const QString& name, double v) {
		if (const auto m = re.match(name); m.hasMatch())
			used[m.captured(1)] += v;
	});
	Counters::each(m_counters->load, [&](const QString& name, double v) {
		if (v > 0)
			if (const auto m = re.match(name); m.hasMatch())
				load[m.captured(1)][m.captured(2)] += v;
	});
	for (PdGpuInfo& g : gpus) {
		if (g.luid.isEmpty())
			continue;
		if (used.contains(g.luid)) {
			g.vramUsed = std::min(g.vramTotal, qint64(used.value(g.luid)));
			g.vramFree = g.vramTotal - g.vramUsed;
		}
		double busiest = 0; // like Task Manager
		for (double v : load.value(g.luid))
			busiest = std::max(busiest, v);
		g.utilPct = int(std::min(100.0, busiest) + 0.5);
	}
#else
	Q_UNUSED(gpus)
#endif
}
