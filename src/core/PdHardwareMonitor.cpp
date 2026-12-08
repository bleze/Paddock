#include "core/PdHardwareMonitor.h"

#include <QFutureWatcher>
#include <QtConcurrent>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
struct StaticResult {
	PdCpuInfo cpu;
	QList<PdGpuInfo> gpus;
	PdStorageInfo storage;
	QStringList devices;
};
} // namespace

PdHardwareMonitor::PdHardwareMonitor(QObject* parent) : QObject(parent) {
	m_snap.cpu = PdHardware::queryCpu();
	sampleMemory();

	m_memTimer.setInterval(1000);
	connect(&m_memTimer, &QTimer::timeout, this, &PdHardwareMonitor::sampleMemory);
	m_memTimer.start();

	m_gpuTimer.setInterval(1000);
	connect(&m_gpuTimer, &QTimer::timeout, this, &PdHardwareMonitor::sampleGpu);
	m_gpuTimer.start();
}

void PdHardwareMonitor::push(QVector<double>& v, double x) {
	v.append(x);
	if (v.size() > kHistory)
		v.remove(0, v.size() - kHistory);
}

void PdHardwareMonitor::sampleMemory() {
	m_snap.mem = PdHardware::queryMemory();
	m_snap.pageFile = PdHardware::queryPageFile(m_snap.mem);
	push(m_ramUsed, double(m_snap.mem.usedPhys()));
	push(m_commitUsed, double(m_snap.mem.commitUsed()));
#ifdef Q_OS_WIN
	FILETIME idle, kernel, user;
	if (GetSystemTimes(&idle, &kernel, &user)) {
		auto u64 = [](const FILETIME& f) { return (quint64(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
		const quint64 i = u64(idle), k = u64(kernel), us = u64(user);
		if (m_lastKernel) {
			const quint64 total = (k - m_lastKernel) + (us - m_lastUser); // kernel time includes idle
			const quint64 busy = total - (i - m_lastIdle);
			push(m_cpuLoad, total ? 100.0 * double(busy) / double(total) : 0.0);
		}
		m_lastIdle = i;
		m_lastKernel = k;
		m_lastUser = us;
	}
#endif
	emit sampled();
}

void PdHardwareMonitor::sampleGpu() {
	if (m_smi && m_smi->state() != QProcess::NotRunning)
		return; // previous query still running
	const QString exe = PdHardware::nvidiaSmiPath();
	if (exe.isEmpty())
		return;
	if (!m_smi) {
		m_smi = new QProcess(this);
		connect(m_smi, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
			if (code != 0)
				return;
			const auto gpus = PdHardware::parseNvidiaSmi(m_smi->readAllStandardOutput());
			if (gpus.isEmpty())
				return;
			m_snap.gpus = gpus;
			qint64 used = 0;
			int util = 0, temp = 0;
			double power = 0;
			for (const auto& g : gpus) {
				used += g.vramUsed;
				util = std::max(util, g.utilPct);
				temp = std::max(temp, g.tempC);
				power += g.powerW;
			}
			push(m_vramUsed, double(used));
			push(m_gpuUtil, double(util));
			push(m_gpuTemp, double(temp));
			push(m_gpuPower, power);
			emit sampled();
		});
	}
	m_smi->start(exe, PdHardware::nvidiaSmiArgs());
}

void PdHardwareMonitor::refreshStatic(const QString& llamaServerExe) {
	auto* watcher = new QFutureWatcher<StaticResult>(this);
	connect(watcher, &QFutureWatcher<StaticResult>::finished, this, [this, watcher] {
		const StaticResult r = watcher->result();
		watcher->deleteLater();
		m_snap.cpu = r.cpu;
		if (!r.gpus.isEmpty())
			m_snap.gpus = r.gpus;
		m_snap.storage = r.storage;
		m_snap.llamaDevices = r.devices;
		m_snap.staticReady = true;
		emit staticInfoReady();
	});
	watcher->setFuture(QtConcurrent::run([llamaServerExe] {
		StaticResult r;
		r.cpu = PdHardware::queryCpu();
		r.gpus = PdHardware::queryGpus();
		r.storage = PdHardware::queryStorage();
		r.devices = PdHardware::queryLlamaDevices(llamaServerExe);
		return r;
	}));
}
